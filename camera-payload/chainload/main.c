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
static uint32_t fnv_fold(uint32_t h, uint32_t w, uint32_t n)
{
    for (uint32_t b = 0u; b < n; b++) {
        h = (h ^ (w & 0xFFu)) * 0x01000193u;
        w >>= 8;
    }
    return h;
}

/* apply: 0 = verify FNV-1a, 1 = write, 2 = write + dcache_clean_poc */
static uint32_t run_patch_table(uint64_t base, const uint32_t *runs,
                                uint32_t expect_fnv, uint32_t apply)
{
    uint32_t h = 0x811C9DC5u;
    uint32_t off = 0u;
    const uint32_t *p = runs;
    while (*p != 0u) {
        uint32_t hdr = *p++;
        uint32_t cnt = hdr >> 24;
        off += (hdr & 0x00FFFFFFu) * 4u;
        for (uint32_t i = 0u; i < cnt; i++, off += 4u) {
            uint64_t va = base + off;
            if (apply == 0u) {
                h = fnv_fold(h, mmio_r32(va), 4u);
            } else {
                mmio_w32(va, p[i]);
                if (apply > 1u) {
                    dcache_clean_poc(va);
                }
            }
        }
        p += cnt;
    }
    return (apply != 0u) ? 0u : ((h == expect_fnv) ? 0u : 1u);
}

/*
 * Verified ILCE-7RM5 4.00 cpapp-b.bin native 1:1 Open Gate Thumb-2 cave
 * (placed in verified zero-padded executable .text at VA 0x00BEF168, file off
 * 0x00AE7168, 3,736 zero bytes available):
 *   Baseline MVP-1 caves (words 0..62, VA 0x00BEF168..0x00BEF264, 252 B):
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
 *
 *   Unified Plan A C01 caves (77 u32 words, VA 0x00BEF168..0x00BEF29C, 308 B):
 *   GetInfo stays 100% stock (0x08C0/0x0880/0x0820), preserving stock
 *   ImgModeDefaultParam = {1, 0, 3, 14} and num_engine = 3 (2-stripe Tanz).
 *   8-bit & 10-bit 4K Movie are unified (NO CPAPP_YUVBIT_VA split):
 *     - cave_2665dc (0x002665DC): descriptor lookup returns g_c01_desc_s0
 *       (0x00C23EB0) / g_c01_desc_s1 (0x00C24A68) for 0x0820/0x0880/0x08C0.
 *     - cave_266c20 (0x00266C20): returns zaf_c01 (0x00C25620) for 0x0820/0x0880/0x08C0.
 */
static const uint32_t g_cpapp_cave[77] = {
    /* Unified Plan A C01 Thumb-2 caves @ CP_CAVE_VA (0x00BEF168..0x00BEF29C, NO YUVBIT split) */
    0x0034F8C8u, 0x3C30F645u, 0x1C91F2C0u, 0x29017A31u, 0xF641D10Cu, 0xF2410200u,
    0xF8AC0300u, 0xF8AC2060u, 0xF8AC3062u, 0xF8AC2068u, 0xE00D306Au, 0xD10B2903u,
    0x4200F640u, 0x0300F640u, 0x2080F8ACu, 0x3082F8ACu, 0x2088F8ACu, 0x308AF8ACu,
    0x99D7F74Eu, 0x63D8F500u, 0x0744F8D0u, 0xB92969D9u, 0x29016FD9u, 0x2903D001u,
    0x2002D100u, 0xB10BF4C6u, 0x3084F8DAu, 0x101CF8DAu, 0xF8DAB931u, 0x2901107Cu,
    0x2903D001u, 0x2302D100u, 0xB739F4C6u, 0x0084F8DAu, 0x101CF8DAu, 0xF8DAB931u,
    0x2901107Cu, 0x2903D001u, 0x2002D100u, 0xB771F4C6u, 0x0084F8D8u, 0x101CF8D8u,
    0xF8D8B931u, 0x2901107Cu, 0x2903D001u, 0x2002D100u, 0xB48FF4B2u, 0xF6406801u,
    0x42910220u, 0xF640D007u, 0x42910280u, 0xF640D003u, 0x429102C0u, 0x8982D111u,
    0xD10E2A00u, 0x2A0E6882u, 0x2A1AD006u, 0xF644D109u, 0xF2C02068u, 0x477000C2u,
    0x60B0F643u, 0x00C2F2C0u, 0xF5B14770u, 0xF6774FA0u, 0x680199BCu, 0x0220F640u,
    0xD0074291u, 0x0280F640u, 0xD0034291u, 0x02C0F640u, 0xD1074291u, 0x2A008902u,
    0xF245D104u, 0xF2C06020u, 0x477000C2u, 0x4FA0F5B1u, 0x9CC5F677u,
};

/*
 * Compact delta-word-offset contiguous-run hook table for cpapp-b.bin:
 *   each run = { (cnt << 24) | delta_words, repl[0..cnt-1] }, 0u-terminated;
 *   pre-image verified across all patched words via 32-bit FNV-1a.
 */
