/*
 * SPDX-License-Identifier: MIT
 *
 * c906_serialboot.c - Milk-V Duo CV1800B / SG2002 RISC-V C906 @ 700 MHz
 *                     real-time BootROM carrier & 48000-baud 8O1 TX engine.
 *
 * Electrical Safety (Software Open-Drain on CV1800B SWPORTA_DR / SWPORTA_DDR):
 *   - SWPORTA_DR bit for TX and RESET is ALWAYS cleared to 0.
 *   - Logic LOW  (dominant):  SWPORTA_DDR |=  (1 << bit)  [output driving 0V]
 *   - Logic HIGH (recessive): SWPORTA_DDR &= ~(1 << bit)  [Hi-Z input, pulled to 1.8V]
 *
 * Timing Accuracy:
 *   - C906 `rdtime` ticks at 25,000,000 Hz (40 ns resolution).
 *   - At 48000 baud, 1 bit = 20.8333 us = 520.8333 ticks.
 *   - Every bit edge is scheduled from the frame's start `t0` using rounded
 *     integer division `(bit_index * 25000000ULL + baud / 2) / baud`, keeping
 *     edge jitter below +-40 ns (<0.2% of a 48000 baud bit cell).
 */

#include "c906_serialboot.h"

#ifdef FREERTOS_BUILD
#include "FreeRTOS.h"
#include "task.h"
#endif

/* ============================================================================
 * Low-Level MMIO & C906 rdtime Helpers
 * ============================================================================ */

static inline volatile uint32_t *gpio_reg(uintptr_t base, uintptr_t offset)
{
    return (volatile uint32_t *)(base + offset);
}

static inline void hw_spinlock_acquire(uintptr_t spinlock_base, uint32_t lock_id)
{
#if defined(__riscv) && !defined(__linux__)
    if (spinlock_base == 0U || lock_id >= 8U) {
        return;
    }
    volatile uint32_t *reg = (volatile uint32_t *)(spinlock_base + (uintptr_t)lock_id * 4U);
    /* Cvitek hardware spinlock: write non-zero owner tag and read back to confirm ownership */
    for (;;) {
        *reg = CVI_HW_SPINLOCK_C906_TAG;
        if ((*reg & 0xFFU) == CVI_HW_SPINLOCK_C906_TAG) {
            break;
        }
    }
#else
    (void)spinlock_base;
    (void)lock_id;
#endif
}

static inline void hw_spinlock_release(uintptr_t spinlock_base, uint32_t lock_id)
{
#if defined(__riscv) && !defined(__linux__)
    if (spinlock_base == 0U || lock_id >= 8U) {
        return;
    }
    volatile uint32_t *reg = (volatile uint32_t *)(spinlock_base + (uintptr_t)lock_id * 4U);
    /* Cvitek hardware spinlock: writing the owner tag back releases the lock */
    *reg = CVI_HW_SPINLOCK_C906_TAG;
#else
    (void)spinlock_base;
    (void)lock_id;
#endif
}

static inline void dcache_invalidate_range(uintptr_t addr, size_t len)
{
#if defined(__riscv) && !defined(__linux__)
    if (len == 0U) {
        return;
    }
    /* T-Head C906 64-byte cache line invalidation (explicitly bind rs1 = a0) */
    uintptr_t p = addr & ~(uintptr_t)63U;
    size_t lines = ((size_t)(addr - p) + len + 63U) / 64U;
    for (size_t i = 0; i < lines; i++, p += 64U) {
        register uintptr_t a0 __asm__("a0") = p;
        __asm__ volatile(".long 0x02a5000b" :: "r"(a0) : "memory"); /* th.dcache.ipa a0 */
    }
    __asm__ volatile(".long 0x0190000b\n\tfence iorw, iorw" ::: "memory"); /* th.sync.s */
#else
    (void)addr;
    (void)len;
#endif
}

static inline void dcache_clean_range(uintptr_t addr, size_t len)
{
#if defined(__riscv) && !defined(__linux__)
    if (len == 0U) {
        return;
    }
    /* T-Head C906 64-byte cache line clean back to DRAM (explicitly bind rs1 = a0) */
    uintptr_t p = addr & ~(uintptr_t)63U;
    size_t lines = ((size_t)(addr - p) + len + 63U) / 64U;
    for (size_t i = 0; i < lines; i++, p += 64U) {
        register uintptr_t a0 __asm__("a0") = p;
        __asm__ volatile(".long 0x0295000b" :: "r"(a0) : "memory"); /* th.dcache.cpa a0 */
    }
    __asm__ volatile(".long 0x0190000b\n\tfence iorw, iorw" ::: "memory"); /* th.sync.s */
#else
    (void)addr;
    (void)len;
#endif
}

