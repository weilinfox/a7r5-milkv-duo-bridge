/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Route A Stage 1 / Stage 2 (MVP-1): Pure-RAM chainloader & Open Gate patcher
 * for Sony A7R V (CXD90057 Mira + CXD90058 Cetus, stock firmware 4.00).
 *
 * Runs from Mira eSRAM at 0xFE020000 after BootROM UART serial-boot injection.
 * Strictly read-only on all camera flash (ZERO writes to eMMC or OSPI-NOR) and
 * contains ZERO hardcoded Sony keys or firmware binaries:
 *   1. Leaves Cetus completely untouched on its native OSPI-NOR cold boot
 *      (ZERO CP_RESET pulse -> zero video-mode disruption, <1s fast boot).
 *   2. Initializes Arasan SDHCI eMMC0 (read-only), selects eMMC boot0, loads
 *      EXBL + encrypted boot0 (DGU + LdrBkup + loader_emmc.bin -> 0xFE040800),
 *      derives the boot0 AES-256-XTS key from mapped silicon BootROM, decrypts
 *      in-place via SPACC, and scrubs all temporary key material.
 *   3. Applies pre-image-checked RAM-only patches to loader_emmc.bin:
 *        - WBI2 -> cldboot (0xFE051304): forces COLD_BOOT without touching nflasha5
 *        - Pre-KRNE PCIe hook (0xFE04F474): when R5_OPENGATE_MVP1=1, patches
 *          cpapp-b.bin directly in Cetus DRAM (0x8_00108000) over Mira's active
 *          PCIe outbound window right before Mira sends "KRNE" to Cetus!
 *        - Pre-Kernel initrd hook (0xFE04EB00): when R5_OPENGATE_MVP1=1, patches
 *          av-cam.bin directly in Mira DRAM (0x401000000) and embeds our
 *          pure-RAM static AArch64 ELF patcher (og_patch) + setup_rootfs
 *          wrapper into initrd.img (0x408000000) right before dc cisw, so Linux
 *          bind-mounts RAM-patched /usr/lib/libmpr.so from /tmp_wbshd (tmpfs)
 *          before insmod_drv2 & bootin.elf start.
 *   4. Populates the exact Mira BootROM handoff mailbox (0xFE005000..0xFE005074),
 *      invalidates I-cache, and jumps to loader_emmc.bin (0xFE049000).
 */
#include "r5_payload.h"
#include "r5_fw400_abi.h"

#ifndef R5_CHAINLOAD_SKIP_WBI2
#define R5_CHAINLOAD_SKIP_WBI2      1
#endif

#ifndef R5_CHAINLOAD_UART_LOG
#define R5_CHAINLOAD_UART_LOG       0
#endif

#ifndef R5_CHAINLOAD_DUAL_CHIP
#define R5_CHAINLOAD_DUAL_CHIP      0
#endif

#ifndef R5_CHAINLOAD_CETUS_LOG
#define R5_CHAINLOAD_CETUS_LOG      R5_CHAINLOAD_DUAL_CHIP
#endif

#ifndef R5_CHAINLOAD_RESET_CETUS
#define R5_CHAINLOAD_RESET_CETUS    0
#endif

#ifndef R5_OPENGATE_MVP1
#define R5_OPENGATE_MVP1            0
#endif

#ifndef R5_OPENGATE_INITRD
#define R5_OPENGATE_INITRD          R5_OPENGATE_MVP1
#endif

static uint8_t g_sec_dma[512] R5_DMA_BUF;

static void fatal_halt(const char *msg, uint32_t code) __attribute__((noreturn));
static void fatal_halt(const char *msg, uint32_t code)
{
#if R5_CHAINLOAD_CETUS_LOG
    if (r5_cetus_is_ready()) {
        if (code != 0u) {
            r5_cetus_log_hex(msg, code);
        } else {
            r5_cetus_log(msg);
        }
    }
#else
    (void)msg;
    (void)code;
#endif
    /* Blink `code` times (1..9) + 900 ms pause so stage is readable from LED */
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

static void log_msg(const char *msg)
{
#if R5_CHAINLOAD_CETUS_LOG
    if (r5_cetus_is_ready()) {
        r5_cetus_log(msg);
    }
#else
    (void)msg;
#endif
}

static void log_hex(const char *msg, uint32_t val)
{
#if R5_CHAINLOAD_CETUS_LOG
    if (r5_cetus_is_ready()) {
        r5_cetus_log_hex(msg, val);
    }
#else
    (void)msg;
    (void)val;
#endif
}

static void derive_boot0_key(uint8_t key[64])
{
    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t idx = mmio_r32(R5_BOOTROM_BOOT0_IDX + (uint64_t)i * 4u) & 0x3FFu;
        key[i] = mmio_r8(R5_BOOTROM_SCRAMBLE + idx);
    }
}

static void copy_u32_words(uint32_t *dst, const uint32_t *src, uint32_t n_words)
{
    for (uint32_t i = 0; i < n_words; i++) {
        dst[i] = src[i];
    }
}

static inline void dcache_clean_pou(uint64_t va)
{
    __asm__ volatile("dc cvau, %0" :: "r"(va) : "memory");
}

#if R5_OPENGATE_MVP1
static inline void dcache_clean_poc(uint64_t va)
{
    __asm__ volatile("dc cvac, %0" :: "r"(va) : "memory");
}
#endif

static uint32_t encode_bl(uint64_t from_va, uint64_t to_va)
{
    int64_t diff = (int64_t)to_va - (int64_t)from_va;
    return 0x94000000u | (((uint32_t)(diff >> 2)) & 0x03FFFFFFu);
}

#if R5_OPENGATE_MVP1
struct cpapp_word_patch {
    uint32_t off;
    uint32_t expect;
    uint32_t repl;
};

