/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Standalone Single-Purpose Recovery Payload: opengate_reset_bc0015.bin
 * for Sony A7R V (ILCE-7RM5, CXD90057 Mira + CXD90058 Cetus, stock FW 4.00).
 *
 * Purpose (see docs/INCIDENT_ROUTE_A_BC0015.md):
 *   Cleanly restores Cetus BACKUP.BIN subsystem 0xbc item 0x00BC0015
 *   (0x0119E240..0x0119E2BF, 128 bytes -> factory stock all 0xFF) and resets
 *   the SLVS-EC error counter byte at 0x0119E300 (0x00BC001C[0] -> 0x00),
 *   while preserving 0x00BC0016, 0x00BC0017, 0x00BC0018 and the remainder of
 *   0x00BC001C via Sony's native Backup_read_multi -> Backup_write_multi ->
 *   sync_subsystem path.
 *
 * Strict isolation guarantees:
 *   - Standalone source & build target (`make reset-bc0015`), excluded from
 *     all / chainload / opengate builds.
 *   - ZERO Open Gate, av-cam.bin, initrd.img, or libmpr.so / og_patch code.
 *   - Hooks ONLY two loader_emmc.bin sites:
 *       1. PATCH_WBI2_VA (0xFE051304): WBI2 -> cldboot
 *       2. PATCH_PREKRNE_BL_VA (0xFE04F474): Pre-KRNE PCIe hook
 *     Strictly DOES NOT hook PATCH_PREKERN_BL_VA (0xFE04EB00).
 *   - Strictly DOES NOT modify 0x0095CCFC (read-only pre-image check only).
 */
#include "r5_payload.h"
#include "r5_fw400_abi.h"

/* cpapp-b.bin (LOAD_VA = 0x00108000) offsets for strict 5-point pre-image check */
#define RESET_HOOK_OFF          0x00854CDCu /* VA 0x0095CCDC: bl 0x00380F0C */
#define RESET_HOOK_ORIG         0xF116F624u
#define RESET_HOOK_NEW          0xFA44F292u /* VA 0x0095CCDC: bl 0x00BEF168 */

#define RESET_SAVE_CHK_OFF      0x00854CFCu /* VA 0x0095CCFC: bl 0x0095DE80 (READ-ONLY!) */
#define RESET_SAVE_CHK_ORIG     0xF8C0F001u

#define RESET_VENEER_TAIL_OFF   0x00AE7164u /* VA 0x00BEF164: last linker veneer word */
#define RESET_VENEER_TAIL_ORIG  0x005D55E8u

#define RESET_LOAD_SENTINEL_OFF 0x00CAB6DCu /* VA 0x00DB36DC: Table A[0] load sentinel */
#define RESET_LOAD_SENTINEL_VAL 0x00005000u

#define RESET_CAVE_OFF          0x00AE7168u /* VA 0x00BEF168..0x00BEF19B (52 B = 13 u32) */
#define RESET_CAVE_WORDS        13u

/*
 * Verified Thumb-2 recovery cave @ VA 0x00BEF168 (52 bytes = 13 uint32_t):
 *   1. Calls stock 0x00380F0C (Backup_read_multi(0xbc)) and preserves r0 in r4.
 *   2. Fills 0x0119E240..0x0119E2BF (32 x u32 = 128 B = 0x00BC0015) with 0xFF.
 *   3. Clears [0x0119E300] (0x00BC001C[0] SLVS-EC error counter) to 0x00.
 *   4. Executes dsb sy, calls 0x0095DE6A (Backup_write_multi(0xbc)) and
 *      0x0095DEB6 (sync_subsystem(0xbc)), then returns saved r0.
 */
