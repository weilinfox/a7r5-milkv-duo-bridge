/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Route A Stage 2 (MVP-1): Pure-RAM Linux userspace patcher for Sony A7R V
 * (ILCE-7RM5, stock firmware 4.00).
 *
 * Executed once during cold boot from /tmp_wbshd/og (tmpfs) immediately after
 * /usr is mounted and before insmod_drv2 / bootin.elf start.
 * Patches /usr/lib/libmpr.so in tmpfs and bind-mounts it (av-cam.bin is
 * loaded directly into Mira DRAM at 0x401000000 by loader_emmc.bin and patched
 * there in r5_mira_pre_kernel_hook before Linux boots).
 * Strictly read-only on all camera flash (ZERO writes to /system or /usr).
 */
#include <stdint.h>

#define AT_FDCWD            (-100L)
#define O_RDONLY            0
#define O_WRONLY            1
#define O_RDWR              2
#define O_CREAT             0100
#define O_TRUNC             01000
#define MS_BIND             4096UL

#define SYS_mount           40L
#define SYS_openat          56L
#define SYS_close           57L
#define SYS_read            63L
#define SYS_write           64L
#define SYS_pread64         67L
#define SYS_pwrite64        68L
#define SYS_exit_group      94L

__attribute__((noinline))
static long sc(long n, long a0, long a1, long a2, long a3, long a4)
{
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4)
                     : "memory");
    return x0;
}

static uint8_t g_copy_buf[16384];

static long copy_file(const char *src, const char *dst, long mode)
{
    long sfd = sc(SYS_openat, AT_FDCWD, (long)src, O_RDONLY, 0, 0);
    if (sfd < 0) {
        return -1;
    }
    long dfd = sc(SYS_openat, AT_FDCWD, (long)dst, O_RDWR | O_CREAT | O_TRUNC, mode, 0);
    if (dfd < 0) {
        (void)sc(SYS_close, sfd, 0, 0, 0, 0);
        return -2;
    }
    for (;;) {
        long r = sc(SYS_read, sfd, (long)g_copy_buf, (long)sizeof(g_copy_buf), 0, 0);
        if (r <= 0) {
            (void)sc(SYS_close, sfd, 0, 0, 0, 0);
            if (r < 0) {
                (void)sc(SYS_close, dfd, 0, 0, 0, 0);
                return -3;
            }
            return dfd;
        }
        long done = 0;
        while (done < r) {
            long w = sc(SYS_write, dfd, (long)(g_copy_buf + done), r - done, 0, 0);
            if (w <= 0) {
                (void)sc(SYS_close, dfd, 0, 0, 0, 0);
                (void)sc(SYS_close, sfd, 0, 0, 0, 0);
                return -4;
            }
            done += w;
        }
    }
}

struct u32_patch {
    uint32_t off;
    uint32_t expect;
    uint32_t repl;
};

