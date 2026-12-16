/*
 * SPDX-License-Identifier: MIT
 *
 * gpio_ctrl.h - Milk-V Duo Linux sysfs GPIO controller.
 *
 * SAFETY CONTRACT (Sony A7R V 1.8V Multi-port RESET & Level-Shifter OE):
 *   - RESET (default GP6 / Pin 9 / sysfs 375) is driven STRICTLY in software
 *     open-drain mode (low/out-0 or Hi-Z in, NEVER output high).
 *   - MULTI_EN (default GP8 / Pin 11 / sysfs 373) drives the 1.8V level-shifter
 *     OE pin (default LOW = Hi-Z isolated, asserted HIGH only while active).
 *   - Milk-V Duo GP12/GP13 (UART0 debug console) are rejected and never touched.
 */

#ifndef DUO_GPIO_CTRL_H
#define DUO_GPIO_CTRL_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int  gpio_num;
    bool exported;
    bool asserted_low;
    char sysfs_root[128]; /* Defaults to "/sys/class/gpio" */
} duo_od_reset_t;

typedef struct {
    int  gpio_num;
    bool exported;
    bool active_low;
    char sysfs_root[128];
} duo_button_t;

typedef struct {
    int  gpio_num;
    bool exported;
    char sysfs_root[128];
} duo_led_t;

/* Open-drain RESET GPIO API (strictly never drives output HIGH). */
int  duo_reset_init(duo_od_reset_t *r, int gpio_num, const char *sysfs_root_opt);
int  duo_reset_assert_low(duo_od_reset_t *r);
int  duo_reset_release_hiz(duo_od_reset_t *r);
int  duo_reset_pulse(duo_od_reset_t *r, uint32_t pulse_ms);
void duo_reset_deinit(duo_od_reset_t *r);

/* Mode / Trigger button input API (default GP7 / Pin 10 / sysfs 374, active-low). */
int  duo_button_init(duo_button_t *b, int gpio_num, bool active_low, const char *sysfs_root_opt);
int  duo_button_is_pressed(const duo_button_t *b, bool *pressed_out);
void duo_button_deinit(duo_button_t *b);

/* Status LED / active-high output helper API (e.g. onboard LED, GP8 MULTI_EN). */
int  duo_led_init(duo_led_t *led, int gpio_num, const char *sysfs_root_opt);
int  duo_led_set(const duo_led_t *led, bool on);
void duo_led_deinit(duo_led_t *led);

/* 1.8V Multi Level-Shifter OE helper (default GP8 / Pin 11 / sysfs 373, default LOW). */
int  duo_multi_en_init(duo_led_t *en, int gpio_num, const char *sysfs_root_opt);
int  duo_multi_en_set(const duo_led_t *en, bool enable);
void duo_multi_en_deinit(duo_led_t *en);

#endif /* DUO_GPIO_CTRL_H */