/*
 * Verified ILCE-7RM5 4.00 cpapp-b.bin native 1:1 Open Gate Thumb-2 cave
 * (placed in verified zero-padded executable .text at VA 0x00BEF168, file off
 * 0x00AE7168, 252 bytes = 63 u32 words, 3736 zero bytes available):
 *   Uses 100% stock native Movie drive_modes (0x08C0/0x0880/0x0820 for 4K,
 *   0x02C0/0x0280 for 8K) — zero 0x5020/0xA130 Still/LV drive_mode hacks.
 *   Open Gate active condition: (mov_size == 1) || (mov_size == 3 && yuvbit == 0)
 *   where yuvbit (SET_MOVIE_FORMAT r6[18] -> @0x0157AA6C) is 0=10-bit
 *   (XAVC HS 8K, XAVC HS 4K 4:2:0/4:2:2, XAVC S 4K 4:2:2, XAVC S-I 4K) and
 *   1=8-bit (XAVC S 4K 4:2:0 8-bit -> stock 3840x2160 16:9).
 *   Movie-mode gate uses Sony's native [ParamSet + 0x1c] == 0 predicate
 *   (0 = Movie, 1/2 = Still) and [ParamSet + 0x7c] = mov_size.
 *   1. cave_smf (VA 0x0033D55E): updates RAM main_table (0x01915B30):
 *        - 8K (mov_size=1):                      6144x4096 (exact 3:2, 256px aligned)
 *        - 4K 10-bit (mov_size=3, yuvbit==0):    3072x2048 (exact 3:2, 256px aligned)
 *        - 4K 8-bit  (mov_size=3, yuvbit!=0):    restores stock 3840x2160
 *   2. cave_wf_chk (VA 0x004B53E2): WF::CheckAspectValid gated on
 *      [ParamSet_vd + 0x1c]==0 && is_og -> r0 = 2 (matches cave_idt [fp,#0x458]=2
 *      so all 9 WF readout/LiveView/REC callers pass instead of logging
 *      "WF: No Read. cause:aspect not valid").
 *   3. cave_rc2 (VA 0x004B605A): SyncRCCalc #2a gated on [sl,#0x1c]==0 && is_og -> r3 = 2 (3:2).
 *   4. cave_rc2b (VA 0x004B60E6): SyncRCCalc #2b gated on [sl,#0x1c]==0 && is_og -> r0 = 2 (3:2).
 *   5. cave_idt (VA 0x004A1B3E): ImageParam_Sync aspect getter gated on
 *      [r8,#0x1c]==0 && is_og -> r0 = 2 (3:2) -> [fp,#0x458] -> feeds WF, IDT/AF
 *      (640x428), AND SyncYCOut::SetPinConfig ([r4,#0x50]=2 -> Pin.aspect=1 ->
 *      VDF::set_vph_aspect_info=2 -> full-screen 3:2 LCD 640x480 & EVF 640x428).
 */
static const uint32_t g_cpapp_cave[63] = {
    0x0034F8C8u, 0x3C30F645u, 0x1C91F2C0u, 0x29017A31u,
    0xF641D10Cu, 0xF2410200u, 0xF8AC0300u, 0xF8AC2060u,
    0xF8AC3062u, 0xF8AC2068u, 0xE014306Au, 0xD1122903u,
    0xB9237CB3u, 0x4200F640u, 0x0300F640u, 0xF640E003u,
    0xF6407200u, 0xF8AC0370u, 0xF8AC2080u, 0xF8AC3082u,
    0xF8AC2088u, 0xF74E308Au, 0xF50099D0u, 0xF8D063D8u,
    0x69D90744u, 0x6FD9B959u, 0xD0072901u, 0xD1062903u,
    0x216CF64Au, 0x1157F2C0u, 0xB9016809u, 0xF4C62002u,
    0xF8DAB0FEu, 0xF8DA3084u, 0xB961101Cu, 0x107CF8DAu,
    0xD0072901u, 0xD1062903u, 0x216CF64Au, 0x1157F2C0u,
    0xB9016809u, 0xF4C62302u, 0xF8DAB726u, 0xF8DA0084u,
    0xB961101Cu, 0x107CF8DAu, 0xD0072901u, 0xD1062903u,
    0x216CF64Au, 0x1157F2C0u, 0xB9016809u, 0xF4C62002u,
    0xF8D8B758u, 0xF8D80084u, 0xB961101Cu, 0x107CF8D8u,
    0xD0072901u, 0xD1062903u, 0x216CF64Au, 0x1157F2C0u,
    0xB9016809u, 0xF4B22002u, 0xBF00B470u,
};

static const struct cpapp_word_patch g_cpapp_mvp1[10] = {
    /* 1. SET_MOVIE_FORMAT (VA 0x0033D55E) -> cave_smf (0x00BEF168) */
    { 0x23555Cu, 0xF8C82005u, 0xF0B12005u },
    { 0x235560u, 0x68F00034u, 0x68F09E03u },
    /* 2. WF::CheckAspectValid (VA 0x004B53E2) -> cave_wf_chk (0x00BEF1C2) */
    { 0x3AD3E0u, 0xF8D068C8u, 0xF33968C8u },
    { 0x3AD3E4u, 0x42900744u, 0x4290B6EEu },
    /* 3. SyncRCCalc #2a (VA 0x004B605A) -> cave_rc2 (0x00BEF1EA) */
    { 0x3AE058u, 0xF8DA5594u, 0xF3395594u },
    { 0x3AE05Cu, 0xF2C03084u, 0xF2C0B0C6u },
    /* 4. SyncRCCalc #2b (VA 0x004B60E6) -> cave_rc2b (0x00BEF212) */
    { 0x3AE0E4u, 0xF8DA8114u, 0xF3398114u },
    { 0x3AE0E8u, 0x28040084u, 0x2804B094u },
    /* 5. IDT/VDF aspect (VA 0x004A1B3E) -> cave_idt (0x00BEF23A) */
    { 0x399B3Cu, 0xF8D81627u, 0xF34D1627u },
    { 0x399B40u, 0x21010084u, 0x2101B37Cu },
};