#define CPAPP_MVP1_PRE_FNV1A 0x5038A75Du
static const uint32_t g_cpapp_mvp1_runs[] = {
    0x02057977u, 0x9E22F188u, 0xDB17BF00u,
    0x0200018Fu, 0x9B23F188u, 0xDB12BF00u,
    0x02035A4Du, 0xF0B12005u, 0x68F09E03u,
    0x01058D70u, 0xBF00E008u,
    0x01000006u, 0xD1040F63u,
    0x01000067u, 0xBF00E013u,
    0x0100000Bu, 0x0F63F1B8u,
    0x0200038Au, 0xF34D1627u, 0x2101B363u,
    0x02004E27u, 0xF33968C8u, 0x4290B6E7u,
    0x0200031Cu, 0xF3395594u, 0xF2C0B0B9u,
    0x02000021u, 0xF3398114u, 0x2804B081u,
    0x0119063Cu, 0xE011E04Au,
    0x01000012u, 0xD10C0F63u,
    0x02098294u, 0x00020202u, 0x00040000u,
    0x02000004u, 0x00020202u, 0x00040000u,
    0x02000001u, 0x00020202u, 0x00040000u,
    0x05016D1Bu, 0x00000012u, 0x00040006u, 0x00000039u, 0x00040000u, 0x00040031u,
    0x0A000005u, 0x00000012u, 0x00040006u, 0x00000039u, 0x00040000u, 0x00040031u, 0x00000012u, 0x00040006u, 0x00000039u, 0x00040000u, 0x00040031u,
    0x010000D0u, 0x00000303u,
    0x0200000Du, 0x00000303u, 0x010B0001u,
    0x02000005u, 0x00000303u, 0x010B0001u,
    0x05000145u, 0x00000208u, 0x00000906u, 0x00000000u, 0x00000208u, 0x00000906u,
    0x05000007u, 0x00000208u, 0x00000906u, 0x00000000u, 0x00000208u, 0x00000906u,
    0x05000001u, 0x0000020Du, 0x00000B2Cu, 0x00000000u, 0x0000020Du, 0x00000B2Cu,
    0x050000C7u, 0x00000208u, 0x00000AD0u, 0x0028AD01u, 0x00000208u, 0x00000AD0u,
    0x05000007u, 0x00000208u, 0x00000AD0u, 0x0028AD01u, 0x00000208u, 0x00000AD0u,
    0x05000001u, 0x00000208u, 0x00000AD0u, 0x0028AD01u, 0x00000208u, 0x00000AD0u,
    0x02000171u, 0x00020204u, 0x00010002u,
    0x0200000Cu, 0x00020204u, 0x00010002u,
    0x02000005u, 0x00020204u, 0x00010002u,
    0x0803BF77u, 0x00040000u, 0x0004000Cu, 0x00040C60u, 0x00000008u, 0x00180640u, 0x00040008u, 0x08400002u, 0x00040002u,
    0x0800000Bu, 0x00040000u, 0x0004000Cu, 0x00040C60u, 0x00000008u, 0x00180640u, 0x00040008u, 0x08400002u, 0x00040002u,
    0x08000002u, 0x000C0004u, 0x0C600004u, 0x00080004u, 0x06400000u, 0x00080018u, 0x00020004u, 0x00020840u, 0x00000004u,
    0x0400013Fu, 0x00040018u, 0x00000004u, 0x00000039u, 0x0000001Du,
    0x0400000Fu, 0x00040018u, 0x00000004u, 0x00000039u, 0x0000001Du,
    0x04000005u, 0x00180000u, 0x00040004u, 0x00390000u, 0x001D0000u,
    0x040000BDu, 0x02030008u, 0x0033FFFFu, 0x00E2005Bu, 0x00080218u,
    0x07000003u, 0x02030008u, 0x0033FFFFu, 0x00E2005Bu, 0x00080218u, 0xFFFF0203u, 0x005B0033u, 0x021800E2u,
    0x03000088u, 0x0006019Au, 0x002D000Au, 0x07D0000Cu,
    0x01000001u, 0x04380438u,
    0x03000004u, 0x00060471u, 0x002D000Au, 0x07D0000Cu,
    0x06000001u, 0x04380438u, 0x000A0006u, 0x000C002Du, 0x000007D0u, 0x04380000u, 0x00080438u,
    0x0109760Du, 0x00000001u,
    0x02000001u, 0x00000001u, 0x00000001u,
    0u,
};

/*
 * Compact byte-packed step-delta streams for cloning s0 (0x00D13EE0) and
 * s1 (0x00D14A98) C11 descriptors into 3072x2112 Camcore dual-stripe crop
 * ([64..3143] inside C01 3168x2112 readout, TotH=3200) at 0x00C23EB0/0x00C24A68.
 * Active EIS (0x2820/0x2880/0x28C0) and APS-C (0x0821/0x0881/0x08C1) are
 * outside Plan A C01 aliasing (standard/off SteadyShot FF 4K 10-bit target).
 * Record format: { int16_le delta; uint8_t cnt (0=end); step bytes (off += step*2,
 * 0xFF escapes to u16_le step) }. Bit-exact with raw u16 delta lists.
 */
