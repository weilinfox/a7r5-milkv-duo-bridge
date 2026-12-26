/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Plan B Phase-2 Pure-RAM PDAF-Sync & Vertical Height Expansion Probe Suite
 * (planb_p2_pdaf / planb_p2_h2800 / planb_p2_h3168) for Sony A7R V
 * (ILCE-7RM5, CXD90057 Mira + CXD90058 Cetus, stock FW 4.00).
 *
 * Strictly obeys docs/INCIDENT_ROUTE_A_BC0015.md:
 *   - ZERO writes to 0x0119E040..0x0119E33F (BACKUP.BIN subsystem 0xbc shadow),
 *     0x01E50710..0x01EC9950, or ANY Backup shadow RAM (all VAs <= 0x01102583).
 *   - ZERO modifications to 0x0095CCFC (read-only load/image sentinel ONLY).
 *   - ZERO modifications to 0x011024C0 (Reg 0x0001 = 0x45 stays 100% untouched).
 *   - ZERO code caves, ZERO Open Gate / av-cam / initrd / og_patch / LZMA.
 *   - Hooks ONLY two loader_emmc.bin sites:
 *       1. PATCH_WBI2_VA (0xFE051304): WBI2 -> cldboot
 *       2. PATCH_PREKRNE_BL_VA (0xFE04F474): Pre-KRNE PCIe hook
 *     Strictly DOES NOT hook PATCH_PREKERN_BL_VA (0xFE04EB00).
 *
 * Modes (-DPROBE_MODE):
 *   0 (planb_p2_pdaf):  ST=73 (0x0049), SZ=1347 (0x0543), ActiveH=2672, DELTA_H=0
 *                       Verifies 100% elimination of 60-phys-row Blue-deficit
 *                       yellow stripes via DDX/ScTable+0x95E/DEFDET/Table E sync.
 *   1 (planb_p2_h2800): ST=441 (0x01B9), SZ=1411 (0x0583), ActiveH=2800, DELTA_H=128
 *                       Verifies single-frame vertical expansion 2672 -> 2800
 *                       squashed cleanly into stock 3840x2160.
 *   2 (planb_p2_h3168): ST=73 (0x0049), SZ=1595 (0x063B), ActiveH=3168, DELTA_H=496
 *                       Verifies FULL 4752x3168 3:2 single-frame readout
 *                       squashed cleanly into stock 3840x2160 at 24p/25p/30p.
 */
#include "r5_payload.h"
#include "r5_fw400_abi.h"

#ifndef PROBE_MODE
#error "planb_p2_probe.c requires -DPROBE_MODE=0|1|2"
#endif

_Static_assert(PROBE_MODE == 0 || PROBE_MODE == 1 || PROBE_MODE == 2,
               "PROBE_MODE must be 0 (pdaf), 1 (h2800), or 2 (h3168)");

#ifndef PROBE_SQUASH
#define PROBE_SQUASH    0
#endif
_Static_assert(PROBE_SQUASH == 0 || PROBE_SQUASH == 1,
               "PROBE_SQUASH must be 0 or 1");

#ifndef PROBE_REG19_VAL
#define PROBE_REG19_VAL 0
#endif
_Static_assert(PROBE_REG19_VAL == 0 || PROBE_REG19_VAL == 0x2Du,
               "PROBE_REG19_VAL must be 0 (stock 0x42) or 0x2D");

#ifndef PROBE_P2C_FULL
#define PROBE_P2C_FULL  0
#endif
_Static_assert(PROBE_P2C_FULL == 0 ||
               (PROBE_P2C_FULL == 1 && PROBE_MODE == 2 && PROBE_SQUASH == 1 && PROBE_REG19_VAL == 0),
               "PROBE_P2C_FULL=1 requires PROBE_MODE=2, PROBE_SQUASH=1, PROBE_REG19_VAL=0");