static inline void c906_set_tx_pinmux(c906_serialboot_ctx_t *ctx, bool gpio_mode)
{
#if defined(__riscv) && !defined(__linux__)
    if (!ctx || ctx->pinmux_tx_reg == 0U) {
        return;
    }
    volatile uint32_t *mux = (volatile uint32_t *)ctx->pinmux_tx_reg;
    *mux = gpio_mode ? CVI_PINMUX_GP4_FUNC_GPIO : CVI_PINMUX_GP4_FUNC_UART2_TX;
#else
    (void)ctx;
    (void)gpio_mode;
#endif
}

/*
 * Strictly open-drain GPIO helper (guarded by CV1800B hardware spinlock on RISC-V):
 *   drive_low == true  -> DR bit = 0, DDR bit = 1 (sinks to GND)
 *   drive_low == false -> DDR bit = 0 (Hi-Z input; DR bit remains 0)
 */
static inline void gpio_od_set_locked(uintptr_t base, uintptr_t spinlock_base,
                                      uint32_t bit, bool drive_low)
{
    if (base == 0U || bit >= 32U) {
        return;
    }
    uint32_t mask = (1U << bit);
    volatile uint32_t *dr  = gpio_reg(base, CVI_GPIO_SWPORTA_DR);
    volatile uint32_t *ddr = gpio_reg(base, CVI_GPIO_SWPORTA_DDR);

    hw_spinlock_acquire(spinlock_base, CVI_HW_SPINLOCK_GPIO_ID);
    /* Guarantee DR output latch is 0 before ever enabling output driver */
    *dr &= ~mask;

    if (drive_low) {
        *ddr |= mask;
    } else {
        *ddr &= ~mask;
    }
    hw_spinlock_release(spinlock_base, CVI_HW_SPINLOCK_GPIO_ID);
}

static inline void gpio_od_set(uintptr_t base, uint32_t bit, bool drive_low)
{
    gpio_od_set_locked(base, (base == CVI_RTCSYS_GPIO_BASE) ? CVI_HW_SPINLOCK_BASE : 0U,
                       bit, drive_low);
}

uint64_t c906_rdtime(void)
{
#if defined(__riscv)
    uint64_t ticks = 0;
    __asm__ volatile("rdtime %0" : "=r"(ticks));
    return ticks;
#else
    /* Host syntax-check / unit-test fallback counter */
    static uint64_t mock_ticks = 0;
    mock_ticks += 521ULL;
    return mock_ticks;
#endif
}

static inline void wait_until_tick(uint64_t target_tick)
{
    while ((int64_t)(c906_rdtime() - target_tick) < 0) {
        /* Tight spin on C906 core for sub-microsecond accuracy */
    }
}

void c906_delay_us(uint32_t us)
{
    uint64_t start = c906_rdtime();
    uint64_t delta = ((uint64_t)us * (C906_RDTIME_FREQ_HZ / 1000000ULL));
    wait_until_tick(start + delta);
}

/* ============================================================================
 * Initialization & Open-Drain RESET Control
 * ============================================================================ */

void c906_serialboot_init(c906_serialboot_ctx_t *ctx,
                          uintptr_t gpio_base,
                          uint32_t tx_bit,
                          uint32_t reset_bit)
{
    if (!ctx) {
        return;
    }
    bool is_real_rtcsys = (gpio_base == CVI_RTCSYS_GPIO_BASE);
    ctx->gpio_base        = gpio_base;
    ctx->pinmux_tx_reg    = (is_real_rtcsys && tx_bit == C906_DEFAULT_TX_BIT) ? CVI_PINMUX_GP4_REG : 0U;
    ctx->spinlock_base    = is_real_rtcsys ? CVI_HW_SPINLOCK_BASE : 0U;
    ctx->tx_bit           = tx_bit;
    ctx->reset_bit        = reset_bit;
    ctx->baud_rate        = BROM_BAUD_RATE;
    ctx->carrier_active   = false;
    ctx->reset_active     = false;
    ctx->tx_busy          = false;
    ctx->initialized      = true;
    ctx->rec_expected_len = 0U;
    ctx->rec_len          = 0U;

    /* Put both TX (idle mark = high/Hi-Z) and RESET (inactive = Hi-Z) in Hi-Z */
    gpio_od_set(ctx->gpio_base, ctx->tx_bit, false);
    gpio_od_set(ctx->gpio_base, ctx->reset_bit, false);
}