static const struct u32_patch g_libmpr_patches[] = {
    /* g_videoParamComb (10-bit 4K -> 3072x2048, 8K -> 6144x4096; VPC[0] 8-bit 4K untouched) */
    { 0x2D168Cu, 0x08700F00u, 0x08000C00u }, /* VPC[2] XAVC S 4K 4:2:2 10-bit */
    { 0x2D16BCu, 0x10E01E00u, 0x10001800u }, /* VPC[4] XAVC HS 8K 4:2:0 10-bit */
    { 0x2D16D4u, 0x08700F00u, 0x08000C00u }, /* VPC[5] XAVC HS 4K 4:2:0 10-bit */
    { 0x2D1704u, 0x08700F00u, 0x08000C00u }, /* VPC[7] XAVC HS 4K 4:2:2 10-bit */
    { 0x2D1734u, 0x08700F00u, 0x08000C00u }, /* VPC[9] XAVC S-I 4K 4:2:2 10-bit */
    /* ConvWriterParam: true-3:2 dimensions for all 10-bit 4K/8K, keeping VPC[0] 8-bit 3840x2160 */
    { 0x222A34u, 0x52810E06u, 0x52810006u }, /* VPC[2/9] AVC 10-bit 4K H: 2160 -> 2048 */
    { 0x222A38u, 0x5281E007u, 0x52818007u }, /* VPC[2/9] AVC 10-bit 4K W: 3840 -> 3072 */
    { 0x222BE8u, 0x52820007u, 0x5281E007u }, /* unused DCI tail W: 4096 -> 3840 for VPC[0] */
    { 0x222C14u, 0x17FFFF88u, 0x17FFFFF4u }, /* VPC[0] AVC 8-bit 4K -> 0x222BE4 (3840x2160) */
    { 0x222A64u, 0x52821C06u, 0x52820006u }, /* VPC[4/13] HEVC 8K H: 4320 -> 4096 */
    { 0x222A68u, 0x5283C007u, 0x52830007u }, /* VPC[4/13] HEVC 8K W: 7680 -> 6144 */
    { 0x222A80u, 0x52810E06u, 0x52810006u }, /* VPC[5/7] HEVC 4K H: 2160 -> 2048 */
    { 0x222A84u, 0x5281E007u, 0x52818007u }, /* VPC[5/7] HEVC 4K W: 3840 -> 3072 */
    /* GetLevelIdc: AVC Long-GOP 4K (both 2048 10b & 2160 8b -> L5.1/5.2) + HEVC 4K/8K */
    { 0x2225F0u, 0x7121C01Fu, 0x7120001Fu }, /* AVC Long-GOP 4K: cmp w0, #0x800 */
    { 0x2225F4u, 0x54000420u, 0x54000422u }, /* b.hs 0x222678 (L5.1 24/25/30p, L5.2 50/60p) */
    { 0x22274Cu, 0x7121C01Fu, 0x7120001Fu }, /* HEVC 4K cmp w0, #0x870 -> #0x800 */
    { 0x222754u, 0x52821C02u, 0x52820002u }, /* HEVC 8K mov w2, #0x10e0 -> #0x1000 */
    /* ConvertSizeToResolutionEnum: W >= 6144 && H >= 4096 -> 4 (8K) for 6144x4096 & 7680x4320 */
    { 0x2222A8u, 0x5283C000u, 0x52830000u }, /* mov w0, #0x1800 */
    { 0x2222B0u, 0x52821C00u, 0x52820000u }, /* mov w0, #0x1000 */
    { 0x2222B4u, 0x7A400020u, 0x7A402020u }, /* ccmp w1, w0, #0x0, hs */
    { 0x2222B8u, 0x1A9F17E0u, 0x1A9F37E0u }, /* cset w0, hs */
    /* BuildVideoStsd: accept non-16:9 width/height directly in MP4 stsd/tkhd */
    { 0x223FDCu, 0x52800040u, 0x14000024u }, /* b 0x22406c */
    /* GetVprfProfile: keep stock 3840/7680/1920 AND accept 3072/6144 for both avc1 & hvc1 */
    { 0x22562Cu, 0x7140047Fu, 0x7130007Fu }, /* avc1 unused DCI #0x1000 -> #0xc00 (3072) */
    { 0x225A14u, 0x5283C003u, 0x7130001Fu }, /* hvc1 4:2:2 4K: cmp w0, #0xc00 (keeps 3840 @0x225A0C) */
    { 0x225A18u, 0x6B03001Fu, 0x540009E0u }, /* hvc1 4:2:2 4K: b.eq 0x225b54 (stock 0x225A1C rejects !=) */
    { 0x225A20u, 0xB9401420u, 0x7130001Fu }, /* hvc1 4:2:0 3:2: cmp w0, #0xc00 (3072) */
    { 0x225A24u, 0x529EF401u, 0x54000420u }, /* hvc1 4:2:0 3:2: b.eq 0x225aa8 */
    { 0x225A28u, 0x72A00061u, 0x52830003u }, /* hvc1 4:2:0 3:2: mov w3, #0x1800 (6144) */
    { 0x225A2Cu, 0x6B01001Fu, 0x6B03001Fu }, /* hvc1 4:2:0 3:2: cmp w0, w3 */
    { 0x225A30u, 0x54000CE0u, 0x54000780u }, /* hvc1 4:2:0 3:2: b.eq 0x225b20 */
    { 0x225A34u, 0x529DE801u, 0x17FFFEE4u }, /* hvc1 4:2:0 3:2: b 0x2255c4 */
    { 0x225A68u, 0x54FFDAE1u, 0x54FFFDC1u }, /* hvc1 4:2:0 tail: b.ne 0x225a20 (keeps 3840/7680/1920) */
    /* GetVprfSar: fallback returns 1:1 square pixel SAR (0) instead of error (3) */
    { 0x225BF8u, 0x52800060u, 0x14000010u }, /* b 0x225c38 */
    /* XavcsMovieReader: in-camera playback accepts BOTH stock 3840/7680 AND 3072/6144 */
    { 0x10D054u, 0x7120003Fu, 0x7130003Fu }, /* unused 2K DCI #0x800 -> #0xc00 (3072) */
    { 0x10D058u, 0x54FFFD61u, 0x540007A0u }, /* b.eq 0x10d14c (4K playback handler) */
    { 0x10D05Cu, 0x7146407Fu, 0x17FFFFEAu }, /* b 0x10d004 */
    { 0x10D088u, 0x7140043Fu, 0x14000013u }, /* unused 4K DCI -> 0x10d0d4 */
    { 0x10D0D4u, 0x529F0A60u, 0x52830000u }, /* mov w0, #0x1800 (6144) */
    { 0x10D0D8u, 0x72A003A0u, 0x6B00003Fu }, /* cmp w1, w0 */
    { 0x10D0DCu, 0x6B00007Fu, 0x54FFFE00u }, /* b.eq 0x10d09c (8K playback handler) */
    { 0x10D0E0u, 0x54000100u, 0x17FFFFECu }, /* b 0x10d090 (stock 7680 check) */
};