static const uint8_t g_c01_desc_shared_deltas[] = {
    0xCCu, 0xFFu, 0x74u, 0x03u, 0x04u, 0x0Eu, 0x04u, 0x0Eu, 0x04u, 0x08u, 0x04u, 0x0Eu, 0x04u, 0x0Eu, 0x04u, 0x08u,
    0x04u, 0x08u, 0x04u, 0x0Cu, 0x04u, 0x08u, 0x04u, 0x08u, 0x04u, 0x0Au, 0x04u, 0x08u, 0x04u, 0x67u, 0xA6u, 0x08u,
    0x04u, 0x02u, 0x2Eu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x02u, 0x02u, 0x02u, 0x02u, 0x02u, 0x04u, 0x02u,
    0x02u, 0x1Fu, 0x19u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x08u, 0x02u, 0x2Au, 0x04u, 0x04u, 0x02u, 0x02u, 0x02u,
    0x02u, 0x09u, 0x55u, 0x04u, 0x04u, 0x04u, 0x04u, 0x02u, 0x04u, 0x04u, 0x04u, 0x30u, 0x04u, 0x04u, 0x02u, 0x02u,
    0x02u, 0x13u, 0x08u, 0x05u, 0x04u, 0x04u, 0x02u, 0x02u, 0x0Bu, 0x06u, 0x0Fu, 0xFFu, 0x30u, 0x01u, 0x04u, 0x04u,
    0x04u, 0x04u, 0x02u, 0x04u, 0x04u, 0x04u, 0x32u, 0x04u, 0x04u, 0x04u, 0x04u, 0x02u, 0x04u, 0x04u, 0x04u, 0x32u,
    0x04u, 0x04u, 0x04u, 0x04u, 0x02u, 0x02u, 0x02u, 0x04u, 0x04u, 0x40u, 0xFFu, 0x60u, 0xFFu, 0x4Au, 0x02u, 0x08u,
    0x08u, 0x13u, 0x04u, 0x04u, 0x34u, 0x04u, 0x04u, 0x04u, 0x02u, 0x02u, 0x10u, 0x02u, 0x4Cu, 0x04u, 0x04u, 0x04u,
    0x04u, 0x02u, 0x04u, 0x04u, 0x04u, 0x02u, 0x19u, 0x02u, 0x06u, 0x04u, 0x04u, 0x05u, 0x04u, 0x04u, 0x02u, 0x02u,
    0x02u, 0x06u, 0x1Au, 0x04u, 0x04u, 0x02u, 0x02u, 0x06u, 0x24u, 0x04u, 0x04u, 0x04u, 0x08u, 0x1Au, 0x2Cu, 0x04u,
    0x04u, 0x04u, 0x08u, 0x1Au, 0x9Eu, 0x04u, 0x04u, 0x04u, 0x04u, 0x02u, 0x04u, 0x04u, 0x04u, 0x1Bu, 0x02u, 0x06u,
    0x04u, 0x04u, 0x07u, 0x04u, 0x04u, 0x04u, 0x04u, 0x02u, 0x04u, 0x04u, 0x04u, 0x1Bu, 0x02u, 0x06u, 0x04u, 0x04u,
    0x07u, 0x04u, 0x04u, 0x04u, 0x04u, 0x02u, 0x04u, 0x04u, 0x04u, 0x1Bu, 0x02u, 0x06u, 0x04u, 0x04u, 0x80u, 0xFEu,
    0x49u, 0x02u, 0x04u, 0x04u, 0x06u, 0x04u, 0x04u, 0x04u, 0x06u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x06u,
    0x04u, 0x04u, 0x04u, 0x06u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x08u, 0x04u, 0x04u,
    0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x06u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x06u,
    0x04u, 0x04u, 0x4Du, 0xCAu, 0x0Cu, 0x88u, 0x02u, 0x50u, 0x05u, 0xAEu, 0x24u, 0x19u, 0x02u, 0x26u, 0x04u, 0x02u,
    0x02u, 0x0Fu, 0x1Eu, 0x25u, 0x04u, 0x02u, 0x02u, 0x0Fu, 0x1Eu, 0x22u, 0xA0u, 0xFFu, 0x22u, 0xD6u, 0x04u, 0x04u,
    0x04u, 0x04u, 0x04u, 0xD9u, 0x04u, 0x04u, 0x04u, 0x02u, 0x2Eu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x02u,
    0x02u, 0x02u, 0x02u, 0x02u, 0x04u, 0x05u, 0x37u, 0x04u, 0x04u, 0xFFu, 0x14u, 0x02u, 0x04u, 0x04u, 0x04u, 0x0Du,
    0x08u, 0x90u, 0xFFu, 0x20u, 0xBDu, 0x04u, 0x04u, 0x06u, 0x04u, 0x04u, 0xFFu, 0xEDu, 0x02u, 0x08u, 0x04u, 0x04u,
    0x04u, 0x08u, 0x0Au, 0x04u, 0x02u, 0x02u, 0x0Au, 0x15u, 0x10u, 0x05u, 0x04u, 0x04u, 0x04u, 0x08u, 0x0Au, 0x04u,
    0x02u, 0x02u, 0x0Au, 0x15u, 0x10u, 0x22u, 0xFEu, 0xFFu, 0x10u, 0x09u, 0x08u, 0x0Au, 0x12u, 0x0Cu, 0x12u, 0x08u,
    0x0Au, 0x0Cu, 0x0Cu, 0x10u, 0x0Cu, 0x0Cu, 0x0Eu, 0x0Cu, 0x69u, 0xE6u, 0xFFu, 0x0Bu, 0xFFu, 0x4Eu, 0x02u, 0x08u,
    0x08u, 0xFCu, 0x04u, 0xFFu, 0xD4u, 0x01u, 0x04u, 0x4Cu, 0x04u, 0x4Cu, 0x04u, 0xE8u, 0xFFu, 0x04u, 0xFFu, 0x4Cu,
    0x03u, 0xFFu, 0xD8u, 0x01u, 0x50u, 0x50u, 0xD0u, 0xFFu, 0x0Du, 0x0Bu, 0x12u, 0x12u, 0x0Cu, 0x12u, 0x12u, 0x0Cu,
    0x0Cu, 0x10u, 0x0Cu, 0x0Cu, 0x0Eu, 0x0Cu, 0xE4u, 0xFFu, 0x0Du, 0xD7u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0xFFu,
    0x91u, 0x03u, 0x04u, 0x04u, 0x02u, 0x02u, 0x05u, 0x0Au, 0xFCu, 0xFFu, 0x05u, 0x0Du, 0x42u, 0xFFu, 0x4Eu, 0x01u,
    0x46u, 0x04u, 0x00u, 0x00u, 0x00u,
};
static const uint8_t g_c01_desc_s0_deltas[] = {
    0x40u, 0xFFu, 0x03u, 0xFFu, 0xB4u, 0x03u, 0x5Fu, 0x5Au, 0x04u, 0x00u, 0x02u, 0x0Eu, 0x42u, 0xA0u, 0xFFu, 0x01u,
    0xFFu, 0x2Bu, 0x02u, 0x00u, 0x00u, 0x00u,
};
static const uint8_t g_c01_desc_s1_deltas[] = {
    0x80u, 0xFEu, 0x34u, 0x00u, 0x04u, 0x04u, 0x0Au, 0x04u, 0x04u, 0x0Au, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x0Au,
    0x04u, 0x04u, 0x0Au, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x08u, 0x04u, 0x04u, 0x04u, 0x04u,
    0x04u, 0x04u, 0x04u, 0x04u, 0x06u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x06u, 0x04u, 0x04u,
    0x4Du, 0xC9u, 0x01u, 0xFFu, 0x33u, 0x02u, 0x02u, 0x58u, 0x02u, 0xFFu, 0xFFu, 0x0Du, 0xFFu, 0xC3u, 0x01u, 0x04u,
    0x04u, 0x04u, 0x02u, 0x2Eu, 0x04u, 0x14u, 0x02u, 0x02u, 0x02u, 0x02u, 0x02u, 0xA0u, 0xFFu, 0x09u, 0xD4u, 0x04u,
    0x04u, 0x04u, 0x04u, 0x04u, 0xECu, 0x01u, 0xFFu, 0xBFu, 0x02u, 0x40u, 0xFFu, 0x07u, 0xFFu, 0xBEu, 0x02u, 0xFFu,
    0x44u, 0x01u, 0x04u, 0x02u, 0x54u, 0x04u, 0x02u, 0xFCu, 0xFFu, 0x02u, 0x02u, 0x42u, 0x00u, 0x00u, 0x00u,
};
static const uint16_t g_c01_desc_fixed_both[] = { 0x1DEu, 65u, 0x004u, 8u, 0x004u, 57u, 0x004u, 8u, 0x004u, 57u, 0x01Au, 57u, 0x008u, 57u, 0x008u, 57u, 0x078u, 118u, 0x010u, 2273u, 0x014u, 32u, 0x002u, 154u, 0x04Au, 2270u, 0x002u, 622u, 0x00Au, 2269u, 0x004u, 142u, 0x004u, 153u, 0x004u, 154u, 0x004u, 2269u, 0x004u, 142u, 0x00Eu, 2269u, 0x022u, 804u, 0x002u, 2403u, 0x00Eu, 804u, 0x230u, 529u, 0x004u, 529u, 0x008u, 6608u, 0x008u, 537u, 0x002u, 4u, 0x3A2u, 0u, 0x002u, 0u, 0x002u, 344u, 0x002u, 211u, 0x002u, 612u, 0x002u, 211u, 0x006u, 67u, 0x006u, 4u, 0x03Au, 0u, 0x004u, 0u, 0u };
static const uint16_t g_c01_desc_fixed_s0[] = { 0x33Cu, 64u, 0x002u, 1959u, 0x00Cu, 64u, 0x05Au, 1u, 0x004u, 1u, 0x002u, 1u, 0u };
static const uint16_t g_c01_desc_fixed_s1[] = { 0x33Cu, 1304u, 0x002u, 3143u, 0u };

