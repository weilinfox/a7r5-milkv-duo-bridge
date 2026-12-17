/*
 * SPDX-License-Identifier: MIT
 *
 * uart_dw_mmio.c - Direct CV1800B / SG2002 Synopsys DW APB UART MMIO real-time
 *                  TX driver for zero-gap BootROM carrier + preamble + record TX.
 */

#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "uart_dw_mmio.h"
#include "../protocol.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#ifdef __linux__
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* CV1800B / SG2002 Synopsys DW APB UART registers (reg-shift = 2, 32-bit words) */
#define DW_RBR_THR_DLL   0x00U
#define DW_IER_DLH       0x04U
#define DW_IIR_FCR       0x08U
#define DW_LCR           0x0CU
#define DW_MCR           0x10U
#define DW_LSR           0x14U
#define DW_MSR           0x18U
#define DW_USR           0x7CU
#define DW_TFL           0x80U
#define DW_SRR           0x88U
#define DW_DLF           0xC0U
#define DW_CPR           0xF4U

#define DW_LCR_8N1       0x03U
#define DW_LCR_8O1       0x0BU /* CS8 | PEN | ODD (EPS=0) */
#define DW_LCR_DLAB      0x80U

#define DW_MCR_LOOP      0x10U

#define DW_LSR_DR        0x01U
#define DW_LSR_THRE      0x20U
#define DW_LSR_TEMT      0x40U

#define DW_USR_BUSY      0x01U
#define DW_USR_TFNF      0x02U

#define DW_BASE_BAUD_CV1800B  1562500U /* 25 MHz UART clk / 16 */
#define DW_SAFETY_TIMEOUT_MS  250U

static inline uint32_t dw_r32(const duo_dw_uart_t *dw, uint32_t off)
{
    uint32_t v = dw->regs[off >> 2];
#ifdef __riscv
    __asm__ volatile("fence iorw, iorw" ::: "memory");
#endif
    return v;
}

static inline void dw_w32(duo_dw_uart_t *dw, uint32_t off, uint32_t val)
{
#ifdef __riscv
    __asm__ volatile("fence iorw, iorw" ::: "memory");
#endif
    dw->regs[off >> 2] = val;
#ifdef __riscv
    __asm__ volatile("fence iorw, iorw" ::: "memory");
#endif
}

static uint64_t mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

static void sleep_us(uint32_t us)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(us / 1000000U);
    ts.tv_nsec = (long)((us % 1000000U) * 1000UL);
    (void)nanosleep(&ts, NULL);
}

static int read_sysfs_u64(const char *path, uint64_t *out)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);
    close(fd);
    if (n <= 0) {
        return -1;
    }
    buf[n] = '\0';
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(buf, &end, 0);
    if (errno != 0 || end == buf) {
        return -1;
    }
    *out = (uint64_t)v;
    return 0;
}

static uint32_t cv1800b_uart_phys_for_dev(const char *dev_path, uint32_t *base_baud_out)
{
    if (!dev_path || dev_path[0] == '\0') {
        return 0U;
    }
    char resolved[PATH_MAX];
    const char *p = realpath(dev_path, resolved) ? resolved : dev_path;
    const char *base = strrchr(p, '/');
    base = base ? (base + 1) : p;

    /* NEVER map ttyS0 (console) */
    uint32_t expected = 0U;
    if (strcmp(base, "ttyS1") == 0) expected = 0x04150000U;
    else if (strcmp(base, "ttyS2") == 0) expected = 0x04160000U;
    else if (strcmp(base, "ttyS3") == 0) expected = 0x04170000U;
    else if (strcmp(base, "ttyS4") == 0) expected = 0x041C0000U;
    else return 0U;

    /* Verify kernel sysfs iomem_base matches expected CV1800B/SG2002 UART MMIO */
    char sys_path[256];
    uint64_t iomem_base = 0ULL;
    snprintf(sys_path, sizeof(sys_path), "/sys/class/tty/%s/iomem_base", base);
    if (read_sysfs_u64(sys_path, &iomem_base) < 0 || iomem_base != (uint64_t)expected) {
        return 0U;
    }

    uint32_t base_baud = DW_BASE_BAUD_CV1800B;
    uint64_t uartclk = 0ULL;
    snprintf(sys_path, sizeof(sys_path), "/sys/class/tty/%s/uartclk", base);
    if (read_sysfs_u64(sys_path, &uartclk) == 0 && uartclk >= 1600000ULL && uartclk <= 1000000000ULL) {
        base_baud = (uint32_t)(uartclk / 16ULL);
    }
    if (base_baud_out) {
        *base_baud_out = base_baud;
    }
    return expected;
}