#if PROBE_MODE == 0
#define P2_WINWV_ST     0x0049u /* 73 */
#define P2_WINWV_SZ     0x0543u /* 1347 -> ActiveH 2672 */
#define P2_Y_PDAF       2u
#define P2_CROP_Y       0u
#define P2_OPT_Y        78u
#define P2_DELTA_H      0u
#elif PROBE_MODE == 1
#define P2_WINWV_ST     0x01B9u /* 441 */
#define P2_WINWV_SZ     0x0583u /* 1411 -> ActiveH 2800 */
#define P2_Y_PDAF       186u
#define P2_CROP_Y       184u
#define P2_OPT_Y        446u
#define P2_ACTIVE_H     0x0AF0u /* 2800 */
#define P2_RDLINES      0x05B1u /* 1457 */
#define P2_V_ST         0x1260u /* 4704 */
#define P2_V_PH         0x0F10u /* 3856 */
#define P2_DELTA_H      128u
#elif PROBE_MODE == 2
#define P2_WINWV_ST     0x0049u /* 73 */
#define P2_WINWV_SZ     0x063Bu /* 1595 -> ActiveH 3168 */
#define P2_Y_PDAF       2u
#define P2_CROP_Y       0u
#define P2_OPT_Y        78u
#define P2_ACTIVE_H     0x0C60u /* 3168 */
#define P2_RDLINES      0x0669u /* 1641 */
#define P2_V_ST         0x14C9u /* 5321 */
#define P2_V_PH         0x0301u /* 769 */
#define P2_DELTA_H      496u
#endif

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