/*
 * Invoked by Mira loader_emmc.bin at 0xFE04F474 right before send_krne_to_cetus.
 * Cetus is natively booted from OSPI-NOR (ZERO CP_RESET) and waiting for "KRNE"
 * after loading cpapp-b.bin into Cetus DRAM 0x00108000..0x011D4C20.
 * Maps Cetus DRAM over Mira's active PCIe outbound window, waits for Ld Config
 * MEM:2 completion, strictly verifies all 63 cave zero words & 10 hook pre-image
 * words, applies patches, issues dsb sy, and hands off to send_krne_to_cetus
 * (which wakes Cetus to run dc isw and jump into patched cpapp-b.bin).
 */
static void r5_mira_pre_krne_hook(void *ctx)
{
    /*
     * Wait 400 ms so Cetus Ld Config MEM:2 (~200 ms OSPI load) has completed
     * and Cetus is parked cleanly at Wait for KERNEL even across warm DDR.
     */
    ((r5_mira_udelay_fn)(uintptr_t)MIRA_UDELAY_VA)(400000ull);

    uint64_t outbound_base = *(volatile uint64_t *)((uintptr_t)ctx + 0xF8u);

    /* Ensure PCIe link is in L0 (LTSSM == 0x11) before touching iATU */
    uint32_t link_ok = 0u;
    for (uint32_t i = 0; i < 500000u; i++) {
        if (((r5_mira_pcie_ltssm_fn)(uintptr_t)MIRA_PCIE_LTSSM_VA)() == 0x11u) {
            link_ok = 1u;
            break;
        }
    }

    if (link_ok) {
        static const uint64_t cands[2] = { 0x800108000ull, 0x000108000ull };
        for (uint32_t c = 0; c < 2u; c++) {
            uint64_t pci_addr = outbound_base + cands[c];
            if (((r5_mira_pcie_map_outbound_fn)(uintptr_t)MIRA_PCIE_MAP_OUTBOUND_VA)(
                    pci_addr, 0x01100000ull) != 0) {
                continue;
            }
            uint64_t cp_va = ((r5_mira_pcie_xlat_addr_fn)(uintptr_t)MIRA_PCIE_XLAT_ADDR_VA)(pci_addr);

            /* Wait for Cetus Ld Config MEM:2 to finish writing past CP_CAVE_OFF */
            uint32_t loaded = 0u;
            uint32_t tries = (c == 0u) ? 500000u : 50000u;
            for (uint32_t i = 0; i < tries; i++) {
                if (mmio_r32(cp_va + 0x9EFA44u) == 0xF44FE003u &&
                    mmio_r32(cp_va + 0x9EFA4Cu) == 0xF6656102u &&
                    mmio_r32(cp_va + CP_CAVE_PRE_OFF) == CP_CAVE_PRE_MAGIC) {
                    loaded = 1u;
                    break;
                }
            }
            if (!loaded) {
                continue;
            }

            uint32_t n = (uint32_t)(sizeof(g_cpapp_mvp1) / sizeof(g_cpapp_mvp1[0]));
            uint32_t n_cave = (uint32_t)(sizeof(g_cpapp_cave) / sizeof(g_cpapp_cave[0]));
            uint32_t all_match = 1u;
            for (uint32_t i = 0; i < n_cave; i++) {
                if (mmio_r32(cp_va + CP_CAVE_OFF + i * 4u) != 0u) {
                    all_match = 0u;
                    break;
                }
            }
            for (uint32_t i = 0; all_match && i < n; i++) {
                if (mmio_r32(cp_va + g_cpapp_mvp1[i].off) != g_cpapp_mvp1[i].expect) {
                    all_match = 0u;
                    break;
                }
            }
            if (all_match) {
                for (uint32_t i = 0; i < n_cave; i++) {
                    uint64_t dst = cp_va + CP_CAVE_OFF + i * 4u;
                    mmio_w32(dst, g_cpapp_cave[i]);
                    dcache_clean_poc(dst);
                }
                for (uint32_t i = 0; i < n; i++) {
                    uint64_t dst = cp_va + g_cpapp_mvp1[i].off;
                    mmio_w32(dst, g_cpapp_mvp1[i].repl);
                    dcache_clean_poc(dst);
                }
                __asm__ volatile("dsb sy" ::: "memory");
                (void)mmio_r32(cp_va + g_cpapp_mvp1[n - 1u].off);
                break;
            }
        }
    }

    ((r5_mira_send_krne_fn)(uintptr_t)MIRA_SEND_KRNE_VA)(ctx);
}

/*
 * Compact CreateCh table indices (es_idx = cc_idx for HEVC; cc_idx - 2 for AVC;
 * 116 total slots = 75 normal Movie + 41 S&Q 4K 10-bit):
 *   - 30 XAVC HS 4K 10-bit normal (15 4:2:0 + 15 4:2:2, vc0=0) -> 3072x2048
 *   - 30 XAVC HS 4K 10-bit S&Q    (15 4:2:0 + 15 4:2:2, vc0=1088->1024) -> 3072x2048
 *   -  8 XAVC HS 8K 4:2:0 10-bit  (200M/400M, vc0=2176->2048) -> 6144x4096
 *   - 21 XAVC S 4K 4:2:2 10-bit AVC normal (vc0=0, 8-bit untouched) -> 3072x2048
 *   - 27 XAVC S-I 4K normal (16) + XAVC S/S-I 4K 4:2:2 10-bit S&Q (6+5)
 *        (all dual-core AVC, vc0=1072->1024) -> 3072x2048
 */