static void dw_drain_rx_and_status(duo_dw_uart_t *dw)
{
    for (int i = 0; i < 64 && (dw_r32(dw, DW_LSR) & DW_LSR_DR) != 0U; i++) {
        (void)dw_r32(dw, DW_RBR_THR_DLL);
    }
    (void)dw_r32(dw, DW_LSR);
    (void)dw_r32(dw, DW_USR);
    (void)dw_r32(dw, DW_IIR_FCR);
}

/*
 * Isolate external RX (`sin`) via MCR.LOOP so RX break/noise (LSR=0x79, USR=0x07)
 * cannot hold USR.BUSY=1 and cause DW_apb_uart to ignore LCR writes.
 * Assumes TX is already idle (TEMT=1), so external `sout` stays cleanly HIGH.
 */
static void dw_idle_enter_loopback(duo_dw_uart_t *dw, uint32_t fcr_restore, uint32_t wait_us)
{
    dw_w32(dw, DW_MCR, dw->saved_mcr | DW_MCR_LOOP);
    dw_w32(dw, DW_IIR_FCR, 0x03U); /* FIFOE | RFR (RX FIFO reset only) */
    dw_w32(dw, DW_SRR, 0x02U);     /* RFR */
    dw_drain_rx_and_status(dw);

    if (wait_us > 0U) {
        uint64_t end = mono_us() + (uint64_t)wait_us;
        while ((dw_r32(dw, DW_USR) & DW_USR_BUSY) != 0U && mono_us() < end) {
            if (dw_r32(dw, DW_LSR) & DW_LSR_DR) {
                (void)dw_r32(dw, DW_RBR_THR_DLL);
            }
        }
    }

    if ((dw_r32(dw, DW_USR) & DW_USR_BUSY) != 0U) {
        /* Hard fallback: reset UART FSM while immediately asserting MCR.LOOP */
        dw_w32(dw, DW_SRR, 0x07U);
        dw_w32(dw, DW_MCR, dw->saved_mcr | DW_MCR_LOOP);
        dw_w32(dw, DW_IIR_FCR, fcr_restore);
        dw_drain_rx_and_status(dw);
        dw->srr_resets++;
    }
}