static const uint32_t g_reset_bc0015_cave[RESET_CAVE_WORDS] = {
    0xF791B510u, /* 0x00BEF168: push {r4, lr}; bl 0x00380f0c (hi) */
    0x4604DECFu, /* 0x00BEF16C: bl 0x00380f0c (lo); mov r4, r0    */
    0x2040F24Eu, /* 0x00BEF170: movw r0, #0xe240                  */
    0x1019F2C0u, /* 0x00BEF174: movt r0, #0x0119                  */
    0x31FFF04Fu, /* 0x00BEF178: mov.w r1, #0xffffffff             */
    0xF8402220u, /* 0x00BEF17C: movs r2, #32; str.w r1,[r0],#4(hi)*/
    0x3A011B04u, /* 0x00BEF180: str.w (lo); subs r2, #1           */
    0xF880D1FBu, /* 0x00BEF184: bne.n 0xbef17e; strb.w r2,[r0,#64]*/
    0xF3BF2040u, /* 0x00BEF188: strb.w (lo); dsb sy (hi)          */
    0xF56E8F4Fu, /* 0x00BEF18C: dsb sy (lo); bl 0x0095de6a (hi)   */
    0xF56EFE6Cu, /* 0x00BEF190: bl 0x0095de6a(lo); bl 0x95deb6(hi)*/
    0x4620FE90u, /* 0x00BEF194: bl 0x0095deb6(lo); mov r0, r4     */
    0xBF00BD10u, /* 0x00BEF198: pop {r4, pc}; nop                 */
};

static uint8_t g_sec_dma[512] R5_DMA_BUF;

static void fatal_halt(uint32_t code) __attribute__((noreturn));
static void fatal_halt(uint32_t code)
{
    uint32_t n_blinks = (code >= 1u && code <= 9u) ? code : 1u;
    for (;;) {
        for (uint32_t i = 0; i < n_blinks; i++) {
            r5_led_set(1);
            r5_mdelay(150u);
            r5_led_set(0);
            r5_mdelay(180u);
        }
        r5_mdelay(900u);
    }
}

static void derive_boot0_key(uint8_t key[64])
{
    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t idx = mmio_r32(R5_BOOTROM_BOOT0_IDX + (uint64_t)i * 4u) & 0x3FFu;
        key[i] = mmio_r8(R5_BOOTROM_SCRAMBLE + idx);
    }
}

static __attribute__((noinline)) void copy_u32_words(uint32_t *dst, const uint32_t *src, uint32_t n_words)
{
    for (uint32_t i = 0; i < n_words; i++) {
        dst[i] = src[i];
    }
}

static __attribute__((noinline)) void memzero_u8(void *p, uint32_t n)
{
    r5_memzero_explicit(p, n);
}

static inline void dcache_clean_pou(uint64_t va)
{
    __asm__ volatile("dc cvau, %0" :: "r"(va) : "memory");
}

static inline void dcache_clean_poc(uint64_t va)
{
    __asm__ volatile("dc cvac, %0" :: "r"(va) : "memory");
}

static uint32_t encode_bl(uint64_t from_va, uint64_t to_va)
{
    int64_t diff = (int64_t)to_va - (int64_t)from_va;
    return 0x94000000u | (((uint32_t)(diff >> 2)) & 0x03FFFFFFu);
}

/*
 * Invoked by Mira loader_emmc.bin at 0xFE04F474 right before send_krne_to_cetus.
 * Maps ONLY Cetus cpapp-b.bin at 0x800108000 over Mira's active PCIe outbound
 * window, enforces all 5 strict pre-image checks, writes & readback-verifies
 * the 52-byte recovery cave before patching 0x0095CCDC, flushes with dc cvac +
 * dsb sy + non-posted PCIe readbacks, and hands off to MIRA_SEND_KRNE_VA(ctx).
 */
