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

static void spacc_write_ctx(uint32_t off, const uint8_t *data, uint32_t len)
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
    /* KEY_SZ = 32 (half of 64-byte XTS key) for context 0 */
    mmio_w32(R5_SPACC_KEY_SZ, 32u);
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
    for (uint32_t i = 0; i < sizeof(g_user_key); i++) {
        g_user_key[i] = 0u;
    }
    g_user_key_valid = 0;
}

int r5_crypto_ensure_user_key(void)
{
    if (g_user_key_valid) {
        r5_spacc_load_key(g_user_key);
        return 0;
    }

    /* Step 1: Derive eMMC boot0 XTS key directly from mapped silicon BootROM */
    uint8_t boot0_key[64];
    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t idx = mmio_r32(R5_BOOTROM_BOOT0_IDX + (uint64_t)i * 4u) & 0x3FFu;
        boot0_key[i] = mmio_r8(R5_BOOTROM_SCRAMBLE + idx);
    }

    /* Step 2: Read eMMC boot0 EXBL header (sector 0) */
    if (r5_mmc_select_part(1u) != 0) {
        return -1;
    }
    if (r5_mmc_read_sectors(0u, g_boot0_sec, 1u) != 0) {
        (void)r5_mmc_select_part(0u);
        return -2;
    }

    /* Verify "EXBL" magic and extract loader start sector & load address */
    if (g_boot0_sec[0] != 'E' || g_boot0_sec[1] != 'X' ||
        g_boot0_sec[2] != 'B' || g_boot0_sec[3] != 'L') {
        (void)r5_mmc_select_part(0u);
        return -3;
    }

    uint32_t start_sec = rd_le32(g_boot0_sec + 0x68u);
    uint32_t load_addr = rd_le32(g_boot0_sec + 0x6Cu);
    uint32_t load_len  = rd_le32(g_boot0_sec + 0x74u);

    if (load_addr < 0xFE040000u || load_addr > 0xFE042000u) {
        (void)r5_mmc_select_part(0u);
        return -4;
    }

    /* Offset 0x239B0 inside esram_0xfe040000 holds the 64-entry user-key index table */
    uint32_t hdr_span = load_addr - 0xFE040000u;
    if (0x239B0u < hdr_span || (0x239B0u - hdr_span) + 0x100u > load_len) {
        (void)r5_mmc_select_part(0u);
        return -5;
    }
    uint32_t enc_off = 0x239B0u - hdr_span;
    uint32_t rel_sec = enc_off / 512u;
    uint32_t in_sec  = enc_off % 512u;

    if (r5_mmc_read_sectors(start_sec + rel_sec, g_boot0_sec, 2u) != 0) {
        (void)r5_mmc_select_part(0u);
        return -6;
    }

    /* Switch back to eMMC User Data Area immediately */
    int sw_rc = r5_mmc_select_part(0u);

    /* Step 3: Decrypt the 2 loader sectors with boot0_key and look up user_key */
    r5_spacc_load_key(boot0_key);
    int d0 = r5_spacc_xts_sector(g_boot0_sec, g_boot0_sec, start_sec + rel_sec, 0);
    int d1 = r5_spacc_xts_sector(g_boot0_sec + 512u, g_boot0_sec + 512u, start_sec + rel_sec + 1u, 0);

    for (uint32_t i = 0; i < 64u; i++) {
        boot0_key[i] = 0u;
    }
    if (sw_rc != 0 || d0 != 0 || d1 != 0) {
        return -7;
    }

    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t word = rd_le32(g_boot0_sec + in_sec + i * 4u);
        uint32_t idx = (word >> 16) & 0x3FFu;
        g_user_key[i] = mmio_r8(R5_BOOTROM_SCRAMBLE + idx);
    }
    for (uint32_t i = 0; i < sizeof(g_boot0_sec); i++) {
        g_boot0_sec[i] = 0u;
    }

    r5_spacc_load_key(g_user_key);
    g_user_key_valid = 1;
    return 0;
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