static const uint16_t g_avcam_hevc4k_idx[30] = {
    401u, 404u, 405u, 406u, 407u, 408u, 427u, 428u, 431u, 433u,
    443u, 444u, 477u, 478u, 479u, 480u, 481u, 510u, 511u, 512u,
    519u, 520u, 521u, 537u, 554u, 555u, 562u, 563u, 572u, 573u,
};

static const uint16_t g_avcam_hevc4k_sq_idx[30] = {
    411u, 412u, 413u, 422u, 423u, 424u, 429u, 430u, 435u, 436u,
    450u, 451u, 475u, 476u, 482u, 483u, 484u, 513u, 514u, 515u,
    538u, 539u, 540u, 549u, 560u, 561u, 570u, 571u, 576u, 577u,
};

static const uint16_t g_avcam_hevc8k_idx[8] = {
    440u, 441u, 442u, 449u, 500u, 501u, 502u, 503u,
};

static const uint16_t g_avcam_avc4k_idx[21] = {
    24u, 26u, 37u, 38u, 39u, 40u, 41u, 42u, 43u, 44u,
    70u, 71u, 72u, 73u, 74u, 75u, 76u, 77u, 78u, 79u, 141u,
};

static const uint16_t g_avcam_avcsi_idx[27] = {
    108u, 109u, 112u, 113u, 114u, 115u, 116u, 117u,
    121u, 122u, 123u, 124u, 125u, 130u, 131u, 134u,
    135u, 136u, 140u, 160u, 161u, 164u, 165u, 166u,
    167u, 168u, 169u,
};

static const struct cpapp_word_patch g_avcam_u32[70] = {
    /* convert_ext_isp_clip_size (0x38ADD8): [1] 8K -> 6144x4096, [6] 4K -> 3072x2048 */
    { 0x38ADECu, 8192u, 6144u }, { 0x38ADF0u, 4320u, 4096u }, { 0x38ADF4u, 0x03u, 0x04u },
    { 0x38AE3Cu, 2048u, 3072u }, { 0x38AE40u, 1080u, 2048u }, { 0x38AE44u, 0x19u, 0x17u },
    /* AVC size table 0x353F50[0] (unused DCI 4K -> 3072x2048; [1] 3840x2160 untouched) */
    { 0x353F74u, 0x00050000u, 0x00020000u },
    { 0x353F80u, 0x10000000u, 0x0C000000u },
    { 0x353F84u, 0x10000870u, 0x0C000800u },
    { 0x353F88u, 0x00000870u, 0x00000800u },
    { 0x353F8Cu, 0x10000000u, 0x0C000000u },
    { 0x353F90u, 0x00000870u, 0x00000800u },
    { 0x353F94u, 0x10000000u, 0x0C000000u },
    { 0x353F98u, 0x00000870u, 0x00000800u },
    /* DFS clock tiers #1 (0x16A4B0) & #2 (0x178FE0): 8K>=6144x4096, 4K>=3072x2048 */
    { 0x16A4B4u, 0x71003D5Fu, 0x7100315Fu }, { 0x16A4C8u, 0x71021D3Fu, 0x7102013Fu },
    { 0x16A4F4u, 0x713C013Fu, 0x7130013Fu }, { 0x16A500u, 0x7121C13Fu, 0x7120013Fu },
    { 0x178FE0u, 0x71003D5Fu, 0x7100315Fu }, { 0x178FF4u, 0x71021D3Fu, 0x7102013Fu },
    { 0x179020u, 0x713C013Fu, 0x7130013Fu }, { 0x17902Cu, 0x7121C13Fu, 0x7120013Fu },
    /* 4K IMOLA queue doubling (0x1A2D5C): accept 3072<=W<=3840 && 2048<=H<=2160 */
    { 0x1A2D60u, 0x7121C11Fu, 0x7940D009u }, { 0x1A2D64u, 0x540000C1u, 0x2A1F03E0u },
    { 0x1A2D68u, 0x7940D008u, 0x51200108u }, { 0x1A2D6Cu, 0x713C011Fu, 0x7101C11Fu },
    { 0x1A2D70u, 0x54000061u, 0x54000088u }, { 0x1A2D74u, 0x320003E0u, 0x51300129u },
    { 0x1A2D78u, 0xD65F03C0u, 0x710C013Fu }, { 0x1A2D7Cu, 0x2A1F03E0u, 0x1A9F87E0u },
    /* SEI stuffing size (0x279A20): keep 9216 (0x2400) instead of zeroing on non-16:9 */
    { 0x279A20u, 0x2A1F03E0u, 0xD503201Fu },
    /* dec/sfmc_dec_timing_ext_isp.cpp (0x1178BC): 6144x4096->4 & 3072x2048->0x17 (keeps stock 7680/3840) */
    { 0x1178BCu, 0x71400B7Fu, 0x51400769u }, /* sub w9, w27, #0x1000 */
    { 0x1178C0u, 0x540000E1u, 0x7120013Fu }, /* cmp w9, #0x800 (W==6144) */
    { 0x1178C4u, 0x12003F08u, 0x540000C1u }, /* b.ne 0x1178dc */
    { 0x1178C8u, 0x52821C09u, 0x12003F08u }, /* and w8, w24, #0xffff */
    { 0x1178CCu, 0x6B09011Fu, 0x7140051Fu }, /* cmp w8, #0x1000 (H==4096) */
    { 0x1178D4u, 0x320007E8u, 0x321E03E8u }, /* orr w8, wzr, #4 */
    { 0x117904u, 0x7140051Fu, 0x7130011Fu }, /* cmp w8, #0xc00 (W==3072) */
    { 0x117910u, 0x7121C13Fu, 0x7120013Fu }, /* cmp w9, #0x800 (H==2048) */
    { 0x117918u, 0x528002A8u, 0x528002E8u }, /* mov w8, #0x17 */
    /* ImolaDecStart (0x2175D0): W >= 6144 && H >= 4096 -> dual-core 8K decode (0xd) */
    { 0x2175D0u, 0x32170FEAu, 0x5283000Au }, /* mov w10, #0x1800 */
    { 0x2175D8u, 0x54000060u, 0x54000062u }, /* b.hs 0x2175e4 */
    { 0x2175DCu, 0x7140093Fu, 0x14000018u }, /* b 0x21763c */
    { 0x2175E8u, 0x52821C09u, 0x52820009u }, /* mov w9, #0x1000 */
    { 0x2175F0u, 0x54000261u, 0x54000263u }, /* b.lo 0x21763c */
    /* sfmc_dec_output_video (0x0FD79C) & imola_dec_state (0x23AA48): W >= 6144 && H >= 4096 -> 8K */
    { 0x0FD79Cu, 0x32170FE9u, 0x52830009u }, /* mov w9, #0x1800 */
    { 0x0FD7A4u, 0x54000140u, 0x54000142u }, /* b.hs 0xfd7cc */
    { 0x0FD7D4u, 0x52821C09u, 0x52820009u }, /* mov w9, #0x1000 */
    { 0x0FD7E0u, 0x54000121u, 0x54000123u }, /* b.lo 0xfd804 */
    { 0x23AA48u, 0x32170FE9u, 0x52830009u }, /* mov w9, #0x1800 */
    { 0x23AA50u, 0x54000121u, 0x54000123u }, /* b.lo 0x23aa74 */
    { 0x23AA60u, 0x52821C09u, 0x52820009u }, /* mov w9, #0x1000 */
    { 0x23AA68u, 0x54000061u, 0x54000063u }, /* b.lo 0x23aa74 */
    /* imola_dec_state::get_aspect_ratio (0x23CD90): 3072x2048 & 6144x4096 -> 1 (3:2); keep 3840/7680 -> 2 */
    { 0x23CD90u, 0x52821C08u, 0x12003E68u }, /* and w8, w19, #0xffff */
    { 0x23CD94u, 0x6B0802BFu, 0x712002BFu }, /* cmp w21, #0x800 */
    { 0x23CD98u, 0x54000601u, 0x52818009u }, /* mov w9, #0xc00 */
    { 0x23CD9Cu, 0x12003E68u, 0x7A490100u }, /* ccmp w8, w9, #0x0, eq */
    { 0x23CDA0u, 0x32170FE9u, 0x540000C0u }, /* b.eq 0x23cdb8 */
    { 0x23CDA4u, 0x321F07EAu, 0x714006BFu }, /* cmp w21, #0x1000 */
    { 0x23CDA8u, 0x6B09011Fu, 0x52830009u }, /* mov w9, #0x1800 */
    { 0x23CDACu, 0x321F03E9u, 0x7A490100u }, /* ccmp w8, w9, #0x0, eq */
    { 0x23CDB0u, 0x1A8A0120u, 0x54000040u }, /* b.eq 0x23cdb8 */
    { 0x23CDB4u, 0x7140091Fu, 0x14000018u }, /* b 0x23ce14 */
    { 0x23CDB8u, 0x54000240u, 0x320003E0u }, /* orr w0, wzr, #1 (3:2) */
    { 0x23CDBCu, 0x14000024u, 0x14000039u }, /* b 0x23cea0 */
    { 0x23CE0Cu, 0x7140051Fu, 0x713C011Fu }, /* cmp w8, #0xf00 (3840) */
    { 0x23CE10u, 0x528000A9u, 0x54000080u }, /* b.eq 0x23ce20 */
    { 0x23CE14u, 0x1A890520u, 0x52821C09u }, /* mov w9, #0x10e0 (4320) */
    { 0x23CE18u, 0x713C011Fu, 0x6B0902BFu }, /* cmp w21, w9 */
    { 0x23CE1Cu, 0x54000181u, 0x540001E1u }, /* b.ne 0x23ce58 */
};

