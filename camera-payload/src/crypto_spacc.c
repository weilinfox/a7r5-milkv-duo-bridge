/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Synopsys / Elliptic SPACC AES-256-XTS engine driver (0xF7FC0000) with
 * dynamic on-camera runtime key derivation.
 *
 * ZERO Sony encryption keys are stored in source or binary:
 *   1. Stage-1 (boot0) XTS key is derived directly from the camera's mapped
 *      mask BootROM (0xFFFF6984 index table -> 0xFFFFB800 scramble table).
 *   2. Stage-2 (eMMC user-area) XTS key is derived dynamically by reading and
 *      decrypting the 2 sectors spanning offset 0x239B0 of the camera's own
 *      eMMC boot0 EXBL loader into eSRAM and indexing 0xFFFFB800.
 */
#include "r5_payload.h"

#define SPACC_CTX_KEY1_OFF      0u
#define SPACC_CTX_IV_OFF        32u
#define SPACC_CTX_KEY2_OFF      48u

#define SPACC_CTRL_AES_XTS      ((2u << 0) | (10u << 8) | R5_BIT(14) | R5_BIT(15))
#define SPACC_CTRL_ENC          R5_BIT(24)

static uint32_t g_src_ddt[4] R5_DMA_BUF;
static uint32_t g_dst_ddt[4] R5_DMA_BUF;
static uint8_t  g_boot0_sec[1024] R5_DMA_BUF;

static int g_user_key_valid;
static uint8_t g_user_key[64];

static __attribute__((noinline)) void spacc_write_ctx(uint32_t off, const uint8_t *data, uint32_t len)
{
    for (uint32_t i = 0; i < len; i += 4u) {
        uint32_t w = (uint32_t)data[i] |
                     ((uint32_t)data[i + 1u] << 8) |
                     ((uint32_t)data[i + 2u] << 16) |
                     ((uint32_t)data[i + 3u] << 24);
        mmio_w32(R5_SPACC_CTX_KEY_BASE + off + i, w);
    }
}

void r5_spacc_load_key(const uint8_t key[64])
{
    spacc_write_ctx(SPACC_CTX_KEY1_OFF, key, 32u);
    spacc_write_ctx(SPACC_CTX_KEY2_OFF, key + 32u, 32u);
    mmio_w32(R5_SPACC_IRQ_EN, 0u);
    r5_dsb();
}

int r5_spacc_xts_sector(void *dst, const void *src, uint32_t lba, int encrypt)
{
    uint8_t iv[16];
    for (uint32_t i = 0; i < 16u; i++) {
        iv[i] = (i < 4u) ? (uint8_t)(lba >> (i * 8u)) : 0u;
    }
    spacc_write_ctx(SPACC_CTX_IV_OFF, iv, 16u);

    g_src_ddt[0] = (uint32_t)(uintptr_t)src;
    g_src_ddt[1] = 512u;
    g_src_ddt[2] = 0u;
    g_src_ddt[3] = 0u;

    g_dst_ddt[0] = (uint32_t)(uintptr_t)dst;
    g_dst_ddt[1] = 512u;
    g_dst_ddt[2] = 0u;
    g_dst_ddt[3] = 0u;
    r5_dmb_st();

    mmio_w32(R5_SPACC_SRC_PTR, (uint32_t)(uintptr_t)g_src_ddt);
    mmio_w32(R5_SPACC_DST_PTR, (uint32_t)(uintptr_t)g_dst_ddt);
    mmio_w32(R5_SPACC_OFFSET, 0u);
    mmio_w32(R5_SPACC_PRE_AAD, 0u);
    mmio_w32(R5_SPACC_POST_AAD, 0u);
    mmio_w32(R5_SPACC_PROC_LEN, 512u);
    mmio_w32(R5_SPACC_ICV_LEN, 0u);
    mmio_w32(R5_SPACC_ICV_OFF, 0u);
    mmio_w32(R5_SPACC_IV_OFF, 0u);
    mmio_w32(R5_SPACC_AUX_INFO, 0u);
    mmio_w32(R5_SPACC_SW_CTRL, 0u);
    /* KEY_SZ = 32 (half of 64-byte XTS key) for Cipher context 0 (Bit 31 = CIPHER) */
    mmio_w32(R5_SPACC_KEY_SZ, 32u | R5_SPACC_KEY_SZ_CIPHER);
    r5_dsb();

    uint32_t ctrl = SPACC_CTRL_AES_XTS | (encrypt ? SPACC_CTRL_ENC : 0u);
    mmio_w32(R5_SPACC_CTRL, ctrl);
    r5_dsb();

    uint32_t t0 = r5_timer_now();
    while ((((mmio_r32(R5_SPACC_FIFO_STAT)) >> 16) & 0x1FFu) == 0u) {
        if ((uint32_t)(r5_timer_now() - t0) > (R5_TIMER0_HZ / 10u)) {
            return -1;
        }
    }

    mmio_w32(R5_SPACC_STAT_POP, 1u);
    r5_dsb();
    uint32_t st = mmio_r32(R5_SPACC_STATUS);
    return (((st >> 24) & 0x7u) == 0u) ? 0 : -2;
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void r5_crypto_reset_cache(void)
{
    r5_memzero_explicit(g_user_key, sizeof(g_user_key));
    g_user_key_valid = 0;
}

static int is_valid_key_index_table(const uint8_t *p)
{
    uint32_t seen[32];
    for (uint32_t i = 0; i < 32u; i++) {
        seen[i] = 0u;
    }
    uint32_t nonzero = 0u;
    uint32_t distinct = 0u;
    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t w = rd_le32(p + i * 4u);
        if ((w & 0xFC00FFFEu) != 0u) {
            return 0;
        }
        uint32_t idx = (w >> 16) & 0x3FFu;
        if (idx != 0u) {
            nonzero++;
        }
        uint32_t wi = idx >> 5;
        uint32_t bit = 1u << (idx & 31u);
        if ((seen[wi] & bit) == 0u) {
            seen[wi] |= bit;
            distinct++;
        }
    }
    return (nonzero >= 32u && distinct >= 16u);
}