void c906_reset_assert_low(c906_serialboot_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) {
        return;
    }
    gpio_od_set(ctx->gpio_base, ctx->reset_bit, true);
    ctx->reset_active = true;
}

void c906_reset_release_hiz(c906_serialboot_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) {
        return;
    }
    gpio_od_set(ctx->gpio_base, ctx->reset_bit, false);
    ctx->reset_active = false;
}

void c906_reset_pulse_ms(c906_serialboot_ctx_t *ctx, uint32_t pulse_ms)
{
    if (!ctx || !ctx->initialized) {
        return;
    }
    if (pulse_ms == 0U) {
        pulse_ms = BROM_DEFAULT_RESET_MS;
    }
    c906_reset_assert_low(ctx);
    for (uint32_t ms = 0; ms < pulse_ms; ms++) {
        /* If carrier was enabled before reset, keep carrier alive during reset pulse */
        if (ctx->carrier_active) {
            uint64_t end_ms = c906_rdtime() + (C906_RDTIME_FREQ_HZ / 1000ULL);
            while ((int64_t)(c906_rdtime() - end_ms) < 0) {
                c906_serialboot_carrier_tick(ctx);
            }
        } else {
            c906_delay_us(1000U);
        }
    }
    c906_reset_release_hiz(ctx);
}

/* ============================================================================
 * Cycle-Accurate 48000-Baud Open-Drain UART TX (11-bit 8O1 Odd Parity, LSB First)
 * ============================================================================ */

static inline uint64_t bit_deadline(uint64_t t0, uint32_t bit_index, uint32_t baud)
{
    return t0 + (((uint64_t)bit_index * C906_RDTIME_FREQ_HZ + (uint64_t)(baud / 2U)) /
                 (uint64_t)baud);
}

void c906_uart_tx_byte_od(c906_serialboot_ctx_t *ctx, uint8_t byte)
{
    if (!ctx || !ctx->initialized || ctx->baud_rate == 0U) {
        return;
    }

    uint32_t baud = ctx->baud_rate;

#ifdef FREERTOS_BUILD
    taskENTER_CRITICAL();
#endif

    uint64_t t0 = c906_rdtime();

    /* Bit 0: Start bit (logic 0 = drive LOW) */
    gpio_od_set(ctx->gpio_base, ctx->tx_bit, true);
    wait_until_tick(bit_deadline(t0, 1U, baud));

    /* Bits 1..8: 8 data bits, LSB first, computing XOR for odd parity */
    uint32_t parity_xor = 0U;
    for (uint32_t i = 0; i < 8U; i++) {
        uint32_t bit = ((uint32_t)byte >> i) & 0x01U;
        parity_xor ^= bit;
        gpio_od_set(ctx->gpio_base, ctx->tx_bit, bit == 0U);
        wait_until_tick(bit_deadline(t0, i + 2U, baud));
    }

    /* Bit 9: Odd parity bit (total 1-bits across 8 data + parity is odd) */
    uint32_t parity_bit = parity_xor ? 0U : 1U;
    gpio_od_set(ctx->gpio_base, ctx->tx_bit, parity_bit == 0U);
    wait_until_tick(bit_deadline(t0, 10U, baud));

    /* Bit 10: Stop bit (logic 1 = release Hi-Z) */
    gpio_od_set(ctx->gpio_base, ctx->tx_bit, false);
    wait_until_tick(bit_deadline(t0, 11U, baud));

#ifdef FREERTOS_BUILD
    taskEXIT_CRITICAL();
#endif
}

void c906_serialboot_carrier_tick(c906_serialboot_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized || !ctx->carrier_active || ctx->tx_busy || ctx->baud_rate == 0U) {
        return;
    }
#ifdef FREERTOS_BUILD
    taskENTER_CRITICAL();
    if (!ctx->carrier_active || ctx->tx_busy) {
        taskEXIT_CRITICAL();
        return;
    }
#endif
    /* 4 kHz square wave at 48000 bps: 6 bit-cells HIGH (Hi-Z), 6 bit-cells LOW */
    uint64_t t0 = c906_rdtime();
    gpio_od_set(ctx->gpio_base, ctx->tx_bit, false);
    wait_until_tick(bit_deadline(t0, 6U, ctx->baud_rate));
    gpio_od_set(ctx->gpio_base, ctx->tx_bit, true);
    wait_until_tick(bit_deadline(t0, 12U, ctx->baud_rate));