static uint32_t avcam_read_n(uint32_t off, uint32_t n)
{
    uint64_t va = AVCAM_DRAM_BASE + (uint64_t)off;
    if (n == 1u) {
        return mmio_r8(va);
    }
    if (n == 2u) {
        return mmio_r16(va);
    }
    return mmio_r32(va);
}

static void avcam_write_n(uint32_t off, uint32_t val, uint32_t n)
{
    uint64_t va = AVCAM_DRAM_BASE + (uint64_t)off;
    if (n == 1u) {
        mmio_w8(va, (uint8_t)val);
    } else if (n == 2u) {
        mmio_w16(va, (uint16_t)val);
    } else {
        mmio_w32(va, val);
    }
}

static int avcam_check_or_write(uint32_t off, uint32_t expect, uint32_t repl,
                                uint32_t n, uint32_t pass)
{
    if (pass == 0u) {
        return (avcam_read_n(off, n) == expect) ? 0 : -1;
    }
    avcam_write_n(off, repl, n);
    return 0;
}

static int apply_avcam_idx_group(const uint16_t *idxs, uint32_t n_slots,
                                 uint32_t es_delta, uint16_t exp_w, uint16_t exp_h,
                                 uint16_t new_w, uint16_t new_h, uint32_t sps_off,
                                 uint16_t exp_vc0, uint16_t new_vc0, uint32_t pass)
{
    uint32_t exp_bw = (uint32_t)exp_w + ((uint32_t)exp_w >> 1);
    uint32_t new_bw = (uint32_t)new_w + ((uint32_t)new_w >> 1);
    for (uint32_t i = 0u; i < n_slots; i++) {
        uint32_t ci = idxs[i];
        uint32_t cc = AVCAM_CC_BASE + ci * AVCAM_CC_STRIDE;
        uint32_t es = AVCAM_ES_BASE + (ci - es_delta) * AVCAM_ES_STRIDE;
        if (avcam_check_or_write(cc + 0x7Eu, exp_w, new_w, 2u, pass) != 0 ||
            avcam_check_or_write(cc + 0x80u, exp_h, new_h, 2u, pass) != 0 ||
            avcam_check_or_write(es + 0x04u, exp_w, new_w, 2u, pass) != 0 ||
            avcam_check_or_write(es + 0x06u, exp_h, new_h, 2u, pass) != 0 ||
            avcam_check_or_write(es + 0x34u, exp_w, new_w, 4u, pass) != 0 ||
            avcam_check_or_write(es + 0x38u, exp_h, new_h, 4u, pass) != 0 ||
            avcam_check_or_write(es + 0x4Cu, exp_bw, new_bw, 4u, pass) != 0 ||
            avcam_check_or_write(es + sps_off, exp_w, new_w, 2u, pass) != 0 ||
            avcam_check_or_write(es + sps_off + 2u, exp_h, new_h, 2u, pass) != 0) {
            return -1;
        }
        if (exp_vc0 != 0u &&
            avcam_check_or_write(es + 0x56u, exp_vc0, new_vc0, 2u, pass) != 0) {
            return -1;
        }
    }
    return 0;
}