static const struct r5_u32_patch g_p2_patches[] = {
    /* 0. VA 0x00381144: skip 0x0095E046 Backup flush & ElectrostaticError crash -> b.n 0x381170; nop */
    { CPAPP_SLVSEC_ERR_HOOK_OFF, CPAPP_SLVSEC_ERR_HOOK_ORIG, CPAPP_SLVSEC_ERR_SAFE_BRANCH },
    /* 1. VA 0x011024F0: RegMatrix col=11 row 2 (reg 0x0005 WINWV_EN=1, ZAF=0) */
    { CPAPP_REGMAT_C11_R2_OFF,   0x04050505u, 0x01050505u },
    /* 2. VA 0x01102508: RegMatrix col=11 row 3 (reg 0x0006 WINWV_ST[7:0]) */
    { CPAPP_REGMAT_C11_R3_OFF,   0x4745DBDDu, ((P2_WINWV_ST & 0xFFu) << 24) | 0x0045DBDDu },
    /* 3. VA 0x01102520: RegMatrix col=11 row 4 (reg 0x0007 WINWV_ST[15:8]) */
    { CPAPP_REGMAT_C11_R4_OFF,   0x00040505u, (((P2_WINWV_ST >> 8) & 0xFFu) << 24) | 0x00040505u },
    /* 4. VA 0x01102538: RegMatrix col=11 row 5 (reg 0x0008 WINWV_SZ[7:0]) */
    { CPAPP_REGMAT_C11_R5_OFF,   0x7A3D614Bu, ((P2_WINWV_SZ & 0xFFu) << 24) | 0x003D614Bu },
    /* 5. VA 0x01102550: RegMatrix col=11 row 6 (reg 0x0009 WINWV_SZ[15:8]) */
    { CPAPP_REGMAT_C11_R6_OFF,   0x0C040102u, (((P2_WINWV_SZ >> 8) & 0xFFu) << 24) | 0x00040102u },
    /* 6. VA 0x01102568: RegMatrix col=11 row 7 (reg 0x000E ZAF_WIN0) -> 0x00 */
    { CPAPP_REGMAT_C11_R7_OFF,   0x050B0F0Fu, 0x000B0F0Fu },
    /* 7. VA 0x01102580: RegMatrix col=11 row 8 (reg 0x0010 ZAF_WIN1) -> 0x00 */
    { CPAPP_REGMAT_C11_R8_OFF,   0x1C161212u, 0x00161212u },
    /* 8-9. VA 0x00D58498 / 0x00D584A4: DDX PDAF vertical origin (0x0880 / 0x08C0) */
    { CPAPP_DDX_PDAF_0880_OFF,   0x00FA01F9u, (P2_Y_PDAF << 16) | 0x01F9u },
    { CPAPP_DDX_PDAF_08C0_OFF,   0x00FA01F9u, (P2_Y_PDAF << 16) | 0x01F9u },
    /* 10-11. VA 0x00D15FAC / 0x00D16B64: ScTable s0/s1 +0x95E y_pdaf */
    { CPAPP_SC_0880_S0_95C_OFF,  0x00FA0101u, (P2_Y_PDAF << 16) | 0x0101u },
    { CPAPP_SC_0880_S1_95C_OFF,  0x00FA0101u, (P2_Y_PDAF << 16) | 0x0101u },
    /* 12-13. VA 0x00DB3940 / 0x00DB3954: DEFDET idx=23/24 crop_y */
    { CPAPP_DEFDET_0880_Y_OFF,   0x00F8000Au, (P2_CROP_Y << 16) | 0x000Au },
    { CPAPP_DEFDET_08C0_Y_OFF,   0x00F8000Au, (P2_CROP_Y << 16) | 0x000Au },
    /* 14-15. VA 0x00EA530C / 0x00EA5318: Table E idx=23/24 optical Y */
    { CPAPP_TABLE_E_I23_Y_OFF,   0x00E2023Eu, 0x00E20000u | P2_OPT_Y },
    { CPAPP_TABLE_E_I24_Y_OFF,   0x023E0032u, (P2_OPT_Y << 16) | 0x0032u },
#if PROBE_MODE != 0
    /* 16-17. VA 0x00EA4A48 / 0x00EA4A70: Table I0 idx=23/24 ActiveH */
    { CPAPP_TABLE_I0_I23_H_OFF,  0x0A70000Au, (P2_ACTIVE_H << 16) | 0x000Au },
    { CPAPP_TABLE_I0_I24_H_OFF,  0x000A0A70u, 0x000A0000u | P2_ACTIVE_H },
    /* 18-20. VA 0x00EA5574 / 0x00EA5584 / 0x00EA5588: Table L idx=23/24 RdLines */
    { CPAPP_TABLE_L_I23_RD_OFF,  0x05710571u, (P2_RDLINES << 16) | P2_RDLINES },
    { CPAPP_TABLE_L_I24_RD0_OFF, 0x05710000u, (P2_RDLINES << 16) },
    { CPAPP_TABLE_L_I24_RD1_OFF, 0x00080571u, 0x00080000u | P2_RDLINES },
    /* 21-24. VA 0x00D15DD4/DDC & 0x00D1698C/994: ScTable s0/s1 Stage-1 V_st & V_init_ph */
    { CPAPP_SC_0880_S0_784_OFF,  0x11891189u, 0x11890000u | P2_V_ST },
    { CPAPP_SC_0880_S0_78C_OFF,  0x00001521u, P2_V_PH },
    { CPAPP_SC_0880_S1_784_OFF,  0x11891189u, 0x11890000u | P2_V_ST },
    { CPAPP_SC_0880_S1_78C_OFF,  0x00001521u, P2_V_PH },
#endif
#if PROBE_SQUASH
    /* Full-sensor SyncRC Stage-1 Rect1 bypass: VA 0x004B63D8 -> b.n 0x004B63E8; nop */
    { CPAPP_HOOK_SYNCRC_FULLSENSOR_OFF, CPAPP_HOOK_SYNCRC_FULLSENSOR_ORIG, CPAPP_HOOK_SYNCRC_FULLSENSOR_NEW },
#endif
#if PROBE_P2C_FULL
    /* Full-Stage-1 SyncRC Stage-2 Rect2 bypass: VA 0x004B6398 -> lsls r0,r0,#29; nop (4336x2438 -> 3840x2160) */
    { CPAPP_SYNC_RC_RECT2_FULL_BYPASS_SITE_OFF, CPAPP_SYNC_RC_RECT2_FULL_BYPASS_ORIG, CPAPP_SYNC_RC_RECT2_FULL_BYPASS_NEW },
    /* Sync LDC vertical mesh 2672 -> 3168 (y0: 248 -> 0) inside cpapp_ldc_init_sync_cfg (0x004E7A70) */
    { CPAPP_LDC_SYNC_Y0_LOAD_SITE_OFF, CPAPP_LDC_SYNC_Y0_LOAD_ORIG, CPAPP_LDC_SYNC_Y0_LOAD_NEW },
    { CPAPP_LDC_SYNC_H_LOAD_SITE_OFF,  CPAPP_LDC_SYNC_H_LOAD_ORIG,  CPAPP_LDC_SYNC_H_LOAD_NEW_3168 },
#endif
#if PROBE_REG19_VAL != 0
    /* Reg 0x0019 override: RegMatrix col=11 row 10 + Table L idx=23/24 u16[2] */
    { CPAPP_REGMAT_C11_R10_OFF,  0x42424745u, (((uint32_t)PROBE_REG19_VAL) << 24) | 0x00424745u },
    { CPAPP_TABLE_L_I23_R19_OFF, 0x0042000Au, (((uint32_t)PROBE_REG19_VAL) << 16) | 0x0000000Au },
    { CPAPP_TABLE_L_I24_R19_OFF, 0x000C0042u, 0x000C0000u | (uint32_t)PROBE_REG19_VAL },
#endif
};