static void extract_key_from_table(const uint8_t *p, uint8_t out_key[64])
{
    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t word = rd_le32(p + i * 4u);
        uint32_t idx = (word >> 16) & 0x3FFu;
        out_key[i] = mmio_r8(R5_BOOTROM_SCRAMBLE + idx);
    }
}

int r5_crypto_ensure_user_key(void)
{
    if (g_user_key_valid) {
        r5_spacc_load_key(g_user_key);
        return 0;
    }

    uint8_t boot0_key[64];
    uint8_t cand_key[64];
    int in_boot0 = 0;
    int rc = -1;

    r5_memzero_explicit(boot0_key, sizeof(boot0_key));
    r5_memzero_explicit(cand_key, sizeof(cand_key));

    /* Step 1: Derive eMMC boot0 XTS key directly from mapped silicon BootROM */
    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t idx = mmio_r32(R5_BOOTROM_BOOT0_IDX + (uint64_t)i * 4u) & 0x3FFu;
        boot0_key[i] = mmio_r8(R5_BOOTROM_SCRAMBLE + idx);
    }

    /* Step 2: Read eMMC boot0 EXBL header (sector 0) */
    if (r5_mmc_select_part(1u) != 0) {
        rc = -1;
        goto cleanup;
    }
    in_boot0 = 1;

    if (r5_mmc_read_sectors(0u, g_boot0_sec, 1u) != 0) {
        rc = -2;
        goto cleanup;
    }

    /* Verify "EXBL" magic and extract loader start sector, load address, and size */
    if (g_boot0_sec[0] != 'E' || g_boot0_sec[1] != 'X' ||
        g_boot0_sec[2] != 'B' || g_boot0_sec[3] != 'L') {
        rc = -3;
        goto cleanup;
    }

    uint32_t start_sec = rd_le32(g_boot0_sec + 0x68u);
    uint32_t load_addr = rd_le32(g_boot0_sec + 0x6Cu);
    uint32_t load_len  = rd_le32(g_boot0_sec + 0x74u);

    if (load_addr < 0xFE040000u || load_addr > 0xFE042000u ||
        load_len < 0x100u || load_len > 0x100000u) {
        rc = -4;
        goto cleanup;
    }

    /* Step 3: Load boot0_key and locate + validate the 64-entry key-index table */
    r5_spacc_load_key(boot0_key);
    uint32_t hdr_span = load_addr - 0xFE040000u;
    uint32_t found_matches = 0u;

    /* Fast path: check known CXD90057 offset 0x239B0 first */
    if (0x239B0u >= hdr_span && (0x239B0u - hdr_span) + 0x100u <= load_len) {
        uint32_t enc_off = 0x239B0u - hdr_span;
        uint32_t rel_sec = enc_off / 512u;
        uint32_t in_sec  = enc_off % 512u;
        uint32_t need_secs = (in_sec + 0x100u > 512u) ? 2u : 1u;
        if (r5_mmc_read_sectors(start_sec + rel_sec, g_boot0_sec, need_secs) != 0) {
            rc = -5;
            goto cleanup;
        }
        for (uint32_t k = 0; k < need_secs; k++) {
            if (r5_spacc_xts_sector(g_boot0_sec + k * 512u,
                                    g_boot0_sec + k * 512u,
                                    start_sec + rel_sec + k, 0) != 0) {
                rc = -6;
                goto cleanup;
            }
        }
        if (is_valid_key_index_table(g_boot0_sec + in_sec)) {
            extract_key_from_table(g_boot0_sec + in_sec, cand_key);
            found_matches = 1u;
        }
    }

    /* Dynamic fallback: scan full decrypted boot0 loader if .rodata shifted */
    if (found_matches == 0u) {
        uint32_t n_secs = (load_len + 511u) / 512u;
        if (r5_mmc_read_sectors(start_sec, g_boot0_sec, 1u) != 0 ||
            r5_spacc_xts_sector(g_boot0_sec, g_boot0_sec, start_sec, 0) != 0) {
            rc = -6;
            goto cleanup;
        }
        for (uint32_t s = 0; s < n_secs; s++) {
            uint32_t win_bytes = 512u;
            if (s + 1u < n_secs) {
                if (r5_mmc_read_sectors(start_sec + s + 1u, g_boot0_sec + 512u, 1u) != 0 ||
                    r5_spacc_xts_sector(g_boot0_sec + 512u, g_boot0_sec + 512u,
                                        start_sec + s + 1u, 0) != 0) {
                    rc = -6;
                    goto cleanup;
                }
                win_bytes = 1024u;
            }
            for (uint32_t off = 0u; off < 512u && off + 256u <= win_bytes; off += 4u) {
                if (s * 512u + off + 256u > load_len) {
                    break;
                }
                if (is_valid_key_index_table(g_boot0_sec + off)) {
                    found_matches++;
                    if (found_matches == 1u) {
                        extract_key_from_table(g_boot0_sec + off, cand_key);
                    } else {
                        rc = -7;
                        goto cleanup;
                    }
                }
            }
            if (s + 1u < n_secs) {
                for (uint32_t j = 0; j < 512u; j++) {
                    g_boot0_sec[j] = g_boot0_sec[512u + j];
                }
            }
        }
    }

    if (found_matches != 1u) {
        rc = -7;
        goto cleanup;
    }

    /* Step 4: Switch back to eMMC User Area and verify FAT boot signature (0x55AA) */
    if (r5_mmc_select_part(0u) != 0) {
        rc = -8;
        goto cleanup;
    }
    in_boot0 = 0;

    if (r5_mmc_read_sectors(0u, g_boot0_sec, 2u) != 0) {
        rc = -8;
        goto cleanup;
    }
    if (g_boot0_sec[0] != '8' || g_boot0_sec[1] != '2' ||
        g_boot0_sec[2] != '4' || g_boot0_sec[3] != '6') {
        rc = -9;
        goto cleanup;
    }
    uint32_t n_parts = rd_le32(g_boot0_sec + 8u);
    if (n_parts > 62u) {
        n_parts = 62u;
    }
    uint32_t fat_lba = 0u;
    int fat_found = 0;
    for (uint32_t i = 0; i < n_parts; i++) {
        const uint8_t *e = g_boot0_sec + 32u + i * 16u;
        uint32_t p_start = rd_le32(e + 0u);
        uint32_t p_count = rd_le32(e + 4u);
        uint32_t p_type  = rd_le32(e + 8u);
        uint32_t p_flag  = rd_le32(e + 12u);
        if ((p_flag & 1u) != 0u && p_type == 5u && p_count > 0u) {
            fat_lba = p_start;
            fat_found = 1;
            break;
        }
    }
    if (!fat_found) {
        rc = -9;
        goto cleanup;
    }

    r5_spacc_load_key(cand_key);
    if (r5_mmc_read_sectors(fat_lba, g_boot0_sec, 1u) != 0 ||
        r5_spacc_xts_sector(g_boot0_sec, g_boot0_sec, fat_lba, 0) != 0) {
        rc = -10;
        goto cleanup;
    }
    if (g_boot0_sec[510] != 0x55u || g_boot0_sec[511] != 0xAAu) {
        rc = -11;
        goto cleanup;
    }

    for (uint32_t i = 0; i < 64u; i++) {
        g_user_key[i] = cand_key[i];
    }
    g_user_key_valid = 1;
    rc = 0;

cleanup:
    if (in_boot0) {
        (void)r5_mmc_select_part(0u);
    }
    if (rc != 0) {
        r5_crypto_reset_cache();
    }
    r5_memzero_explicit(boot0_key, sizeof(boot0_key));
    r5_memzero_explicit(cand_key, sizeof(cand_key));
    r5_memzero_explicit(g_boot0_sec, sizeof(g_boot0_sec));
    return rc;
}

int r5_crypto_get_user_key(uint8_t out_key[64])
{
    if (out_key == NULL) {
        return -1;
    }
    int rc = r5_crypto_ensure_user_key();
    if (rc != 0) {
        return rc;
    }
    for (uint32_t i = 0; i < 64u; i++) {
        out_key[i] = g_user_key[i];
    }
    return 0;
}