static void cpapp_clone_u32(uint64_t dst, uint64_t src, uint32_t bytes)
{
    for (uint32_t i = 0u; i < bytes; i += 4u) {
        mmio_w32(dst + i, mmio_r32(src + i));
    }
}

static void apply_c01_deltas(uint64_t dst, const uint8_t *p)
{
    for (;;) {
        int16_t d = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
        uint32_t cnt = p[2];
        p += 3;
        if (cnt == 0u) {
            break;
        }
        uint32_t off = 0u;
        while (cnt-- != 0u) {
            uint32_t step = *p++;
            if (step == 255u) {
                step = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
                p += 2;
            }
            off += step * 2u;
            mmio_w16(dst + off, (uint16_t)((int32_t)mmio_r16(dst + off) + d));
        }
    }
}

static void apply_c01_fixed(uint64_t dst, const uint16_t *p)
{
    for (; p[0] != 0u; p += 2) {
        dst += p[0];
        mmio_w16(dst, p[1]);
    }
}

static void build_c01_desc(uint64_t dst, uint64_t src, const uint8_t *d_priv, const uint16_t *f_priv)
{
    cpapp_clone_u32(dst, src, 0xBB8u);
    apply_c01_deltas(dst, g_c01_desc_shared_deltas);
    apply_c01_deltas(dst, d_priv);
    apply_c01_fixed(dst, g_c01_desc_fixed_both);
    apply_c01_fixed(dst, f_priv);
}