#ifdef FREERTOS_BUILD
    taskEXIT_CRITICAL();
#endif
}

void c906_serialboot_emit_preamble(c906_serialboot_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized || ctx->baud_rate == 0U) {
        return;
    }
#ifdef FREERTOS_BUILD
    taskENTER_CRITICAL();
#endif
    /* 30 cycles of 2 kHz square wave: 12 bit-cells LOW, 12 bit-cells HIGH */
    for (uint32_t cycle = 0; cycle < 30U; cycle++) {
        uint64_t t0 = c906_rdtime();
        gpio_od_set(ctx->gpio_base, ctx->tx_bit, true);
        wait_until_tick(bit_deadline(t0, 12U, ctx->baud_rate));
        gpio_od_set(ctx->gpio_base, ctx->tx_bit, false);
        wait_until_tick(bit_deadline(t0, 24U, ctx->baud_rate));
    }
#ifdef FREERTOS_BUILD
    taskEXIT_CRITICAL();
#endif
}

void c906_uart_tx_buffer_od(c906_serialboot_ctx_t *ctx, const uint8_t *buf, size_t len)
{
    if (!ctx || !ctx->initialized || (!buf && len > 0U)) {
        return;
    }
    ctx->tx_busy = true;
    for (size_t i = 0; i < len; i++) {
        c906_uart_tx_byte_od(ctx, buf[i]);
    }
    ctx->tx_busy = false;
}

/* ============================================================================
 * Clean-Room 8-Byte Milk-V Duo Mailbox Handler
 * ============================================================================ */