/*
 * Patch av-cam.bin directly in Mira DRAM (0x401000000) where loader_emmc.bin
 * loaded it during Ld Config MEM. Strictly verifies all pre-images before
 * modifying any byte; flushed to DRAM by the following dc cisw (0xFE04A2D0).
 */
static int patch_avcam_in_dram(void)
{
    uint32_t n_u32 = (uint32_t)(sizeof(g_avcam_u32) / sizeof(g_avcam_u32[0]));
    for (uint32_t pass = 0u; pass < 2u; pass++) {
        for (uint32_t i = 0u; i < n_u32; i++) {
            if (pass == 0u) {
                if (mmio_r32(AVCAM_DRAM_BASE + g_avcam_u32[i].off) != g_avcam_u32[i].expect) {
                    return -1;
                }
            } else {
                mmio_w32(AVCAM_DRAM_BASE + g_avcam_u32[i].off, g_avcam_u32[i].repl);
            }
        }
        if (apply_avcam_idx_group(g_avcam_hevc4k_idx, 30u, 0u, 3840u, 2160u,
                                  3072u, 2048u, 0x8Au, 0u, 0u, pass) != 0 ||
            apply_avcam_idx_group(g_avcam_hevc4k_sq_idx, 30u, 0u, 3840u, 2160u,
                                  3072u, 2048u, 0x8Au, 1088u, 1024u, pass) != 0 ||
            apply_avcam_idx_group(g_avcam_hevc8k_idx, 8u, 0u, 7680u, 4320u,
                                  6144u, 4096u, 0x8Au, 2176u, 2048u, pass) != 0 ||
            apply_avcam_idx_group(g_avcam_avc4k_idx, 21u, 2u, 3840u, 2160u,
                                  3072u, 2048u, 0x8Eu, 0u, 0u, pass) != 0 ||
            apply_avcam_idx_group(g_avcam_avcsi_idx, 27u, 2u, 3840u, 2160u,
                                  3072u, 2048u, 0x8Eu, 1072u, 1024u, pass) != 0) {
            return -2;
        }
    }
    r5_dsb();
    return 0;
}

#if R5_OPENGATE_INITRD
/* Tail replacing "\texec busybox chroot ..." starting at byte 358 of setup_rootfs */
static const char g_setup_rootfs_tail[] =
    "\texec busybox chroot . /bin/ash -c \""
    "busybox mount -t tmpfs none /tmp_wbshd;"
    "busybox cp $ROOTFS_OLDTGT/sbin/initrc/setup_console /tmp_wbshd/og;"
    "busybox chmod 755 /tmp_wbshd/og;"
    "busybox sed 's#mount -t tmpfs none /tmp_wbshd#/tmp_wbshd/og#' /sbin/init2>/tmp_wbshd/i2;"
    "busybox chmod 755 /tmp_wbshd/i2;"
    "busybox umount $ROOTFS_OLDTGT;freeramdisk /dev/ram0;"
    "[ -x /tmp_wbshd/i2 ]&&exec /tmp_wbshd/i2||exec /sbin/init2"
    "\" < dev/console > dev/console 2>&1\n"
    "}\n"
    "busybox mount|grep nfs>/dev/null||do_pivot_root\n";