#define CPAPP_ZAF_SRC_PRE_FNV1A 0xD5ECF7ACu

static void build_c01_rodata_caves(uint64_t cp_va)
{
    uint64_t zaf = cp_va + CPAPP_C01_ZAF_RO_CAVE_OFF;

    build_c01_desc(cp_va + CPAPP_C01_DESC_S0_OFF, cp_va + 0x00C0BEE0u,
                   g_c01_desc_s0_deltas, g_c01_desc_fixed_s0);
    build_c01_desc(cp_va + CPAPP_C01_DESC_S1_OFF, cp_va + 0x00C0CA98u,
                   g_c01_desc_s1_deltas, g_c01_desc_fixed_s1);

    /* zaf_c01 @ 0x00C25620 (0x270 B cloned from 0x00D2DD58; high u16s at +70..+78 are 0) */
    cpapp_clone_u32(zaf, cp_va + CPAPP_ZAF_C01_SRC_OFF, 0x270u);
    mmio_w32(zaf + 0x70u, 0x00000001u);
    mmio_w32(zaf + 0x74u, 0x00000100u);
    mmio_w32(zaf + 0x78u, 0x00000001u);
    mmio_w32(zaf + 0x80u, 0x00010101u);

    for (uint32_t off = (CPAPP_C01_DESC_S0_OFF & ~63u); off <= CPAPP_C01_RO_CAVE_END_OFF; off += 64u) {
        dcache_clean_poc(cp_va + off);
    }
}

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
        for (uint32_t c = 0; c < 2u; c++) {
            uint64_t pci_addr = outbound_base + (c == 0u ? 0x800108000ull : 0x000108000ull);
            if (((r5_mira_pcie_map_outbound_fn)(uintptr_t)MIRA_PCIE_MAP_OUTBOUND_VA)(
                    pci_addr, 0x01100000ull) != 0) {
                continue;
            }
            uint64_t cp_va = ((r5_mira_pcie_xlat_addr_fn)(uintptr_t)MIRA_PCIE_XLAT_ADDR_VA)(pci_addr);

            /* Wait for Cetus Ld Config MEM:2 to finish writing past .rodata & .text caves */
            uint32_t loaded = 0u;
            uint32_t tries = (c == 0u) ? 500000u : 50000u;
            for (uint32_t i = 0; i < tries; i++) {
                if (mmio_r32(cp_va + CP_CAVE_PRE_OFF) == CP_CAVE_PRE_MAGIC &&
                    mmio_r32(cp_va + 0x00FFADC8u) == 0x0000000Bu) {
                    loaded = 1u;
                    break;
                }
            }
            if (!loaded) {
                continue;
            }

            uint32_t n_cave = (uint32_t)(sizeof(g_cpapp_cave) / sizeof(g_cpapp_cave[0]));
            uint32_t all_match = 1u;
            for (uint32_t i = 0; i < n_cave; i++) {
                if (mmio_r32(cp_va + CP_CAVE_OFF + i * 4u) != 0u) {
                    all_match = 0u;
                    break;
                }
            }
            for (uint32_t off = CPAPP_C01_RO_CAVE_OFF; all_match && off < CPAPP_C01_RO_CAVE_END_OFF; off += 4u) {
                if (mmio_r32(cp_va + off) != 0u) {
                    all_match = 0u;
                    break;
                }
            }
            uint32_t zh = 0x811C9DC5u;
            for (uint32_t i = 0u; all_match && i < 0x270u; i += 4u) {
                zh = fnv_fold(zh, mmio_r32(cp_va + CPAPP_ZAF_C01_SRC_OFF + i), 4u);
            }
            if (zh != CPAPP_ZAF_SRC_PRE_FNV1A) {
                all_match = 0u;
            }
            if (all_match &&
                run_patch_table(cp_va, g_cpapp_mvp1_runs, CPAPP_MVP1_PRE_FNV1A, 0u) != 0u) {
                all_match = 0u;
            }
            if (all_match) {
                build_c01_rodata_caves(cp_va);
                for (uint32_t i = 0; i < n_cave; i++) {
                    uint64_t dst = cp_va + CP_CAVE_OFF + i * 4u;
                    mmio_w32(dst, g_cpapp_cave[i]);
                    dcache_clean_poc(dst);
                }
                (void)run_patch_table(cp_va, g_cpapp_mvp1_runs, 0u, 2u);
                __asm__ volatile("dsb sy" ::: "memory");
                (void)mmio_r32(cp_va + CP_CAVE_OFF);
                break;
            }
        }
    }

    ((r5_mira_send_krne_fn)(uintptr_t)MIRA_SEND_KRNE_VA)(ctx);
}

