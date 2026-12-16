/*
 * SPDX-License-Identifier: MIT
 *
 * c906_serialboot.h - Milk-V Duo (CV1800B / Duo 256M SG2002) small-core
 *                     RISC-V C906 @ 700 MHz real-time BootROM serialboot module.
 *
 * Integration point in Milk-V Duo SDK:
 *   freertos/cvitek/task/comm/src/riscv64/comm_main.c
 *
 * Register Map (CV1800B / SG2002):
 *   GPIO0 (XGPIOA): 0x03020000
 *   GPIO1 (XGPIOB): 0x03021000
 *   GPIO2 (XGPIOC): 0x03022000
 *   GPIO3 (XGPIOD): 0x03023000
 *   PWR_GPIO (RTC): 0x05021000  <-- GP4 (bit 19), GP5 (bit 20), GP6 (bit 23), GP7 (bit 22)
 *
 * DesignWare GPIO offsets:
 *   SWPORTA_DR  = 0x000  (Output data register; kept 0 for open-drain pins!)
 *   SWPORTA_DDR = 0x004  (Direction: 1 = drive LOW, 0 = Hi-Z input)
 *   EXT_PORTA   = 0x050  (External pin input sample register)
 */

#ifndef DUO_C906_SERIALBOOT_H
#define DUO_C906_SERIALBOOT_H

#include "../protocol.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* CV1800B / SG2002 Memory-Mapped GPIO Base Addresses */
#define CVI_GPIO0_BASE               0x03020000UL
#define CVI_GPIO1_BASE               0x03021000UL
#define CVI_GPIO2_BASE               0x03022000UL
#define CVI_GPIO3_BASE               0x03023000UL
#define CVI_RTCSYS_GPIO_BASE         0x05021000UL

/* DesignWare APB GPIO Register Offsets */
#define CVI_GPIO_SWPORTA_DR          0x000UL
#define CVI_GPIO_SWPORTA_DDR         0x004UL
#define CVI_GPIO_EXT_PORTA           0x050UL

/* Default Milk-V Duo Shared Hardware Contract Pins (all in PWR_GPIO / RTCSYS_GPIO) */
#define C906_DEFAULT_GPIO_BASE       CVI_RTCSYS_GPIO_BASE
#define C906_DEFAULT_TX_BIT          19U /* GP4 (Pin 6, PWR_GPIO[19]) */
#define C906_DEFAULT_RX_BIT          20U /* GP5 (Pin 7, PWR_GPIO[20]) */
#define C906_DEFAULT_RESET_BIT       23U /* GP6 (Pin 9, PWR_GPIO[23]) */
#define C906_DEFAULT_BUTTON_BIT      22U /* GP7 (Pin 10, PWR_GPIO[22]) */

/* CV1800B / SG2002 Pinmux & Hardware Spinlock Addresses
 * Note: 0x03001090 is live-verified via `duo-pinmux -r GP4` on Milk-V Duo CV1800B
 * (value 2 = UART2_TX, value 3 = GP4 / PWR_GPIO[19]).
 * Hardware spinlocks reside at MAILBOX_REG_BASE (0x01900000) + 0x00C0 = 0x019000C0
 * (8 locks; slot 0 is SPIN_MBOX, so use slot 7 for GPIO).
 */
#define CVI_PINMUX_GP4_REG           0x03001090UL /* Verified GP4 / PWR_SD1_D2 mux register */
#define CVI_PINMUX_GP4_FUNC_UART2_TX 2U
#define CVI_PINMUX_GP4_FUNC_GPIO     3U
#define CVI_HW_SPINLOCK_BASE         0x019000C0UL /* MAILBOX_REG_BASE + 0xC0 */
#define CVI_HW_SPINLOCK_GPIO_ID      7U
#define CVI_HW_SPINLOCK_C906_TAG     0x20U

/* CV1800B / SG2002 RISC-V C906 rdtime clock frequency (25 MHz = 25 ticks/us) */
#define C906_RDTIME_FREQ_HZ          25000000ULL

typedef struct {
    uintptr_t     gpio_base;
    uintptr_t     pinmux_tx_reg;
    uintptr_t     spinlock_base;
    uint32_t      tx_bit;
    uint32_t      reset_bit;
    uint32_t      baud_rate;
    volatile bool carrier_active;
    volatile bool reset_active;
    volatile bool tx_busy;
    bool          initialized;
    uint16_t      rec_expected_len;
    uint16_t      rec_len;
    uint8_t       rec_buf[BROM_MAX_RECORD_SIZE];
} c906_serialboot_ctx_t;

/* Initialize context and force TX + RESET into safe open-drain Hi-Z state. */
void c906_serialboot_init(c906_serialboot_ctx_t *ctx,
                          uintptr_t gpio_base,
                          uint32_t tx_bit,
                          uint32_t reset_bit);

/* Read 64-bit C906 rdtime counter (25 MHz). */
uint64_t c906_rdtime(void);

/* Busy-wait for exact microseconds using C906 rdtime. */
void c906_delay_us(uint32_t us);

/* Open-drain RESET control (never sets SWPORTA_DR bit high). */
void c906_reset_assert_low(c906_serialboot_ctx_t *ctx);
void c906_reset_release_hiz(c906_serialboot_ctx_t *ctx);
void c906_reset_pulse_ms(c906_serialboot_ctx_t *ctx, uint32_t pulse_ms);

/*
 * Transmit one 11-bit 8O1 (odd parity) byte on TX pin using open-drain
 * SWPORTA_DDR switching and exact rdtime fractional-tick bit scheduling
 * (20.833 us/bit at 48000 baud).
 */
void c906_uart_tx_byte_od(c906_serialboot_ctx_t *ctx, uint8_t byte);
void c906_uart_tx_buffer_od(c906_serialboot_ctx_t *ctx, const uint8_t *buf, size_t len);

/* Emit one 4 kHz carrier cycle (6 bit-cells HIGH, 6 bit-cells LOW at 48000 bps). */
void c906_serialboot_carrier_tick(c906_serialboot_ctx_t *ctx);

/* Emit the 2 kHz record preamble (30 cycles of 12 bit-cells LOW, 12 bit-cells HIGH). */
void c906_serialboot_emit_preamble(c906_serialboot_ctx_t *ctx);

/*
 * Dispatch a Milk-V Duo 8-byte mailbox message received from Linux big core.
 * Modifies msg->param with response value and returns 0 on success.
 */
int c906_serialboot_handle_cmdqu(c906_serialboot_ctx_t *ctx, duo_mbox_msg_t *msg);

/* FreeRTOS / bare-metal worker tick or task entry point. */
void c906_serialboot_task_entry(void *arg);

#endif /* DUO_C906_SERIALBOOT_H */