static int dw_program_lcr_div(duo_dw_uart_t *dw, uint32_t lcr, uint32_t div, uint32_t dlf)
{
    bool loop_set = false;
    uint32_t clean_lcr = lcr & ~DW_LCR_DLAB;
    uint64_t t0 = mono_us();

    for (int attempt = 0; attempt < 8; attempt++) {
        if ((dw_r32(dw, DW_USR) & DW_USR_BUSY) != 0U || attempt > 0) {
            dw->busy_hits++;
            /* Zero extra spin during TX transitions so preamble->byte0 gap stays < 5 us */
            dw_idle_enter_loopback(dw, 0x07U, 0U);
            loop_set = true;
        }

        dw_w32(dw, DW_LCR, clean_lcr | DW_LCR_DLAB);
        if ((dw_r32(dw, DW_LCR) & DW_LCR_DLAB) == 0U) {
            (void)dw_r32(dw, DW_USR);
            continue;
        }

        dw_w32(dw, DW_RBR_THR_DLL, div & 0xFFU);
        dw_w32(dw, DW_IER_DLH, (div >> 8) & 0xFFU);
        if (dw->dlf_size > 0U) {
            dw_w32(dw, DW_DLF, dlf);
        }

        dw_w32(dw, DW_LCR, clean_lcr);
        if ((dw_r32(dw, DW_LCR) & 0xFFU) == clean_lcr) {
            if (loop_set) {
                dw_w32(dw, DW_MCR, dw->saved_mcr & ~DW_MCR_LOOP);
                (void)dw_r32(dw, DW_USR);
            }
            uint32_t dt = (uint32_t)(mono_us() - t0);
            if (dt > dw->max_switch_us) {
                dw->max_switch_us = dt;
            }
            return 0;
        }

        /* Never leave DLAB=1 stuck: force loopback and retry clearing DLAB */
        dw_idle_enter_loopback(dw, 0x07U, 0U);
        loop_set = true;
        dw_w32(dw, DW_LCR, clean_lcr);
    }

    if (loop_set) {
        dw_w32(dw, DW_MCR, dw->saved_mcr & ~DW_MCR_LOOP);
        (void)dw_r32(dw, DW_USR);
    }
    errno = EBUSY;
    return -1;
}

int duo_dw_uart_wait_temt(duo_dw_uart_t *dw, uint32_t timeout_ms)
{
    if (!dw || !dw->active) {
        errno = EINVAL;
        return -1;
    }
    uint64_t deadline = mono_us() + (uint64_t)timeout_ms * 1000ULL;
    while ((dw_r32(dw, DW_LSR) & (DW_LSR_THRE | DW_LSR_TEMT)) != (DW_LSR_THRE | DW_LSR_TEMT)) {
        if (mono_us() >= deadline) {
            errno = ETIMEDOUT;
            return -1;
        }
    }
    return 0;
}

int duo_dw_uart_set_mode(duo_dw_uart_t *dw, uint32_t target_baud, bool odd_parity)
{
    if (!dw || !dw->active || target_baud == 0U) {
        errno = EINVAL;
        return -1;
    }
    if (dw->mode_valid && dw->cur_baud == target_baud && dw->cur_odd_parity == odd_parity) {
        return 0;
    }
    if (duo_dw_uart_wait_temt(dw, DW_SAFETY_TIMEOUT_MS) < 0) {
        return -1;
    }

    uint64_t scaled = (((uint64_t)dw->base_baud << dw->dlf_size) + (uint64_t)(target_baud / 2U)) /
                      (uint64_t)target_baud;
    uint32_t div = (uint32_t)(scaled >> dw->dlf_size);
    uint32_t dlf_mask = (dw->dlf_size > 0U) ? ((1U << dw->dlf_size) - 1U) : 0U;
    uint32_t dlf = (uint32_t)(scaled & (uint64_t)dlf_mask);
    if (div == 0U) {
        div = 1U;
        dlf = 0U;
    }

    uint32_t lcr = odd_parity ? DW_LCR_8O1 : DW_LCR_8N1;
    if (dw_program_lcr_div(dw, lcr, div, dlf) < 0) {
        dw->mode_valid = false;
        return -1;
    }
    dw->cur_baud = target_baud;
    dw->cur_odd_parity = odd_parity;
    dw->mode_valid = true;
    return 0;
}