int c906_serialboot_handle_cmdqu(c906_serialboot_ctx_t *ctx, duo_mbox_msg_t *msg)
{
    if (!ctx || !ctx->initialized || !msg) {
        return -1;
    }

    uint8_t cmd_id = (uint8_t)(msg->cmd_and_flags & DUO_MBOX_CMD_MASK);
    switch ((duo_sb_mailbox_cmd_t)cmd_id) {
    case DUO_SB_CMD_PING:
        msg->param = DUO_SB_MAGIC_ACK;
        return 0;

    case DUO_SB_CMD_RESET_PULSE:
        c906_reset_pulse_ms(ctx, msg->param);
        msg->param = 0U;
        return 0;

    case DUO_SB_CMD_CARRIER_SET: {
        bool enable = (msg->param & 0x01U) != 0U;
        uint32_t baud_div100 = (msg->param >> 16) & 0xFFFFU;
        if (baud_div100 > 0U) {
            ctx->baud_rate = baud_div100 * 100U;
        } else if (enable && ctx->baud_rate == 0U) {
            ctx->baud_rate = BROM_BAUD_RATE;
        }
        if (enable) {
            /* Route GP4 to PWR_GPIO[19] so C906 open-drain bit-banging reaches Pin 6 */
            c906_set_tx_pinmux(ctx, true);
            ctx->carrier_active = true;
        } else {
            ctx->carrier_active = false;
            /* Ensure TX line returns to idle Hi-Z immediately */
            gpio_od_set(ctx->gpio_base, ctx->tx_bit, false);
        }
        msg->param = 0U;
        return 0;
    }

    case DUO_SB_CMD_TX_INLINE: {
        uint8_t bytes[3];
        uint8_t count = duo_sb_unpack_inline3(msg->param, bytes);
        if (count == 0U || count > 3U) {
            msg->param = 1U;
            return -1;
        }
        c906_set_tx_pinmux(ctx, true);
        c906_uart_tx_buffer_od(ctx, bytes, count);
        msg->param = 0U;
        return 0;
    }

    case DUO_SB_CMD_RECORD_BEGIN: {
        if (msg->param == 0U || msg->param > BROM_MAX_RECORD_SIZE) {
            ctx->rec_expected_len = 0U;
            ctx->rec_len = 0U;
            msg->param = 1U;
            return -1;
        }
        ctx->rec_expected_len = (uint16_t)msg->param;
        ctx->rec_len = 0U;
        msg->param = 0U;
        return 0;
    }

    case DUO_SB_CMD_RECORD_DATA: {
        uint8_t bytes[3];
        uint8_t count = duo_sb_unpack_inline3(msg->param, bytes);
        if (count == 0U || count > 3U ||
            (size_t)ctx->rec_len + count > (size_t)ctx->rec_expected_len ||
            (size_t)ctx->rec_len + count > BROM_MAX_RECORD_SIZE) {
            msg->param = 1U;
            return -1;
        }
        for (uint8_t i = 0; i < count; i++) {
            ctx->rec_buf[ctx->rec_len++] = bytes[i];
        }
        msg->param = 0U;
        return 0;
    }

    case DUO_SB_CMD_RECORD_COMMIT: {
        if (ctx->rec_expected_len == 0U || ctx->rec_len != ctx->rec_expected_len) {
            msg->param = 1U;
            return -1;
        }
        ctx->tx_busy = true;
        c906_set_tx_pinmux(ctx, true);
        c906_serialboot_emit_preamble(ctx);
        for (uint16_t i = 0; i < ctx->rec_len; i++) {
            c906_uart_tx_byte_od(ctx, ctx->rec_buf[i]);
        }
        ctx->tx_busy = false;
        ctx->rec_expected_len = 0U;
        ctx->rec_len = 0U;
        msg->param = 0U;
        return 0;
    }

    case DUO_SB_CMD_TX_SHMEM: {
        if (msg->param == 0U) {
            return -1;
        }
        dcache_invalidate_range((uintptr_t)msg->param, sizeof(duo_sb_shmem_blob_t));
        volatile duo_sb_shmem_blob_t *blob =
            (volatile duo_sb_shmem_blob_t *)(uintptr_t)msg->param;
        if (blob->magic != DUO_SB_SHMEM_MAGIC ||
            blob->length == 0U ||
            blob->length > BROM_MAX_RECORD_SIZE) {
            blob->status = 1U;
            dcache_clean_range((uintptr_t)&blob->status, sizeof(blob->status));
            msg->param = 1U;
            return -1;
        }
        uint32_t calc_crc = ub_crc32_ieee((const uint8_t *)blob->data, blob->length);
        if (calc_crc != blob->crc32) {
            blob->status = 2U;
            dcache_clean_range((uintptr_t)&blob->status, sizeof(blob->status));
            msg->param = 2U;
            return -1;
        }
        if (blob->baud_rate > 0U) {
            ctx->baud_rate = blob->baud_rate;
        }
        ctx->tx_busy = true;
        c906_set_tx_pinmux(ctx, true);
        c906_serialboot_emit_preamble(ctx);
        for (uint16_t i = 0; i < blob->length; i++) {
            c906_uart_tx_byte_od(ctx, blob->data[i]);
        }
        ctx->tx_busy = false;
        blob->status = 0U;
        dcache_clean_range((uintptr_t)&blob->status, sizeof(blob->status));
        msg->param = 0U;
        return 0;
    }

    case DUO_SB_CMD_SET_BAUD:
        ctx->baud_rate = msg->param;
        if (ctx->baud_rate == 0U || ctx->baud_rate == FASTBOOT_LOG_BAUD_RATE) {
            ctx->carrier_active = false;
            gpio_od_set(ctx->gpio_base, ctx->tx_bit, false);
            /* Restore GP4 back to UART2_TX for Linux console/RX monitoring */
            c906_set_tx_pinmux(ctx, false);
        }
        msg->param = 0U;
        return 0;

    case DUO_SB_CMD_GET_STATUS: {
        uint32_t st = DUO_SB_STATUS_READY | DUO_SB_STATUS_OPEN_DRAIN;
        if (ctx->carrier_active) st |= DUO_SB_STATUS_CARRIER_ON;
        if (ctx->reset_active)   st |= DUO_SB_STATUS_RESET_ACTIVE;
        if (ctx->tx_busy)        st |= DUO_SB_STATUS_TX_BUSY;
        msg->param = st;
        return 0;
    }

    default:
        return -1;
    }
}

/* ============================================================================
 * FreeRTOS Task Loop (Milk-V Duo SDK freertos/cvitek/task/comm/ integration)
 * ============================================================================ */

void c906_serialboot_task_entry(void *arg)
{
    c906_serialboot_ctx_t *ctx = (c906_serialboot_ctx_t *)arg;
    if (!ctx) {
        return;
    }

    for (;;) {
        if (ctx->carrier_active && !ctx->tx_busy) {
            /* Continuously emit 4 kHz open-drain square-wave carrier between records */
            c906_serialboot_carrier_tick(ctx);
        } else {
#ifdef FREERTOS_BUILD
            vTaskDelay(pdMS_TO_TICKS(1));
#else
            break;
#endif
        }
    }
}