static void patch_initrd_in_dram(void)
{
    uint32_t og_len = (uint32_t)(r5_og_patch_end - r5_og_patch_start);
    uint32_t tail_len = (uint32_t)(sizeof(g_setup_rootfs_tail) - 1u);
    uint32_t sr_len = INITRD_SR_EXEC_OFF + tail_len;

    if (og_len == 0u || og_len > 2048u || sr_len > 1024u) {
        return;
    }

    /* Strict pre-image verification of ext2 superblock + inodes 126/128 */
    if (mmio_r16(INITRD_DRAM_BASE + INITRD_SB_MAGIC_OFF) != 0xEF53u) {
        return;
    }
    if (mmio_r32(INITRD_DRAM_BASE + INITRD_INO126_OFF + 0x04u) != 1205u ||
        mmio_r32(INITRD_DRAM_BASE + INITRD_INO126_OFF + 0x28u) != INITRD_INO126_BLK0_IDX ||
        mmio_r32(INITRD_DRAM_BASE + INITRD_INO126_OFF + 0x2Cu) != INITRD_INO126_BLK1_IDX ||
        mmio_r32(INITRD_DRAM_BASE + INITRD_INO128_OFF + 0x04u) != 593u ||
        mmio_r32(INITRD_DRAM_BASE + INITRD_INO128_OFF + 0x28u) != INITRD_INO128_BLK0_IDX ||
        mmio_r8(INITRD_DRAM_BASE + INITRD_INO128_DATA_OFF + INITRD_SR_EXEC_OFF) != '\t' ||
        mmio_r8(INITRD_DRAM_BASE + INITRD_INO128_DATA_OFF + INITRD_SR_EXEC_OFF + 1u) != 'e') {
        return;
    }

    /* Place og_patch ELF into setup_console's original 2 KiB contiguous blocks */
    volatile uint8_t *og_dst = (volatile uint8_t *)(uintptr_t)(INITRD_DRAM_BASE + INITRD_INO126_DATA_OFF);
    for (uint32_t i = 0; i < og_len; i++) {
        og_dst[i] = r5_og_patch_start[i];
    }
    for (uint32_t i = og_len; i < 2048u; i++) {
        og_dst[i] = 0u;
    }
    mmio_w16(INITRD_DRAM_BASE + INITRD_INO126_OFF + 0x00u, 0x81EDu); /* 0100755 */
    mmio_w32(INITRD_DRAM_BASE + INITRD_INO126_OFF + 0x04u, og_len);

    /* Replace tail of /sbin/initrc/setup_rootfs inside its single 1024-byte block */
    volatile uint8_t *sr_dst = (volatile uint8_t *)(uintptr_t)(INITRD_DRAM_BASE + INITRD_INO128_DATA_OFF);
    for (uint32_t i = 0; i < tail_len; i++) {
        sr_dst[INITRD_SR_EXEC_OFF + i] = (uint8_t)g_setup_rootfs_tail[i];
    }
    for (uint32_t i = sr_len; i < 1024u; i++) {
        sr_dst[i] = 0u;
    }
    mmio_w32(INITRD_DRAM_BASE + INITRD_INO128_OFF + 0x04u, sr_len);
    r5_dsb();
}
#endif
#endif

/*
 * Invoked by Mira loader_emmc.bin right at Jmp2 Kernel (0xFE04EB00), after
 * Ld Config MEM has loaded vmlinux.bin + initrd.img (0x408000000) + DTB into
 * DRAM and immediately before loader_emmc.bin runs dc cisw (0xFE04A2D0).
 */
static void r5_mira_pre_kernel_hook(void)
{
#if R5_OPENGATE_MVP1
    if (patch_avcam_in_dram() == 0) {
#if R5_OPENGATE_INITRD
        patch_initrd_in_dram();
#endif
    }
#endif
    ((r5_mira_cache_clean_all_fn)(uintptr_t)MIRA_CACHE_CLEAN_ALL_VA)();
}

static int apply_u32_patch(uint64_t va, uint32_t expect, uint32_t replacement,
                           const char *ok_msg, const char *skip_msg)
{
    uint32_t cur = mmio_r32(va);
    if (cur != expect) {
        log_hex(skip_msg, cur);
        return -1;
    }
    mmio_w32(va, replacement);
    dcache_clean_pou(va);
    r5_dsb();
    log_msg(ok_msg);
    return 0;
}