static int dw_write_bytes_fifo(duo_dw_uart_t *dw, const uint8_t *buf, size_t len,
                               bool allow_pacing_sleep,
                               const volatile sig_atomic_t *stop_flag)
{
    uint32_t pace_thresh = (dw->fifo_depth >= 24U) ? (dw->fifo_depth - 6U) : 0U;

    for (size_t i = 0; i < len; i++) {
        if (stop_flag && *stop_flag) {
            errno = EINTR;
            return -1;
        }
        /*
         * On long record bodies, yield 1.5 ms once the TX FIFO holds
         * >= (fifo_depth - 6) bytes (e.g. >= 26 B = ~6.0 ms on CV1800B's
         * 32-byte FIFO @ 48000 baud) so single-core SCHED_FIFO stays <5% CPU
         * and NEVER trips Linux RT throttling (950 ms cap). Tail tight-spins.
         */
        if (allow_pacing_sleep && dw->hires_sleep_ok && dw->has_fifo_stat &&
            dw->cur_baud <= 115200U && pace_thresh > 0U && (len - i) > 8U) {
            uint32_t tfl = dw_r32(dw, DW_TFL) & 0xFFU;
            if (tfl >= pace_thresh) {
                uint64_t st0 = mono_us();
                sleep_us(1500U);
                uint32_t sdt = (uint32_t)(mono_us() - st0);
                if (sdt > dw->max_sleep_us) {
                    dw->max_sleep_us = sdt;
                }
                dw->pace_sleeps++;
            }
        }
        uint64_t deadline = mono_us() + (uint64_t)DW_SAFETY_TIMEOUT_MS * 1000ULL;
        while ((dw_r32(dw, DW_USR) & DW_USR_TFNF) == 0U &&
               (dw_r32(dw, DW_LSR) & DW_LSR_THRE) == 0U) {
            if (mono_us() >= deadline) {
                errno = ETIMEDOUT;
                return -1;
            }
        }
        if (i > 0U && (dw_r32(dw, DW_LSR) & DW_LSR_TEMT) != 0U) {
            dw->tx_underflows++;
        }
        dw_w32(dw, DW_RBR_THR_DLL, (uint32_t)buf[i]);
    }
    return 0;
}

