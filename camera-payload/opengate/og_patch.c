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

#define LIBMPR_PRE_FNV1A 0x2119CA4Eu

/*
 * Compact contiguous-run patch table for /usr/lib/libmpr.so (40 words -> 23 runs):
 *   { (cnt << 24) | off, repl[0..cnt-1] }, 0u-terminated;
 *   pre-image verified across all 40 original words via 32-bit FNV-1a before
 *   modifying any byte. VPC[0] (8-bit 4K) is unified with 10-bit 4K (3072x2048).
 */
static const uint32_t g_libmpr_runs[] = {
    0x0310D054u, 0x7130003Fu, 0x540007A0u, 0x17FFFFEAu, /* XavcsMovieReader 4K */
    0x0110D088u, 0x14000013u,
    0x0410D0D4u, 0x52830000u, 0x6B00003Fu, 0x54FFFE00u, 0x17FFFFECu, /* 8K */
    0x012222A8u, 0x52830000u, /* ConvertSizeToResolutionEnum */
    0x032222B0u, 0x52820000u, 0x7A402020u, 0x1A9F37E0u,
    0x022225F0u, 0x7120001Fu, 0x54000422u, /* GetLevelIdc AVC */
    0x0122274Cu, 0x7120001Fu,              /* GetLevelIdc HEVC 4K */
    0x01222754u, 0x52820002u,              /* GetLevelIdc HEVC 8K */
    0x02222A34u, 0x52810006u, 0x52818007u, /* ConvWriterParam VPC[0/2/9] */
    0x02222A64u, 0x52820006u, 0x52830007u, /* ConvWriterParam VPC[4/13] */
    0x02222A80u, 0x52810006u, 0x52818007u, /* ConvWriterParam VPC[5/7] */
    0x01223FDCu, 0x14000024u,              /* BuildVideoStsd */
    0x0122562Cu, 0x7130007Fu,              /* GetVprfProfile avc1 */
    0x02225A14u, 0x7130001Fu, 0x540009E0u, /* GetVprfProfile hvc1 */
    0x06225A20u, 0x7130001Fu, 0x54000420u, 0x52830003u, 0x6B03001Fu, 0x54000780u, 0x17FFFEE4u,
    0x01225A68u, 0x54FFFDC1u,
    0x01225BF8u, 0x14000010u,              /* GetVprfSar */
    0x012D165Cu, 0x08000C00u,              /* VPC[0] XAVC S 4K 4:2:0 8-bit */
    0x012D168Cu, 0x08000C00u,              /* VPC[2] XAVC S 4K 4:2:2 10-bit */
    0x012D16BCu, 0x10001800u,              /* VPC[4] XAVC HS 8K 4:2:0 10-bit */
    0x012D16D4u, 0x08000C00u,              /* VPC[5] XAVC HS 4K 4:2:0 10-bit */
    0x012D1704u, 0x08000C00u,              /* VPC[7] XAVC HS 4K 4:2:2 10-bit */
    0x012D1734u, 0x08000C00u,              /* VPC[9] XAVC S-I 4K 4:2:2 10-bit */
    0u,
};

__attribute__((section(".text.entry"), noreturn))
void _start(void)
{
    int rc_mp = 0;
    long fd = copy_file("/usr/lib/libmpr.so", "/tmp_wbshd/libmpr.so", 0755);
    if (fd < 0) {
        rc_mp = 1;
    } else {
        for (int pass = 0; pass < 2 && rc_mp == 0; pass++) {
            const uint32_t *p = g_libmpr_runs;
            uint32_t fnv = 0x811C9DC5u;
            while (*p != 0u) {
                uint32_t hdr = *p++;
                uint32_t cnt = hdr >> 24;
                uint32_t off = hdr & 0x00FFFFFFu;
                for (uint32_t i = 0u; i < cnt; i++, off += 4u) {
                    uint32_t repl = *p++;
                    if (pass == 0) {
                        uint32_t cur = 0u;
                        if (sc(SYS_pread64, fd, (long)&cur, 4L, (long)off, 0) != 4L) {
                            rc_mp = 2;
                            break;
                        }
                        for (uint32_t b = 0u; b < 4u; b++) {
                            fnv = (fnv ^ ((cur >> (b * 8u)) & 0xFFu)) * 0x01000193u;
                        }
                    } else if (sc(SYS_pwrite64, fd, (long)&repl, 4L, (long)off, 0) != 4L) {
                        rc_mp = 2;
                        break;
                    }
                }
                if (rc_mp != 0) {
                    break;
                }
            }
            if (pass == 0 && fnv != LIBMPR_PRE_FNV1A) {
                rc_mp = 2;
            }
        }
        (void)sc(SYS_close, fd, 0, 0, 0, 0);
        if (rc_mp == 0 &&
            sc(SYS_mount, (long)"/tmp_wbshd/libmpr.so", (long)"/usr/lib/libmpr.so", 0, MS_BIND, 0) != 0) {
            rc_mp = 3;
        }
    }

    char msg[10] = "[og] m=0\n";
    msg[7] = (char)('0' + rc_mp);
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