#define P2_NUM_PATCHES ((uint32_t)(sizeof(g_p2_patches) / sizeof(g_p2_patches[0])))

#if PROBE_MODE != 0
/* Class 1 (134 u16 offsets, +DELTA_H) */
static const uint16_t g_sc_c1_offs[134] = {
    0x006u, 0x00Eu, 0x016u, 0x02Au, 0x032u, 0x03Au, 0x04Eu, 0x056u, 0x05Eu, 0x066u,
    0x06Eu, 0x076u, 0x08Au, 0x092u, 0x09Au, 0x0AEu, 0x0B6u, 0x0BEu, 0x0C6u, 0x0CEu,
    0x0D6u, 0x0DEu, 0x0E6u, 0x0EEu, 0x0FEu, 0x106u, 0x10Eu, 0x116u, 0x11Eu, 0x126u,
    0x12Eu, 0x136u, 0x13Eu, 0x14Au, 0x152u, 0x15Au, 0x162u, 0x16Au, 0x172u, 0x238u,
    0x2A0u, 0x300u, 0x30Cu, 0x31Cu, 0x32Eu, 0x384u, 0x394u, 0x39Cu, 0x3A0u, 0x3FCu,
    0x404u, 0x40Cu, 0x414u, 0x41Cu, 0x424u, 0x42Cu, 0x430u, 0x434u, 0x438u, 0x43Cu,
    0x440u, 0x448u, 0x44Cu, 0x450u, 0x48Eu, 0x4C0u, 0x4C8u, 0x4D0u, 0x4D8u, 0x4E0u,
    0x4E8u, 0x4F8u, 0x4FCu, 0x550u, 0x558u, 0x560u, 0x564u, 0x568u, 0x56Cu, 0x570u,
    0x582u, 0x6C8u, 0x6D0u, 0x6D8u, 0x6DCu, 0x6E0u, 0x6E4u, 0x70Au, 0x71Au, 0x724u,
    0x72Cu, 0x734u, 0x738u, 0x73Cu, 0x752u, 0x75Eu, 0x77Cu, 0x62Cu, 0x634u, 0x63Cu,
    0x644u, 0x64Cu, 0x650u, 0x658u, 0x660u, 0x668u, 0x9DCu, 0x9E4u, 0x9ECu, 0x9F4u,
    0x9FCu, 0xA00u, 0xA08u, 0xA10u, 0xA18u, 0xA7Cu, 0xA84u, 0xA8Cu, 0xA94u, 0xA9Cu,
    0xAA0u, 0xAA8u, 0xAB0u, 0xAB8u, 0xB1Cu, 0xB24u, 0xB2Cu, 0xB34u, 0xB3Cu, 0xB40u,
    0xB44u, 0xB48u, 0xB50u, 0xB58u,
};

/* Class 2 (15 u16 offsets, +DELTA_H / 2) */
static const uint16_t g_sc_c2_offs[15] = {
    0x49Cu, 0x4ACu, 0x4BCu, 0x698u, 0x6B4u, 0x6BCu, 0xA48u, 0xA64u,
    0xA6Cu, 0xAE8u, 0xB04u, 0xB0Cu, 0xB88u, 0xBA4u, 0xBACu,
};

/* Class 3 (2 u16 offsets, +DELTA_H / 4) */
static const uint16_t g_sc_c3_offs[2] = {
    0x590u, 0x594u,
};
#endif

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