int duo_dw_uart_acquire(duo_dw_uart_t *dw, const char *dev_path)
{
    if (!dw) {
        errno = EINVAL;
        return -1;
    }
    memset(dw, 0, sizeof(*dw));
    dw->mem_fd = -1;

    uint32_t base_baud = DW_BASE_BAUD_CV1800B;
    uint32_t phys = cv1800b_uart_phys_for_dev(dev_path, &base_baud);
    if (phys == 0U) {
        errno = ENOTSUP;
        return -1;
    }

    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    long page_sz = sysconf(_SC_PAGESIZE);
    if (page_sz <= 0) {
        page_sz = 4096L;
    }
    uint32_t page_base = phys & ~((uint32_t)page_sz - 1U);
    uint32_t page_off = phys - page_base;

    void *map = mmap(NULL, (size_t)page_sz, PROT_READ | PROT_WRITE, MAP_SHARED,
                     fd, (off_t)page_base);
    if (map == MAP_FAILED) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }

    dw->mem_fd = fd;
    dw->map_base = map;
    dw->map_len = (size_t)page_sz;
    dw->regs = (volatile uint32_t *)((uint8_t *)map + page_off);
    dw->phys_base = phys;
    dw->base_baud = base_baud;
    dw->active = true;

    (void)duo_dw_uart_wait_temt(dw, DW_SAFETY_TIMEOUT_MS);
    dw->saved_mcr = dw_r32(dw, DW_MCR) & ~DW_MCR_LOOP;

    /*
     * Snapshot LCR/DLF and quiesce Linux IRQ 18 (IER=0) BEFORE entering
     * loopback or touching RBR/FCR/SRR, preventing both IRQ-vs-RBR race
     * and SRR reset wiping saved registers.
     */
    uint32_t orig_lcr = dw_r32(dw, DW_LCR);
    bool had_dlab = ((orig_lcr & DW_LCR_DLAB) != 0U);
    dw->saved_lcr = ((orig_lcr & ~DW_LCR_DLAB) != 0U) ? (orig_lcr & ~DW_LCR_DLAB) : DW_LCR_8N1;
    dw->saved_dlf = dw_r32(dw, DW_DLF);
    if (!had_dlab) {
        dw->saved_ier = dw_r32(dw, DW_IER_DLH);
        dw_w32(dw, DW_IER_DLH, 0U);
    }

    /* Wait up to 1.5 ms under MCR.LOOP so any in-flight RX char finishes cleanly */
    dw_idle_enter_loopback(dw, 0x07U, 1500U);

    if (had_dlab) {
        dw_w32(dw, DW_LCR, dw->saved_lcr);
        dw->saved_ier = dw_r32(dw, DW_IER_DLH);
        dw_w32(dw, DW_IER_DLH, 0U);
    }

    /* Snapshot DLL/DLH and probe DLF bit width identically to 8250_dw */
    dw_w32(dw, DW_LCR, dw->saved_lcr | DW_LCR_DLAB);
    if ((dw_r32(dw, DW_LCR) & DW_LCR_DLAB) != 0U) {
        dw->saved_dll = dw_r32(dw, DW_RBR_THR_DLL) & 0xFFU;
        dw->saved_dlh = dw_r32(dw, DW_IER_DLH) & 0xFFU;
        if ((dw->saved_dll | dw->saved_dlh) == 0U) {
            uint32_t fallback_div = (dw->base_baud + 57600U) / 115200U;
            if (fallback_div == 0U) {
                fallback_div = 1U;
            }
            dw->saved_dll = fallback_div & 0xFFU;
            dw->saved_dlh = (fallback_div >> 8) & 0xFFU;
        }
        dw_w32(dw, DW_DLF, ~0U);
        uint32_t dlf_mask = dw_r32(dw, DW_DLF);
        dw_w32(dw, DW_DLF, dw->saved_dlf);
        uint8_t bits = 0U;
        while ((dlf_mask & 1U) != 0U && bits < 8U) {
            bits++;
            dlf_mask >>= 1;
        }
        dw->dlf_size = bits;
        dw_w32(dw, DW_LCR, dw->saved_lcr);
    }

    /* Probe Synopsys DW_apb_uart CPR (0xF4) for actual hardware FIFO depth & TFL */
    {
        uint32_t cpr = dw_r32(dw, DW_CPR);
        uint32_t fifo_mode = (cpr >> 16) & 0xFFU;
        dw->fifo_depth = (fifo_mode > 0U && fifo_mode <= 16U) ? (fifo_mode * 16U) : 16U;
        dw->has_fifo_stat = (((cpr >> 10) & 1U) != 0U);
    }

    dw_w32(dw, DW_IIR_FCR, 0x07U);
    dw_w32(dw, DW_MCR, dw->saved_mcr);
    dw_drain_rx_and_status(dw);

    /*
     * Probe actual nanosleep(1 ms) granularity BEFORE enabling SCHED_FIFO or
     * TFL pacing sleeps. On coarse-tick kernels (HZ=100 without high-res timers),
     * nanosleep(1.5 ms) can sleep 10-20 ms and underflow a 32-byte TX FIFO (~7.3 ms).
     * Only enable SCHED_FIFO + pacing sleeps when 1 ms sleep completes in <= 3 ms.
     */
    {
        uint64_t pt0 = mono_us();
        sleep_us(1000U);
        dw->sleep_probe_us = (uint32_t)(mono_us() - pt0);
        dw->hires_sleep_ok = (dw->sleep_probe_us <= 3000U);
    }

    if (dw->hires_sleep_ok) {
        int orig_pol = 0;
        struct sched_param orig_sp;
        memset(&orig_sp, 0, sizeof(orig_sp));
        if (pthread_getschedparam(pthread_self(), &orig_pol, &orig_sp) == 0) {
            struct sched_param rt_sp;
            memset(&rt_sp, 0, sizeof(rt_sp));
            rt_sp.sched_priority = 50;
            if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &rt_sp) == 0) {
                dw->saved_sched_policy = orig_pol;
                dw->saved_sched_prio = orig_sp.sched_priority;
                dw->sched_changed = true;
            }
        }
    }

    return 0;
}

