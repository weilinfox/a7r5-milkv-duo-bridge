/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Main entry point for CXD90057 (Mira) bare-metal Fastboot RAM payload.
 */
#include "r5_payload.h"

static void fatal_halt(void) __attribute__((noreturn));
static void fatal_halt(void)
{
    r5_led_set(1);
    for (;;) {
        __asm__ volatile("wfe");
    }
}

void r5_main(void)
{
    r5_timer_init();
    r5_led_init();
    r5_led_pulse(40u);

    /* Ensure Darwin chip-select idles HIGH before any peripheral traffic */
    r5_darwin_init();

    /* Bring up Cetus co-processor agent first so Multi-port UART logging works */
    int rc = r5_cetus_bringup();
    if (rc == 0) {
        r5_cetus_log("cetus agent up");
    } else {
        r5_cetus_log_hex("cetus bringup err", (uint32_t)(-rc));
    }

    /* Non-fatal eMMC init (oem partition will retry on demand) */
    if (r5_mmc_init() == 0) {
        r5_cetus_log("emmc ready");
    } else {
        r5_cetus_log("emmc init deferred");
    }

    /* Bring up USB 2.0 HS DWC3 gadget (18d1:4ee0) */
    rc = r5_usb_init_and_connect();
    if (rc != 0) {
        r5_cetus_log_hex("usb init failed", (uint32_t)(-rc));
        fatal_halt();
    }

    /* Exact banner awaited by Milk-V Duo `duo_uart_boot inject` */
    r5_cetus_log("fastboot ready");
    r5_usb_poll_loop();
}
