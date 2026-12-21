/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Pure-RAM RegMatrix Col=11 Sensor Mode Probe (regmatrix_probe_p5_46 / p6_44 / p7_43)
 * for Sony A7R V (ILCE-7RM5, CXD90057 Mira + CXD90058 Cetus, stock FW 4.00).
 *
 * Strictly obeys docs/INCIDENT_ROUTE_A_BC0015.md:
 *   - ZERO writes to 0x0119E040..0x0119E33F (BACKUP.BIN subsystem 0xbc shadow).
 *   - ZERO modifications to 0x0095CCFC (read-only load/image sentinel only).
 *   - ZERO code caves, ZERO Open Gate / av-cam / initrd / og_patch / LZMA.
 *   - Hooks ONLY two loader_emmc.bin sites:
 *       1. PATCH_WBI2_VA (0xFE051304): WBI2 -> cldboot
 *       2. PATCH_PREKRNE_BL_VA (0xFE04F474): Pre-KRNE PCIe hook
 *     Strictly DOES NOT hook PATCH_PREKERN_BL_VA (0xFE04EB00).
 *
 * Applies exactly 5 pre-image-checked u32 patches in Cetus cpapp-b.bin DRAM:
 *   1. 0x00381144 (+0x00279144): 0xF77FF1DC -> 0xBF00E014 (b.n 0x381170; nop)
 *      Skips SLVS-EC error Backup_write_multi/sync_subsystem (0x0095E046) and
 *      ElectrostaticError crash so non-viable modes remain observable without
 *      touching flash or crashing.
 *   2. 0x011024C0 (+0x00FFA4C0): RegMatrix col=11 row 0 (reg 0x0001) = PROBE_REG0001
 *   3. 0x011024F0 (+0x00FFA4F0): RegMatrix col=11 row 2 (reg 0x0005) = 0x00
 *   4. 0x01102568 (+0x00FFA568): RegMatrix col=11 row 7 (reg 0x000E) = 0x00
 *   5. 0x01102580 (+0x00FFA580): RegMatrix col=11 row 8 (reg 0x0010) = 0x00
 */
#include "r5_payload.h"
#include "r5_fw400_abi.h"

#ifndef PROBE_REG0001
#error "regmatrix_probe.c requires -DPROBE_REG0001=0x46|0x44|0x43|0x45"
#endif

_Static_assert(PROBE_REG0001 == 0x46u || PROBE_REG0001 == 0x44u ||
               PROBE_REG0001 == 0x43u || PROBE_REG0001 == 0x45u,
               "PROBE_REG0001 must be one of 0x46, 0x44, 0x43, 0x45");

/* Read-only OSPI load-completion sentinels (NEVER modified) */
#define PROBE_SENTINEL_COL11_OFF    CPAPP_REGMATRIX_COL11_SEL_OFF /* 0x00FFADC8 (VA 0x01102DC8) */
#define PROBE_SENTINEL_COL11_VAL    0x0000000Bu
#define PROBE_SENTINEL_SAVE_OFF     0x00854CFCu                   /* VA 0x0095CCFC (READ-ONLY!) */
#define PROBE_SENTINEL_SAVE_VAL     0xF8C0F001u

struct r5_u32_patch {
    uint32_t off;
    uint32_t expect;
    uint32_t repl;
};

static const struct r5_u32_patch g_probe_patches[5] = {
    /* 1. VA 0x00381144: skip 0x0095E046 Backup flush & ElectrostaticError crash -> b.n 0x381170; nop */
    { CPAPP_SLVSEC_ERR_HOOK_OFF,    CPAPP_SLVSEC_ERR_HOOK_ORIG, CPAPP_SLVSEC_ERR_SAFE_BRANCH },
    /* 2. VA 0x011024C0: RegMatrix col=11 row 0 (reg 0x0001) -> PROBE_REG0001 */
    { CPAPP_REGMAT_C11_R0_OFF,      0x45454B47u, (((uint32_t)PROBE_REG0001) << 24) | 0x00454B47u },
    /* 3. VA 0x011024F0: RegMatrix col=11 row 2 (reg 0x0005 WINWV_EN) -> 0x00 */
    { CPAPP_REGMAT_C11_R2_OFF,      0x04050505u, 0x00050505u },
    /* 4. VA 0x01102568: RegMatrix col=11 row 7 (reg 0x000E ZAF_WIN0) -> 0x00 */
    { CPAPP_REGMAT_C11_R7_OFF,      0x050B0F0Fu, 0x000B0F0Fu },
    /* 5. VA 0x01102580: RegMatrix col=11 row 8 (reg 0x0010 ZAF_WIN1) -> 0x00 */
    { CPAPP_REGMAT_C11_R8_OFF,      0x1C161212u, 0x00161212u },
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
 * window, polls both read-only load sentinels, verifies all 5 pre-image words
 * before writing anything, applies the 5 atomic word writes with per-word
 * dc cvac + dsb sy + per-word non-posted PCIe readback, and tail-calls
 * MIRA_SEND_KRNE_VA(ctx).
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

            /* 1. Poll OSPI load-ready read-only sentinels (NEVER modified) */
            uint32_t loaded = 0u;
            for (uint32_t i = 0; i < 500000u; i++) {
                if (mmio_r32(cp_va + PROBE_SENTINEL_COL11_OFF) == PROBE_SENTINEL_COL11_VAL &&
                    mmio_r32(cp_va + PROBE_SENTINEL_SAVE_OFF) == PROBE_SENTINEL_SAVE_VAL) {
                    loaded = 1u;
                    break;
                }
            }

            /* 2. Full pre-image verification across all 5 target words */
            uint32_t pre_ok = loaded;
            for (uint32_t i = 0; pre_ok && i < 5u; i++) {
                if (mmio_r32(cp_va + g_probe_patches[i].off) != g_probe_patches[i].expect) {
                    pre_ok = 0u;
                }
            }

            /* 3. Write all 5 words + per-word dc cvac + dsb sy + per-word PCIe readback */
            if (pre_ok) {
                for (uint32_t i = 0; i < 5u; i++) {
                    uint64_t dst = cp_va + g_probe_patches[i].off;
                    mmio_w32(dst, g_probe_patches[i].repl);
                    dcache_clean_poc(dst);
                }
                __asm__ volatile("dsb sy" ::: "memory");
                for (uint32_t i = 0; i < 5u; i++) {
                    (void)mmio_r32(cp_va + g_probe_patches[i].off);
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
