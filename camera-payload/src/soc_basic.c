/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * CXD90057 (Mira) SoC timer0 (4 MHz), camera activity LED, and XRESET_REQ reboot.
 */
#include "r5_payload.h"

static uint32_t g_led_deadline;
static uint32_t g_led_toggle_at;
static int g_led_lit;

void r5_timer_init(void)
{
    mmio_w32(R5_TIMER0_CTRL, 0x0030u);
    mmio_w32(R5_TIMER0_RELOAD, 0x10u);
    mmio_w32(R5_TIMER0_CTRL, 0x1030u);
    r5_dsb();
}

uint32_t r5_timer_now(void)
{
    return mmio_r32(R5_TIMER0_COUNT);
}

void r5_udelay(uint32_t us)
{
    uint32_t start = r5_timer_now();
    uint32_t wait = us * R5_TIMER0_TICKS_US;
    while ((uint32_t)(r5_timer_now() - start) < wait) {
    }
}

void r5_mdelay(uint32_t ms)
{
    while (ms-- > 0u) {
        r5_udelay(1000u);
    }
}

void r5_led_init(void)
{
    typedef void (*rom_led_fn)(void);
    ((rom_led_fn)(uintptr_t)R5_ROM_LED_INIT_ADDR)();
    r5_led_set(0);
}

void r5_led_set(int on)
{
    mmio_w32(on ? R5_LED_ON_REG : R5_LED_OFF_REG, R5_BIT(0));
    g_led_lit = on ? 1 : 0;
}

void r5_led_pulse(uint32_t on_ms)
{
    r5_led_set(1);
    r5_mdelay(on_ms);
    r5_led_set(0);
}

void r5_led_blink_activity(void)
{
    uint32_t now = r5_timer_now();
    g_led_deadline = now + (R5_TIMER0_HZ / 5u); /* 200 ms tail */
    if (!g_led_lit) {
        r5_led_set(1);
        g_led_toggle_at = now + (R5_TIMER0_HZ / 20u); /* 50 ms blink */
    }
}

void r5_led_tick_activity(void)
{
    uint32_t now = r5_timer_now();
    if (g_led_deadline == 0u) {
        return;
    }
    if ((int32_t)(now - g_led_deadline) >= 0) {
        g_led_deadline = 0u;
        r5_led_set(0);
        return;
    }
    if ((int32_t)(now - g_led_toggle_at) >= 0) {
        r5_led_set(!g_led_lit);
        g_led_toggle_at = now + (R5_TIMER0_HZ / 20u);
    }
}

void r5_system_reboot(void)
{
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    /* Assert active-low XRESET_REQ on GPIO0 bit 9 (matches cxd90057_reset) */
    mmio_w32(R5_GPIO_DIR_SET(0), R5_BIT(9));
    mmio_w32(R5_GPIO_WDATA_CLR(0), R5_BIT(9));
    mmio_w32(R5_GPIO_FUNC_SET(0), R5_BIT(9));
    r5_dsb();
    for (;;) {
        __asm__ volatile("wfi");
    }
}