static void r5_mira_pre_krne_hook(void *ctx)
{
    ((r5_mira_udelay_fn)(uintptr_t)MIRA_UDELAY_VA)(400000ull);

    uint64_t outbound_base = *(volatile uint64_t *)((uintptr_t)ctx + 0xF8u);

    uint32_t link_ok = 0u;
    for (uint32_t i = 0; i < 500000u; i++) {
        if (((r5_mira_pcie_ltssm_fn)(uintptr_t)MIRA_PCIE_LTSSM_VA)() == 0x11u) {
            link_ok = 1u;
            break;
        }
    }

    if (link_ok) {
        uint64_t pci_addr = outbound_base + 0x800108000ull;
        if (((r5_mira_pcie_map_outbound_fn)(uintptr_t)MIRA_PCIE_MAP_OUTBOUND_VA)(
                pci_addr, 0x01100000ull) == 0) {
            uint64_t cp_va = ((r5_mira_pcie_xlat_addr_fn)(uintptr_t)MIRA_PCIE_XLAT_ADDR_VA)(pci_addr);

            /* 1. Wait for Cetus Ld Config MEM:2 and verify 4 non-zero pre-image sentinels */
            uint32_t pre_ok = 0u;
            for (uint32_t i = 0; i < 500000u; i++) {
                if (mmio_r32(cp_va + RESET_HOOK_OFF) == RESET_HOOK_ORIG &&
                    mmio_r32(cp_va + RESET_SAVE_CHK_OFF) == RESET_SAVE_CHK_ORIG &&
                    mmio_r32(cp_va + RESET_VENEER_TAIL_OFF) == RESET_VENEER_TAIL_ORIG &&
                    mmio_r32(cp_va + RESET_LOAD_SENTINEL_OFF) == RESET_LOAD_SENTINEL_VAL) {
                    pre_ok = 1u;
                    break;
                }
            }

            /* 5th pre-image check: all 13 cave words (0x00AE7168..0x00AE719B) must be 0 */
            if (pre_ok) {
                for (uint32_t i = 0; i < RESET_CAVE_WORDS; i++) {
                    if (mmio_r32(cp_va + RESET_CAVE_OFF + i * 4u) != 0u) {
                        pre_ok = 0u;
                        break;
                    }
                }
            }

            if (pre_ok) {
                /* 2. Write Cave (13 words @ cp_va + 0x00AE7168) + dc cvac per word */
                for (uint32_t i = 0; i < RESET_CAVE_WORDS; i++) {
                    uint64_t dst = cp_va + RESET_CAVE_OFF + i * 4u;
                    mmio_w32(dst, g_reset_bc0015_cave[i]);
                    dcache_clean_poc(dst);
                }
                __asm__ volatile("dsb sy" ::: "memory");

                /* Readback-verify all 13 cave words before touching the hook site */
                uint32_t cave_ok = 1u;
                for (uint32_t i = 0; i < RESET_CAVE_WORDS; i++) {
                    if (mmio_r32(cp_va + RESET_CAVE_OFF + i * 4u) != g_reset_bc0015_cave[i]) {
                        cave_ok = 0u;
                        break;
                    }
                }

                if (cave_ok) {
                    /* 3. Write Hook (4 B @ cp_va + 0x00854CDC = bl 0x00BEF168) */
                    mmio_w32(cp_va + RESET_HOOK_OFF, RESET_HOOK_NEW);
                    dcache_clean_poc(cp_va + RESET_HOOK_OFF);
                    __asm__ volatile("dsb sy" ::: "memory");
                    /* Non-posted PCIe readbacks of Cave first word and Hook word */
                    (void)mmio_r32(cp_va + RESET_CAVE_OFF);
                    (void)mmio_r32(cp_va + RESET_HOOK_OFF);
                }
            }
        }
    }

    ((r5_mira_send_krne_fn)(uintptr_t)MIRA_SEND_KRNE_VA)(ctx);
}

static __attribute__((noinline)) int apply_u32_patch(uint64_t va, uint32_t expect, uint32_t replacement)
{
    if (mmio_r32(va) != expect) {
        return -1;
    }
    mmio_w32(va, replacement);
    dcache_clean_pou(va);
    r5_dsb();
    return 0;
}

static void jump_to_loader_emmc(uint32_t entry_addr) __attribute__((noreturn));
static void jump_to_loader_emmc(uint32_t entry_addr)
{
    __asm__ volatile(
        "msr daifset, #0xf\n\t"
        "dsb sy\n\t"
        "ic iallu\n\t"
        "dsb sy\n\t"
        "isb\n\t"
        "mov x0, %0\n\t"
        "br x0\n\t"
        :
        : "r"((uint64_t)entry_addr)
        : "x0", "memory"
    );
    for (;;) {
        __asm__ volatile("wfe");
    }
}