#if PROBE_MODE != 0
static __attribute__((noinline)) void pcie_sc_add_list(uint64_t sc_va,
                                                       const uint16_t *offs,
                                                       uint32_t n,
                                                       uint32_t delta)
{
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t off = offs[i];
        uint64_t w_va = sc_va + (uint64_t)(off & ~3u);
        uint32_t shift = (off & 2u) * 8u;
        uint32_t w = mmio_r32(w_va);
        uint32_t val = ((w >> shift) + delta) & 0xFFFFu;
        w = (w & ~(0xFFFFu << shift)) | (val << shift);
        mmio_w32(w_va, w);
        dcache_clean_poc(w_va);
    }
}

static __attribute__((noinline)) void pcie_sc_readback_list(uint64_t sc_va,
                                                            const uint16_t *offs,
                                                            uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t off = offs[i];
        (void)mmio_r32(sc_va + (uint64_t)(off & ~3u));
    }
}
#endif

/*
 * Invoked by Mira loader_emmc.bin at 0xFE04F474 right before send_krne_to_cetus.
 * Maps ONLY Cetus cpapp-b.bin at 0x800108000 over Mira's active PCIe outbound
 * window, polls both read-only load sentinels, verifies ALL pre-image words
 * (including ScTable s0/s1 +0x004 sentinels when PROBE_MODE != 0) BEFORE
 * writing ANY word, applies all writes with per-word dc cvac + dsb sy +
 * per-word non-posted PCIe readback, and tail-calls MIRA_SEND_KRNE_VA(ctx).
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

            /* 2. Full pre-image verification across ALL target words & ScTable sentinels */
            uint32_t pre_ok = loaded;
            for (uint32_t i = 0; pre_ok && i < P2_NUM_PATCHES; i++) {
                if (mmio_r32(cp_va + g_p2_patches[i].off) != g_p2_patches[i].expect) {
                    pre_ok = 0u;
                }
            }
#if PROBE_MODE != 0
            uint64_t sc_s0 = cp_va + CPAPP_SC_0880_S0_OFF;
            uint64_t sc_s1 = cp_va + CPAPP_SC_0880_S1_OFF;
            if (pre_ok &&
                (mmio_r32(sc_s0 + 0x004u) != CPAPP_SC_0880_S0_004_EXPECT ||
                 mmio_r32(sc_s1 + 0x004u) != CPAPP_SC_0880_S1_004_EXPECT)) {
                pre_ok = 0u;
            }
#endif

            /* 3. Write all target words + per-word dc cvac + dsb sy + per-word PCIe readback */
            if (pre_ok) {
                for (uint32_t i = 0; i < P2_NUM_PATCHES; i++) {
                    uint64_t dst = cp_va + g_p2_patches[i].off;
                    mmio_w32(dst, g_p2_patches[i].repl);
                    dcache_clean_poc(dst);
                }
#if PROBE_MODE != 0
                pcie_sc_add_list(sc_s0, g_sc_c1_offs, 134u, P2_DELTA_H);
                pcie_sc_add_list(sc_s0, g_sc_c2_offs, 15u,  P2_DELTA_H / 2u);
                pcie_sc_add_list(sc_s0, g_sc_c3_offs, 2u,   P2_DELTA_H / 4u);
                pcie_sc_add_list(sc_s1, g_sc_c1_offs, 134u, P2_DELTA_H);
                pcie_sc_add_list(sc_s1, g_sc_c2_offs, 15u,  P2_DELTA_H / 2u);
                pcie_sc_add_list(sc_s1, g_sc_c3_offs, 2u,   P2_DELTA_H / 4u);
#endif
                __asm__ volatile("dsb sy" ::: "memory");
                for (uint32_t i = 0; i < P2_NUM_PATCHES; i++) {
                    (void)mmio_r32(cp_va + g_p2_patches[i].off);
                }
#if PROBE_MODE != 0
                pcie_sc_readback_list(sc_s0, g_sc_c1_offs, 134u);
                pcie_sc_readback_list(sc_s0, g_sc_c2_offs, 15u);
                pcie_sc_readback_list(sc_s0, g_sc_c3_offs, 2u);
                pcie_sc_readback_list(sc_s1, g_sc_c1_offs, 134u);
                pcie_sc_readback_list(sc_s1, g_sc_c2_offs, 15u);
                pcie_sc_readback_list(sc_s1, g_sc_c3_offs, 2u);
#endif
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