void duo_dw_uart_release(duo_dw_uart_t *dw)
{
    if (!dw) {
        return;
    }
    if (dw->active && dw->regs) {
        (void)duo_dw_uart_wait_temt(dw, DW_SAFETY_TIMEOUT_MS);
        uint32_t div = (dw->saved_dlh << 8) | (dw->saved_dll & 0xFFU);
        if (div == 0U) {
            div = 1U;
        }
        (void)dw_program_lcr_div(dw, dw->saved_lcr, div, dw->saved_dlf);
        dw_w32(dw, DW_IIR_FCR, 0x87U);
        dw_w32(dw, DW_MCR, dw->saved_mcr);
        dw_drain_rx_and_status(dw);
        (void)dw_r32(dw, DW_MSR);
        dw_w32(dw, DW_IER_DLH, dw->saved_ier);
    }
    if (dw->sched_changed) {
        struct sched_param sp;
        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = dw->saved_sched_prio;
        (void)pthread_setschedparam(pthread_self(), dw->saved_sched_policy, &sp);
        dw->sched_changed = false;
    }
    if (dw->map_base) {
        (void)munmap(dw->map_base, dw->map_len);
        dw->map_base = NULL;
        dw->map_len = 0U;
        dw->regs = NULL;
    }
    if (dw->mem_fd >= 0) {
        close(dw->mem_fd);
        dw->mem_fd = -1;
    }
    dw->mode_valid = false;
    dw->active = false;
}

int duo_dw_uart_prime_carrier(duo_dw_uart_t *dw, uint32_t target_level)
{
    if (!dw || !dw->active) {
        errno = EINVAL;
        return -1;
    }
    if (duo_dw_uart_set_mode(dw, DW_CARRIER_BAUD_HZ, false) < 0) {
        return -1;
    }
    if (target_level == 0U) {
        return 0;
    }
    uint32_t max_level = (dw->fifo_depth > 2U) ? (dw->fifo_depth - 2U) : 14U;
    if (target_level > max_level) {
        target_level = max_level;
    }
    uint32_t tfl = dw->has_fifo_stat ? (dw_r32(dw, DW_TFL) & 0xFFU) : 0U;
    while (tfl < target_level && (dw_r32(dw, DW_USR) & DW_USR_TFNF) != 0U) {
        dw_w32(dw, DW_RBR_THR_DLL, BROM_CARRIER_BYTE);
        tfl++;
    }
    return 0;
}

int duo_dw_uart_run_carrier_ms(duo_dw_uart_t *dw, uint32_t duration_ms,
                               bool leave_primed,
                               const volatile sig_atomic_t *stop_flag)
{
    if (!dw || !dw->active) {
        errno = EINVAL;
        return -1;
    }
    if (duo_dw_uart_set_mode(dw, DW_CARRIER_BAUD_HZ, false) < 0) {
        return -1;
    }
    if (duration_ms == 0U) {
        return leave_primed ? duo_dw_uart_prime_carrier(dw, 24U) : 0;
    }

    uint32_t bulk_target = (dw->fifo_depth > 4U) ? (dw->fifo_depth - 4U) : 12U;
    uint64_t end_us = mono_us() + (uint64_t)duration_ms * 1000ULL;
    for (;;) {
        if (stop_flag && *stop_flag) {
            errno = EINTR;
            return -1;
        }
        uint64_t now = mono_us();
        if (now >= end_us) {
            break;
        }
        uint64_t rem_us = end_us - now;
        if (dw->hires_sleep_ok && rem_us > 8000ULL) {
            /* Buffer ~7 ms (28 B on 32 B FIFO) & sleep 1.5 ms (<10% CPU, zero RT throttle) */
            (void)duo_dw_uart_prime_carrier(dw, bulk_target);
            uint64_t st0 = mono_us();
            sleep_us(1500U);
            uint32_t sdt = (uint32_t)(mono_us() - st0);
            if (sdt > dw->max_sleep_us) {
                dw->max_sleep_us = sdt;
            }
            dw->pace_sleeps++;
        } else {
            /* Final 8 ms (or coarse-tick kernel): tight poll without underflow */
            uint32_t target = leave_primed ? 20U : 2U;
            (void)duo_dw_uart_prime_carrier(dw, target);
        }
    }
    if (leave_primed) {
        (void)duo_dw_uart_prime_carrier(dw, 20U);
    }
    return 0;
}