static void jump_to_loader_emmc(uint32_t entry_addr) __attribute__((noreturn));
static void jump_to_loader_emmc(uint32_t entry_addr)
{
    /* Match Mira BootROM 0xFFFF67BC..0xFFFF67C8: barriers + ic iallu + blr x0 */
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
    uint32_t init_8f10 = mmio_r32(MIRA_SCU_BOOTPIN_STS);
    uint32_t init_cp_rst = mmio_r32(R5_SCU_CP_RESET);
    uint32_t init_cp_mode = mmio_r32(R5_SCU_CP_BOOTMODE);

    r5_timer_init();
    r5_led_init();
#if R5_CHAINLOAD_CETUS_LOG
    r5_led_pulse(40u);
    if (r5_cetus_bringup() == 0) {
        log_msg("chainload stage1 start");
        log_hex("init scu_8f10", init_8f10);
        log_hex("init cp_rst", init_cp_rst);
        log_hex("init cp_mode", init_cp_mode);
    }
#else
    (void)init_8f10;
    (void)init_cp_rst;
    (void)init_cp_mode;
#endif

    uint8_t boot0_key[64];
    uint8_t zero_key[64];

    /* Initialize eMMC0 and select boot0 hardware partition (read-only) */
    int rc = r5_mmc_init();
    if (rc != 0) {
        fatal_halt("emmc init failed", (uint32_t)(-rc));
    }
    rc = r5_mmc_select_part(1u);
    if (rc != 0) {
        fatal_halt("boot0 select failed", (uint32_t)(-rc));
    }

    /* Load plaintext 2 KiB EXBL header to 0xFE040000 (BootROM contract) */
    rc = r5_mmc_read_sectors(0u, (void *)(uintptr_t)EXBL_HDR_VA, EXBL_HDR_SECS);
    if (rc != 0) {
        fatal_halt("exbl read failed", (uint32_t)(-rc));
    }

    if (mmio_r8(EXBL_HDR_VA + 0u) != 'E' ||
        mmio_r8(EXBL_HDR_VA + 1u) != 'X' ||
        mmio_r8(EXBL_HDR_VA + 2u) != 'B' ||
        mmio_r8(EXBL_HDR_VA + 3u) != 'L') {
        fatal_halt("exbl bad magic", mmio_r32(EXBL_HDR_VA));
    }

    uint32_t start_sec  = mmio_r32(EXBL_HDR_VA + EXBL_OFF_START_SEC);
    uint32_t load_addr  = mmio_r32(EXBL_HDR_VA + EXBL_OFF_LOAD_ADDR);
    entry_addr          = mmio_r32(EXBL_HDR_VA + EXBL_OFF_ENTRY_ADDR);
    uint32_t total_size = mmio_r32(EXBL_HDR_VA + EXBL_OFF_TOTAL_SIZE);

    /* Strict bounds check so boot0 never overlaps 0xFE020000 or 0xFE100000 */
    if (start_sec < EXBL_HDR_SECS || start_sec > 1024u ||
        load_addr < 0xFE040800u || load_addr > 0xFE048000u ||
        total_size < 0x1000u || total_size > 0x00040000u ||
        (total_size & 0x1FFu) != 0u ||
        entry_addr < load_addr || entry_addr >= load_addr + total_size ||
        (entry_addr & 3u) != 0u) {
        fatal_halt("exbl invalid bounds", total_size);
    }

    uint32_t n_secs = total_size / 512u;
    rc = r5_mmc_read_sectors(start_sec, (void *)(uintptr_t)load_addr, n_secs);
    if (rc != 0) {
        fatal_halt("boot0 load failed", (uint32_t)(-rc));
    }
    log_hex("boot0 loaded", total_size);

    /* Decrypt DGU + LdrBkup + loader_emmc in-place via hardware SPACC */
    derive_boot0_key(boot0_key);
    r5_spacc_load_key(boot0_key);

    for (uint32_t s = 0; s < n_secs; s++) {
        uint32_t *sec_dst = (uint32_t *)(uintptr_t)(load_addr + s * 512u);
        copy_u32_words((uint32_t *)(void *)g_sec_dma, sec_dst, 128u);
        rc = r5_spacc_xts_sector(g_sec_dma, g_sec_dma, start_sec + s, 0);
        if (rc != 0) {
            r5_memzero_explicit(boot0_key, sizeof(boot0_key));
            r5_memzero_explicit(g_sec_dma, sizeof(g_sec_dma));
            fatal_halt("spacc decrypt failed", (uint32_t)(-rc));
        }
        copy_u32_words(sec_dst, (const uint32_t *)(const void *)g_sec_dma, 128u);
    }

    /* Scrub temporary key material and reset SPACC context key to zero */
    r5_memzero_explicit(boot0_key, sizeof(boot0_key));
    r5_memzero_explicit(zero_key, sizeof(zero_key));
    r5_spacc_load_key(zero_key);
    r5_memzero_explicit(g_sec_dma, sizeof(g_sec_dma));
    r5_dsb();

    /* Sanity-check decrypted LdrBkup ("BKSB") and AArch64 VBAR_EL1 init */
    uint32_t bksb = mmio_r32(LDRBKUP_VA);
    if (bksb != LDRBKUP_MAGIC_LE) {
        fatal_halt("ldrbkup bad magic", 6u);
    }
    uint32_t insn1 = mmio_r32((uint64_t)entry_addr + 4u);
    if (insn1 != 0xD518C001u) { /* msr vbar_el1, x1 */
        fatal_halt("loader bad prologue", 7u);
    }
    log_hex("boot0 decrypted entry", entry_addr);

#if R5_CHAINLOAD_SKIP_WBI2
    (void)apply_u32_patch(PATCH_WBI2_VA, PATCH_WBI2_ORIG, PATCH_WBI2_NEW,
                          "patch wbi2->cldboot ok", "patch wbi2 skip mismatch");
#endif

#if R5_CHAINLOAD_UART_LOG
    (void)apply_u32_patch(PATCH_DBGLV_VA, PATCH_DBGLV_ORIG, PATCH_DBGLV_NEW,
                          "patch uart dbglv=6 ok", "patch dbglv skip mismatch");
#endif

#if R5_OPENGATE_MVP1
    /* Install Mira Pre-KRNE PCIe cpapp-b.bin hook (0xFE04F474) */
    (void)apply_u32_patch(PATCH_PREKRNE_BL_VA, PATCH_PREKRNE_BL_ORIG,
                          encode_bl(PATCH_PREKRNE_BL_VA,
                                    (uint64_t)(uintptr_t)&r5_mira_pre_krne_hook),
                          "mira pre-krne hook ok", "mira pre-krne mismatch");
#endif

    /* Install Mira Jmp2 Kernel pre-cache-clean hook (0xFE04EB00) */
    (void)apply_u32_patch(PATCH_PREKERN_BL_VA, PATCH_PREKERN_BL_ORIG,
                          encode_bl(PATCH_PREKERN_BL_VA,
                                    (uint64_t)(uintptr_t)&r5_mira_pre_kernel_hook),
                          "mira pre-kernel hook ok", "mira hook mismatch");

#if R5_CHAINLOAD_DUAL_CHIP
    uint32_t cp_p1 = 0u, cp_p2 = 0u;
    int rc_cp = r5_cetus_chainload_prepare(&cp_p1, &cp_p2);
    if (rc_cp != 0) {
        log_hex("cetus prep err_stage", cp_p1);
        log_hex("cetus prep err_code", cp_p2);
        fatal_halt("cetus prep failed", (uint32_t)(-rc_cp));
    }
    log_hex("cetus loader_nor ready", cp_p1);
    log_msg("dual chainload go");
    r5_mdelay(8u);

    rc_cp = r5_cetus_chainload_go();
    if (rc_cp != 0) {
        fatal_halt("cetus go failed", (uint32_t)(-rc_cp));
    }
    r5_mdelay(80u);
#else
    log_msg("chainload handoff");
#if R5_CHAINLOAD_CETUS_LOG
    r5_mdelay(8u);
#endif
#if R5_CHAINLOAD_RESET_CETUS
    r5_cetus_release_nor_boot();
    r5_mdelay(350u);
#endif
#endif

    /*
     * Populate exact Mira BootROM handoff state (matches BootROM 0xFFFF3790,
     * 0xFFFF3580, 0xFFFF3C34..0xFFFF3C68, and 0xFFFF41F0..0xFFFF422C).
     * eMMC remains selected on boot0 (EXT_CSD[179]=1), matching BootROM exit.
     */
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