/*
 * Compact delta-packed CreateCh table indices (es_idx = cc_idx for HEVC; cc_idx - 2 for AVC;
 * 207 total slots = 185 4K (8-bit & 10-bit, stype=0x04/0x18/0x0e, fr_cod=0..8) + 22 8K):
 *   Stream records: { n_slots, flags (b0=is_8k, b1=es_delta==2, b2=has_vc0), first_lo, first_hi, deltas[n_slots-1] }
 */
static const uint8_t g_avcam_slot_stream[] = {
    0x2Du, 0x00u, 0x90u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x13u, 0x01u, 0x03u, 0x01u,
    0x01u, 0x01u, 0x09u, 0x01u, 0x1Du, 0x01u, 0x03u, 0x01u, 0x01u, 0x01u, 0x01u, 0x1Au, 0x01u, 0x01u, 0x01u, 0x01u,
    0x01u, 0x04u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x10u, 0x11u, 0x01u, 0x07u, 0x01u, 0x09u, 0x01u, 0x01u, 0x01u,
    0x06u, 0x01u, 0xB5u, 0x01u, 0x01u, 0x01u, 0x3Au, 0x01u, 0x01u, 0x27u, 0x02u, 0x03u, 0x00u, 0x01u, 0x01u, 0x01u,
    0x01u, 0x01u, 0x01u, 0x0Fu, 0x02u, 0x02u, 0x09u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x0Du, 0x01u,
    0x01u, 0x01u, 0x01u, 0x01u, 0x08u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u,
    0x01u, 0x01u, 0x3Au, 0x36u, 0x04u, 0x99u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x07u, 0x01u, 0x01u,
    0x01u, 0x01u, 0x03u, 0x01u, 0x05u, 0x01u, 0x09u, 0x01u, 0x01u, 0x01u, 0x02u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u,
    0x05u, 0x01u, 0x01u, 0x01u, 0x0Cu, 0x01u, 0x06u, 0x01u, 0x01u, 0x1Du, 0x01u, 0x01u, 0x17u, 0x01u, 0x01u, 0x09u,
    0x07u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x09u, 0x01u, 0x05u, 0x01u, 0x01u, 0x01u, 0x10u, 0x05u, 0xB8u, 0x01u,
    0x01u, 0x01u, 0x07u, 0x07u, 0x01u, 0x01u, 0x01u, 0x29u, 0x01u, 0x01u, 0x01u, 0x2Fu, 0x01u, 0x01u, 0x01u, 0x2Fu,
    0x06u, 0x19u, 0x00u, 0x02u, 0x12u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u,
    0x34u, 0x01u, 0x03u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x04u, 0x01u, 0x01u, 0x01u, 0x01u, 0x05u, 0x01u, 0x03u,
    0x01u, 0x01u, 0x04u, 0x02u, 0x01u, 0x01u, 0x01u, 0x01u, 0x01u, 0x0Du, 0x01u, 0x03u, 0x01u, 0x01u, 0x01u, 0x01u,
    0x01u, 0x00u,
};

/*
 * Compact delta-word-offset contiguous-run patch table for av-cam.bin (77 u32 words -> 34 runs):
 *   { (cnt << 24) | delta_words, repl[0..cnt-1] }, 0u-terminated;
 *   pre-image verified across all 77 words via 32-bit FNV-1a.
 */
