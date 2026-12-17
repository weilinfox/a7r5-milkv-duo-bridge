/*
 * SPDX-License-Identifier: MIT
 *
 * uart_dw_mmio.h - Direct CV1800B / SG2002 Synopsys DW APB UART MMIO real-time
 *                  TX engine for Sony CXD90057 BootROM serial boot.
 *
 * Linux ttyS2 termios2 `tcdrain()` / `TCSETSW2` sleeps in kernel jiffies
 * (~10 ms on embedded Milk-V Duo), breaking the continuous 4 kHz BootROM
 * carrier and inserting multi-millisecond gaps between the 2 kHz preamble and
 * 48000-baud 8O1 record bytes. Mapping the UART2 hardware registers directly
 * during the BootROM TX window eliminates all jiffy gaps (< 5 us baud
 * transitions via LSR.TEMT polling), handles USR.BUSY under RX break via
 * MCR.LOOP, programs DW_DLF (0xC0) fractional divisors, and avoids RT
 * throttling via TFL-paced sleeps on long bursts.
 */

#ifndef DUO_UART_DW_MMIO_H
#define DUO_UART_DW_MMIO_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DW_CARRIER_BAUD_HZ   40000U /* 40000 8N1 0xF0 = 125.0 us L / 125.0 us H (4.000 kHz) */
#define DW_PREAMBLE_BAUD_HZ  20000U /* 20000 8N1 0xF0 = 250.0 us L / 250.0 us H (2.000 kHz) */

typedef struct {
    int                 mem_fd;
    void               *map_base;
    size_t              map_len;
    volatile uint32_t  *regs;
    uint32_t            phys_base;
    uint32_t            base_baud;
    uint32_t            saved_ier;
    uint32_t            saved_lcr;
    uint32_t            saved_mcr;
    uint32_t            saved_dll;
    uint32_t            saved_dlh;
    uint32_t            saved_dlf;
    uint8_t             dlf_size;
    uint32_t            fifo_depth;
    bool                has_fifo_stat;
    uint32_t            cur_baud;
    bool                cur_odd_parity;
    bool                mode_valid;
    uint32_t            max_switch_us;
    uint32_t            max_sleep_us;
    uint32_t            sleep_probe_us;
    uint32_t            pace_sleeps;
    uint32_t            tx_underflows;
    uint32_t            busy_hits;
    uint32_t            srr_resets;
    uint32_t            brom_baud;
    bool                hires_sleep_ok;
    int                 saved_sched_policy;
    int                 saved_sched_prio;
    bool                sched_changed;
    bool                active;
} duo_dw_uart_t;

/*
 * Validate sysfs iomem_base + uartclk, open /dev/mem (O_CLOEXEC), map the
 * Synopsys DW APB UART matching `dev_path` (/dev/ttyS1..ttyS4; NEVER ttyS0),
 * save UART registers + scheduler policy, and probe DLF width.
 * Returns 0 on success, -1 if unsupported or unavailable (caller falls back
 * to Linux termios2).
 */
int duo_dw_uart_acquire(duo_dw_uart_t *dw, const char *dev_path);

/* Restore saved LCR/divisors/MCR/FCR/IER + scheduler policy and unmap /dev/mem. */
void duo_dw_uart_release(duo_dw_uart_t *dw);

/*
 * Program exact 16550A/DW-APB integer + fractional (DLF) divisor & LCR
 * (0x03=8N1, 0x0B=8O1) after TEMT. Returns immediately without touching DLAB
 * if the requested mode is already active.
 */
int duo_dw_uart_set_mode(duo_dw_uart_t *dw, uint32_t target_baud, bool odd_parity);

/* Wait until TX FIFO and shift register are completely empty (LSR.TEMT). */
int duo_dw_uart_wait_temt(duo_dw_uart_t *dw, uint32_t timeout_ms);

/*
 * Ensure 4 kHz carrier mode is active and top up the TX FIFO (depth detected
 * from DW_CPR, e.g. 32 bytes on CV1800B) to at least `target_level` bytes
 * (clamped to 1..(fifo_depth - 2)) of 0xF0 with zero gap.
 */
int duo_dw_uart_prime_carrier(duo_dw_uart_t *dw, uint32_t target_level);

/*
 * Stream continuous 4.000 kHz carrier (0xF0 @ 40000 baud 8N1) for `duration_ms`.
 * When `leave_primed` is true, keeps up to (fifo_depth - 4) bytes buffered in
 * the TX FIFO upon return so subsequent GPIO RESET toggles never underflow.
 */
int duo_dw_uart_run_carrier_ms(duo_dw_uart_t *dw, uint32_t duration_ms,
                               bool leave_primed,
                               const volatile sig_atomic_t *stop_flag);

/*
 * Emit exact 30-cycle 2.000 kHz preamble (30 x 0xF0 @ 20000 baud 8N1) followed
 * with < 5 us gap by `rec_len` bytes at 48000 baud 8O1.
 */
int duo_dw_uart_tx_record(duo_dw_uart_t *dw, const uint8_t *rec, size_t rec_len,
                          const volatile sig_atomic_t *stop_flag);

#endif /* DUO_UART_DW_MMIO_H */