void r5_main(void)
{
    uint32_t entry_addr = MIRA_LOADER_ENTRY_VA;
    uint8_t boot0_key[64];

    r5_timer_init();
    r5_led_init();

    int rc = r5_mmc_init();
    if (rc != 0) {
        fatal_halt((uint32_t)(-rc));
    }
    rc = r5_mmc_select_part(1u);
    if (rc != 0) {
        fatal_halt((uint32_t)(-rc));
    }

    rc = r5_mmc_read_sectors(0u, (void *)(uintptr_t)EXBL_HDR_VA, EXBL_HDR_SECS);
    if (rc != 0) {
        fatal_halt((uint32_t)(-rc));
    }

    if (mmio_r32(EXBL_HDR_VA) != 0x4C425845u) { /* "EXBL" */
        fatal_halt(1u);
    }

    uint32_t start_sec  = mmio_r32(EXBL_HDR_VA + EXBL_OFF_START_SEC);
    uint32_t load_addr  = mmio_r32(EXBL_HDR_VA + EXBL_OFF_LOAD_ADDR);
    entry_addr          = mmio_r32(EXBL_HDR_VA + EXBL_OFF_ENTRY_ADDR);
    uint32_t total_size = mmio_r32(EXBL_HDR_VA + EXBL_OFF_TOTAL_SIZE);

    if (start_sec < EXBL_HDR_SECS || start_sec > 1024u ||
        load_addr < 0xFE040800u || load_addr > 0xFE048000u ||
        total_size < 0x1000u || total_size > 0x00040000u ||
        (total_size & 0x1FFu) != 0u ||
        entry_addr < load_addr || entry_addr >= load_addr + total_size ||
        (entry_addr & 3u) != 0u) {
        fatal_halt(2u);
    }

    uint32_t n_secs = total_size / 512u;
    rc = r5_mmc_read_sectors(start_sec, (void *)(uintptr_t)load_addr, n_secs);
    if (rc != 0) {
        fatal_halt((uint32_t)(-rc));
    }

    derive_boot0_key(boot0_key);
    r5_spacc_load_key(boot0_key);

    for (uint32_t s = 0; s < n_secs; s++) {
        uint32_t *sec_dst = (uint32_t *)(uintptr_t)(load_addr + s * 512u);
        copy_u32_words((uint32_t *)(void *)g_sec_dma, sec_dst, 128u);
        rc = r5_spacc_xts_sector(g_sec_dma, g_sec_dma, start_sec + s, 0);
        if (rc != 0) {
            memzero_u8(boot0_key, sizeof(boot0_key));
            memzero_u8(g_sec_dma, sizeof(g_sec_dma));
            fatal_halt((uint32_t)(-rc));
        }
        copy_u32_words(sec_dst, (const uint32_t *)(const void *)g_sec_dma, 128u);
    }

    memzero_u8(boot0_key, sizeof(boot0_key));
    r5_spacc_load_key(boot0_key);
    memzero_u8(g_sec_dma, sizeof(g_sec_dma));
    r5_dsb();

    if (mmio_r32(LDRBKUP_VA) != LDRBKUP_MAGIC_LE) {
        fatal_halt(6u);
    }
    if (mmio_r32((uint64_t)entry_addr + 4u) != 0xD518C001u) { /* msr vbar_el1, x1 */
        fatal_halt(7u);
    }

    /* Hook #1: WBI2 -> cldboot (0xFE051304) */
    (void)apply_u32_patch(PATCH_WBI2_VA, PATCH_WBI2_ORIG, PATCH_WBI2_NEW);

    /* Hook #2: Pre-KRNE PCIe hook (0xFE04F474); NO Pre-Kernel hook (0xFE04EB00) */
    (void)apply_u32_patch(PATCH_PREKRNE_BL_VA, PATCH_PREKRNE_BL_ORIG,
                          encode_bl(PATCH_PREKRNE_BL_VA,
                                    (uint64_t)(uintptr_t)&r5_mira_pre_krne_hook));

    /* Populate Mira BootROM handoff state and jump to loader_emmc.bin */
    mmio_w32(MIRA_HANDOFF_BASE + 0x00u, load_addr);
    mmio_w32(MIRA_HANDOFF_BASE + 0x04u, total_size);
    mmio_w32(MIRA_HANDOFF_BASE + 0x08u, 0u);
    mmio_w32(MIRA_HANDOFF_BASE + 0x0Cu, entry_addr);
    mmio_w32(MIRA_HANDOFF_BOOTDEV,
             (mmio_r8(EXBL_HDR_VA + EXBL_OFF_BOOT0_FLAG) != 0u) ? 4u : 0u);
    mmio_w32(MIRA_HANDOFF_BOOTFLAG, 1u);
    if ((mmio_r32(MIRA_SCU_BOOTPIN_STS) & R5_BIT(5)) == 0u) {
        mmio_w32(MIRA_BOOTROM_PIN_REG, 1u);
    }
    r5_dsb();

    jump_to_loader_emmc(entry_addr);
}