#define AVCAM_U32_PRE_FNV1A 0x16C1E390u
static const uint32_t g_avcam_u32_runs[] = {
    0x0103F5E7u, 0x52830009u,
    0x01000001u, 0x54000142u,
    0x0100000Bu, 0x52820009u,
    0x01000002u, 0x54000123u,
    0x05006836u, 0x51400769u, 0x7120013Fu, 0x540000C1u, 0x12003F08u, 0x7140051Fu,
    0x01000001u, 0x321E03E8u,
    0x0100000Bu, 0x7130011Fu,
    0x01000002u, 0x7120013Fu,
    0x01000001u, 0x528002E8u,
    0x01014AE6u, 0x7100315Fu,
    0x01000004u, 0x7102013Fu,
    0x0100000Au, 0x7130013Fu,
    0x01000002u, 0x7120013Fu,
    0x01003AB7u, 0x7100315Fu,
    0x01000004u, 0x7102013Fu,
    0x0100000Au, 0x7130013Fu,
    0x01000002u, 0x7120013Fu,
    0x0800A74Cu, 0x7940D009u, 0x2A1F03E0u, 0x51200108u, 0x7101C11Fu, 0x54000088u, 0x51300129u, 0x710C013Fu, 0x1A9F87E0u,
    0x0101D214u, 0x5283000Au,
    0x02000001u, 0x54000062u, 0x14000018u,
    0x01000002u, 0x52820009u,
    0x01000001u, 0x54000263u,
    0x01008D15u, 0x52830009u,
    0x01000001u, 0x54000123u,
    0x01000003u, 0x52820009u,
    0x01000001u, 0x54000063u,
    0x0C0008C9u, 0x12003E68u, 0x712002BFu, 0x52818009u, 0x7A490100u, 0x540000C0u, 0x714006BFu, 0x52830009u, 0x7A490100u, 0x54000040u, 0x14000018u, 0x320003E0u, 0x14000039u,
    0x05000013u, 0x713C011Fu, 0x54000080u, 0x52821C09u, 0x6B0902BFu, 0x540001E1u,
    0x0100F300u, 0xD503201Fu,
    0x01036954u, 0x00020000u,
    0x07000002u, 0x0C000000u, 0x0C000800u, 0x00000800u, 0x0C000000u, 0x00000800u, 0x0C000000u, 0x00000800u,
    0x0700000Du, 0x0C000000u, 0x0C000800u, 0x00000800u, 0x0C000000u, 0x00000800u, 0x0C000000u, 0x00000800u,
    0x0300DB80u, 0x00001800u, 0x00001000u, 0x00000004u,
    0x03000011u, 0x00000C00u, 0x00000800u, 0x00000017u,
    0u,
};

static int avcam_cw16(uint64_t va, uint16_t expect, uint16_t repl, uint32_t pass)
{
    if (pass == 0u) {
        return (mmio_r16(va) == expect) ? 0 : -1;
    }
    mmio_w16(va, repl);
    return 0;
}

static int avcam_cw32(uint64_t va, uint32_t expect, uint32_t repl, uint32_t pass)
{
    if (pass == 0u) {
        return (mmio_r32(va) == expect) ? 0 : -1;
    }
    mmio_w32(va, repl);
    return 0;
}