int duo_dw_uart_tx_record(duo_dw_uart_t *dw, const uint8_t *rec, size_t rec_len,
                          const volatile sig_atomic_t *stop_flag)
{
    if (!dw || !dw->active || !rec || rec_len == 0U) {
        errno = EINVAL;
        return -1;
    }

    uint8_t preamble[BROM_PREAMBLE_BYTES];
    memset(preamble, BROM_PREAMBLE_BYTE, sizeof(preamble));

    /* 1. Exact 30-cycle 2.000 kHz preamble (30 B = 15 ms @ 20000 baud) */
    if (duo_dw_uart_set_mode(dw, DW_PREAMBLE_BAUD_HZ, false) < 0) {
        return -1;
    }
    if (dw_write_bytes_fifo(dw, preamble, sizeof(preamble), false, stop_flag) < 0) {
        return -1;
    }
    /* Pace-sleep through bulk of 15 ms preamble (leave last >=10 B = 5 ms for tight TEMT poll) */
    if (dw->hires_sleep_ok && dw->has_fifo_stat) {
        while ((dw_r32(dw, DW_TFL) & 0xFFU) > 10U) {
            if (stop_flag && *stop_flag) {
                errno = EINTR;
                return -1;
            }
            uint64_t st0 = mono_us();
            sleep_us(1500U);
            uint32_t sdt = (uint32_t)(mono_us() - st0);
            if (sdt > dw->max_sleep_us) {
                dw->max_sleep_us = sdt;
            }
            dw->pace_sleeps++;
        }
    }

    /* 2. Switch at TEMT (< 3 us) to BootROM 8O1 baud and stream record */
    uint32_t data_baud = (dw->brom_baud > 0U) ? dw->brom_baud : BROM_BAUD_RATE;
    if (duo_dw_uart_set_mode(dw, data_baud, true) < 0) {
        return -1;
    }
    if (dw_write_bytes_fifo(dw, rec, rec_len, rec_len > 16U, stop_flag) < 0) {
        return -1;
    }
    return duo_dw_uart_wait_temt(dw, DW_SAFETY_TIMEOUT_MS);
}

#else

int duo_dw_uart_acquire(duo_dw_uart_t *dw, const char *dev_path)
{
    (void)dev_path;
    if (dw) {
        memset(dw, 0, sizeof(*dw));
        dw->mem_fd = -1;
    }
    errno = ENOTSUP;
    return -1;
}

void duo_dw_uart_release(duo_dw_uart_t *dw)
{
    if (dw) {
        dw->active = false;
    }
}

int duo_dw_uart_set_mode(duo_dw_uart_t *dw, uint32_t target_baud, bool odd_parity)
{
    (void)dw; (void)target_baud; (void)odd_parity;
    errno = ENOTSUP;
    return -1;
}

int duo_dw_uart_wait_temt(duo_dw_uart_t *dw, uint32_t timeout_ms)
{
    (void)dw; (void)timeout_ms;
    errno = ENOTSUP;
    return -1;
}

int duo_dw_uart_prime_carrier(duo_dw_uart_t *dw, uint32_t target_level)
{
    (void)dw; (void)target_level;
    errno = ENOTSUP;
    return -1;
}

int duo_dw_uart_run_carrier_ms(duo_dw_uart_t *dw, uint32_t duration_ms,
                               bool leave_primed,
                               const volatile sig_atomic_t *stop_flag)
{
    (void)dw; (void)duration_ms; (void)leave_primed; (void)stop_flag;
    errno = ENOTSUP;
    return -1;
}

int duo_dw_uart_tx_record(duo_dw_uart_t *dw, const uint8_t *rec, size_t rec_len,
                          const volatile sig_atomic_t *stop_flag)
{
    (void)dw; (void)rec; (void)rec_len; (void)stop_flag;
    errno = ENOTSUP;
    return -1;
}

#endif