__attribute__((section(".text.entry"), noreturn))
void _start(void)
{
    int rc_mp = 0;
    long fd = copy_file("/usr/lib/libmpr.so", "/tmp_wbshd/libmpr.so", 0755);
    if (fd < 0) {
        rc_mp = 1;
    } else {
        uint32_t n_patches = (uint32_t)(sizeof(g_libmpr_patches) / sizeof(g_libmpr_patches[0]));
        for (uint32_t i = 0; i < n_patches; i++) {
            uint32_t cur = 0u;
            uint32_t repl = g_libmpr_patches[i].repl;
            if (sc(SYS_pread64, fd, (long)&cur, 4L, (long)g_libmpr_patches[i].off, 0) != 4L ||
                cur != g_libmpr_patches[i].expect ||
                sc(SYS_pwrite64, fd, (long)&repl, 4L, (long)g_libmpr_patches[i].off, 0) != 4L) {
                rc_mp = 2;
                break;
            }
        }
        (void)sc(SYS_close, fd, 0, 0, 0, 0);
        if (rc_mp == 0 &&
            sc(SYS_mount, (long)"/tmp_wbshd/libmpr.so", (long)"/usr/lib/libmpr.so", 0, MS_BIND, 0) != 0) {
            rc_mp = 3;
        }
    }

    char msg[12];
    msg[0] = '['; msg[1] = 'o'; msg[2] = 'g'; msg[3] = ']'; msg[4] = ' ';
    msg[5] = 'm'; msg[6] = '='; msg[7] = (char)('0' + rc_mp); msg[8] = '\n';
    fd = sc(SYS_openat, AT_FDCWD, (long)"/dev/kmsg", O_WRONLY, 0, 0);
    if (fd >= 0) {
        (void)sc(SYS_write, fd, (long)msg, 9, 0, 0);
        (void)sc(SYS_close, fd, 0, 0, 0, 0);
    }
    fd = sc(SYS_openat, AT_FDCWD, (long)"/tmp_wbshd/og.status", O_WRONLY | O_CREAT | O_TRUNC, 0644, 0);
    if (fd >= 0) {
        (void)sc(SYS_write, fd, (long)msg, 9, 0, 0);
        (void)sc(SYS_close, fd, 0, 0, 0, 0);
    }

    (void)sc(SYS_exit_group, 0, 0, 0, 0, 0);
    for (;;) {
    }
}