static int apply_avcam_slot_stream(uint32_t pass)
{
    const uint8_t *p = g_avcam_slot_stream;
    while (*p != 0u) {
        uint32_t n_slots = p[0];
        uint32_t flags = p[1];
        uint32_t is_8k = flags & 1u;
        uint32_t es_delta = (flags & 2u) ? 2u : 0u;
        uint32_t sps_off = es_delta ? 0x8Eu : 0x8Au;
        uint16_t exp_vc0 = (flags & 4u) ? (is_8k ? 2176u : (es_delta ? 1072u : 1088u)) : 0u;
        uint16_t new_vc0 = (uint16_t)(1024u << is_8k);
        uint16_t exp_w = (uint16_t)(3840u << is_8k);
        uint16_t exp_h = (uint16_t)(2160u << is_8k);
        uint16_t new_w = (uint16_t)(3072u << is_8k);
        uint16_t new_h = (uint16_t)(2048u << is_8k);
        uint32_t exp_wh = 0x08700F00u << is_8k;
        uint32_t new_wh = 0x08000C00u << is_8k;
        uint32_t exp_bw = 5760u << is_8k;
        uint32_t new_bw = 4608u << is_8k;
        uint32_t ci = (uint32_t)p[2] | ((uint32_t)p[3] << 8);
        p += 4;
        for (uint32_t i = 0u; i < n_slots; i++) {
            if (i != 0u) {
                ci += *p++;
            }
            uint64_t cc = AVCAM_DRAM_BASE + AVCAM_CC_BASE + (uint64_t)ci * AVCAM_CC_STRIDE;
            uint64_t es = AVCAM_DRAM_BASE + AVCAM_ES_BASE + (uint64_t)(ci - es_delta) * AVCAM_ES_STRIDE;
            if (avcam_cw16(cc + 0x7Eu, exp_w, new_w, pass) != 0 ||
                avcam_cw16(cc + 0x80u, exp_h, new_h, pass) != 0 ||
                avcam_cw32(es + 0x04u, exp_wh, new_wh, pass) != 0 ||
                avcam_cw32(es + 0x34u, exp_w, new_w, pass) != 0 ||
                avcam_cw32(es + 0x38u, exp_h, new_h, pass) != 0 ||
                avcam_cw32(es + 0x4Cu, exp_bw, new_bw, pass) != 0 ||
                avcam_cw16(es + sps_off, exp_w, new_w, pass) != 0 ||
                avcam_cw16(es + sps_off + 2u, exp_h, new_h, pass) != 0) {
                return -1;
            }
            if (exp_vc0 != 0u &&
                avcam_cw16(es + 0x56u, exp_vc0, new_vc0, pass) != 0) {
                return -1;
            }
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
    for (uint32_t pass = 0u; pass < 2u; pass++) {
        if (run_patch_table(AVCAM_DRAM_BASE, g_avcam_u32_runs, AVCAM_U32_PRE_FNV1A, pass) != 0u) {
            return -1;
        }
        if (apply_avcam_slot_stream(pass) != 0) {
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

static __attribute__((noinline)) void copy_zpad(uint64_t dst_va, const uint8_t *src,
                                                uint32_t len, uint32_t total)
{
    volatile uint8_t *dst = (volatile uint8_t *)(uintptr_t)dst_va;
    for (uint32_t i = 0; i < total; i++) {
        dst[i] = (i < len) ? src[i] : 0u;
    }
}

static void patch_initrd_in_dram(void)
{
    const uint8_t *og_src = r5_og_patch_start;
    uint32_t og_len = (uint32_t)(r5_og_patch_end - og_src);
    uint32_t tail_len = (uint32_t)(sizeof(g_setup_rootfs_tail) - 1u);
    uint32_t sr_len = INITRD_SR_EXEC_OFF + tail_len;

    if (og_len == 0u || og_len > 2048u || sr_len > 1024u) {
        return;
    }

    uint64_t ino_base = INITRD_DRAM_BASE + INITRD_INO126_OFF;
    uint64_t data_base = INITRD_DRAM_BASE + INITRD_INO126_DATA_OFF;
    uint64_t sr_data = data_base + (INITRD_INO128_DATA_OFF - INITRD_INO126_DATA_OFF) + INITRD_SR_EXEC_OFF;

    /* Strict pre-image verification of ext2 superblock + inodes 126/128 */
    if (mmio_r16(INITRD_DRAM_BASE + INITRD_SB_MAGIC_OFF) != 0xEF53u) {
        return;
    }
    if (mmio_r32(ino_base + 0x04u) != 1205u ||
        *(volatile uint64_t *)(uintptr_t)(ino_base + 0x28u) !=
            (((uint64_t)INITRD_INO126_BLK1_IDX << 32) | INITRD_INO126_BLK0_IDX) ||
        mmio_r32(ino_base + (INITRD_INO128_OFF - INITRD_INO126_OFF) + 0x04u) != 593u ||
        mmio_r32(ino_base + (INITRD_INO128_OFF - INITRD_INO126_OFF) + 0x28u) != INITRD_INO128_BLK0_IDX ||
        mmio_r16(sr_data) != 0x6509u) {
        return;
    }

    /* Place og_patch ELF into setup_console's original 2 KiB contiguous blocks */
    copy_zpad(data_base, og_src, og_len, 2048u);
    mmio_w16(ino_base + 0x00u, 0x81EDu); /* 0100755 */
    mmio_w32(ino_base + 0x04u, og_len);

    /* Replace tail of /sbin/initrc/setup_rootfs inside its single 1024-byte block */
    copy_zpad(sr_data, (const uint8_t *)g_setup_rootfs_tail, tail_len,
              1024u - INITRD_SR_EXEC_OFF);
    mmio_w32(ino_base + (INITRD_INO128_OFF - INITRD_INO126_OFF) + 0x04u, sr_len);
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

static __attribute__((noinline)) int apply_u32_patch(uint64_t va, uint32_t expect, uint32_t replacement,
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
#if R5_CHAINLOAD_CETUS_LOG
    uint32_t init_8f10 = mmio_r32(MIRA_SCU_BOOTPIN_STS);
    uint32_t init_cp_rst = mmio_r32(R5_SCU_CP_RESET);
    uint32_t init_cp_mode = mmio_r32(R5_SCU_CP_BOOTMODE);
#endif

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
#endif

    uint8_t boot0_key[64];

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

    if (mmio_r32(EXBL_HDR_VA) != 0x4C425845u) { /* "EXBL" */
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
            memzero_u8(boot0_key, sizeof(boot0_key));
            memzero_u8(g_sec_dma, sizeof(g_sec_dma));
            fatal_halt("spacc decrypt failed", (uint32_t)(-rc));
        }
        copy_u32_words(sec_dst, (const uint32_t *)(const void *)g_sec_dma, 128u);
    }

    /* Scrub temporary key material and reset SPACC context key to zero */
    memzero_u8(boot0_key, sizeof(boot0_key));
    r5_spacc_load_key(boot0_key);
    memzero_u8(g_sec_dma, sizeof(g_sec_dma));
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
