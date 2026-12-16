/*
 * SPDX-License-Identifier: MIT
 *
 * gpio_ctrl.c - Milk-V Duo Linux sysfs GPIO open-drain RESET, button, MULTI_EN, and LED.
 *
 * CRITICAL ELECTRICAL SAFETY:
 *   duo_reset_* functions NEVER write "1" or "high" to the RESET GPIO.
 *   Asserting reset switches the pin directly to output-low ("low", or "out"+"0").
 *   Releasing reset switches the pin to input ("in", Hi-Z) so the external 1.8V
 *   domain pull-up establishes the inactive logic level.
 */

#include "gpio_ctrl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DUO_DEFAULT_SYSFS_GPIO "/sys/class/gpio"

/* Reject negative numbers and Milk-V Duo UART0 console pins (GP12/GP13) */
static int is_reserved_uart0_gpio(int gpio_num)
{
    if (gpio_num < 0) {
        return 1;
    }
    /* GP12/GP13 on CV1800B/SG2002 map to UART0 console (sysfs 496/497 or 508/509) */
    if (gpio_num == 496 || gpio_num == 497 || gpio_num == 508 || gpio_num == 509) {
        return 1;
    }
    return 0;
}

static void sleep_ms(uint32_t ms)
{
    struct timespec ts;
    ts.tv_sec  = (time_t)(ms / 1000U);
    ts.tv_nsec = (long)((ms % 1000U) * 1000000UL);
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
}

static int write_sysfs_str(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY | O_TRUNC);
    if (fd < 0) {
        return -1;
    }
    size_t len = strlen(val);
    ssize_t n = write(fd, val, len);
    int saved = errno;
    close(fd);
    if (n < 0 || (size_t)n != len) {
        errno = saved;
        return -1;
    }
    return 0;
}

static int read_sysfs_int(const char *path, int *val_out)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);
    int saved = errno;
    close(fd);
    if (n <= 0) {
        errno = saved;
        return -1;
    }
    buf[n] = '\0';
    *val_out = atoi(buf);
    return 0;
}

static int gpio_dir_exists(const char *root, int gpio_num)
{
    char path[256];
    struct stat st;
    snprintf(path, sizeof(path), "%s/gpio%d", root, gpio_num);
    return (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

static int gpio_export_if_needed(const char *root, int gpio_num, bool *did_export)
{
    *did_export = false;
    if (gpio_dir_exists(root, gpio_num)) {
        return 0;
    }
    char export_path[256];
    char num_str[32];
    snprintf(export_path, sizeof(export_path), "%s/export", root);
    snprintf(num_str, sizeof(num_str), "%d", gpio_num);
    if (write_sysfs_str(export_path, num_str) < 0) {
        /* EBUSY means already exported */
        if (errno != EBUSY) {
            return -1;
        }
    } else {
        *did_export = true;
    }
    /* Wait briefly for udev/sysfs node creation */
    for (int i = 0; i < 20; i++) {
        if (gpio_dir_exists(root, gpio_num)) {
            return 0;
        }
        sleep_ms(5);
    }
    return gpio_dir_exists(root, gpio_num) ? 0 : -1;
}

static void gpio_unexport_best_effort(const char *root, int gpio_num)
{
    char unexport_path[256];
    char num_str[32];
    snprintf(unexport_path, sizeof(unexport_path), "%s/unexport", root);
    snprintf(num_str, sizeof(num_str), "%d", gpio_num);
    (void)write_sysfs_str(unexport_path, num_str);
}

/* ============================================================================
 * Open-Drain RESET Controller
 * ============================================================================ */

int duo_reset_init(duo_od_reset_t *r, int gpio_num, const char *sysfs_root_opt)
{
    if (!r || is_reserved_uart0_gpio(gpio_num)) {
        errno = EINVAL;
        return -1;
    }
    memset(r, 0, sizeof(*r));
    r->gpio_num = gpio_num;
    snprintf(r->sysfs_root, sizeof(r->sysfs_root), "%s",
             (sysfs_root_opt && sysfs_root_opt[0]) ? sysfs_root_opt : DUO_DEFAULT_SYSFS_GPIO);

    if (gpio_export_if_needed(r->sysfs_root, gpio_num, &r->exported) < 0) {
        return -1;
    }

    /* Immediately place pin in Hi-Z input state before any operations */
    if (duo_reset_release_hiz(r) < 0) {
        return -1;
    }
    return 0;
}

int duo_reset_assert_low(duo_od_reset_t *r)
{
    if (!r || r->gpio_num < 0) {
        errno = EINVAL;
        return -1;
    }

    char dir_path[256];
    char val_path[256];
    snprintf(dir_path, sizeof(dir_path), "%s/gpio%d/direction", r->sysfs_root, r->gpio_num);
    snprintf(val_path, sizeof(val_path), "%s/gpio%d/value", r->sysfs_root, r->gpio_num);

    /*
     * Write "out" + "0" (preferring atomic "low" first on real Linux sysfs to avoid
     * any transient output-high glitch; fall back to "out" then "0" if needed).
     * NEVER writes "1" or "high".
     */
    if (write_sysfs_str(dir_path, "low") == 0) {
        /* Also ensure value file reflects "0" for mock/minimal sysfs implementations */
        (void)write_sysfs_str(val_path, "0");
        r->asserted_low = true;
        return 0;
    }

    if (write_sysfs_str(dir_path, "out") < 0) {
        return -1;
    }
    if (write_sysfs_str(val_path, "0") < 0) {
        /* Safety fallback: release back to Hi-Z if driving 0 failed */
        (void)write_sysfs_str(dir_path, "in");
        return -1;
    }
    r->asserted_low = true;
    return 0;
}

int duo_reset_release_hiz(duo_od_reset_t *r)
{
    if (!r || r->gpio_num < 0) {
        errno = EINVAL;
        return -1;
    }

    char dir_path[256];
    snprintf(dir_path, sizeof(dir_path), "%s/gpio%d/direction", r->sysfs_root, r->gpio_num);

    /* Release open-drain line to Hi-Z input state */
    if (write_sysfs_str(dir_path, "in") < 0) {
        return -1;
    }
    r->asserted_low = false;
    return 0;
}

int duo_reset_pulse(duo_od_reset_t *r, uint32_t pulse_ms)
{
    if (!r) {
        errno = EINVAL;
        return -1;
    }
    if (pulse_ms == 0) {
        pulse_ms = 10U; /* Matches BROM_DEFAULT_RESET_MS */
    }
    if (duo_reset_assert_low(r) < 0) {
        return -1;
    }
    sleep_ms(pulse_ms);
    if (duo_reset_release_hiz(r) < 0) {
        return -1;
    }
    return 0;
}

void duo_reset_deinit(duo_od_reset_t *r)
{
    if (!r || r->gpio_num < 0) {
        return;
    }
    (void)duo_reset_release_hiz(r);
    if (r->exported) {
        gpio_unexport_best_effort(r->sysfs_root, r->gpio_num);
        r->exported = false;
    }
    r->gpio_num = -1;
}

/* ============================================================================
 * Trigger / Mode Button Reader (Default GP7 / active-low)
 * ============================================================================ */

int duo_button_init(duo_button_t *b, int gpio_num, bool active_low, const char *sysfs_root_opt)
{
    if (!b || is_reserved_uart0_gpio(gpio_num)) {
        errno = EINVAL;
        return -1;
    }
    memset(b, 0, sizeof(*b));
    b->gpio_num = gpio_num;
    b->active_low = active_low;
    snprintf(b->sysfs_root, sizeof(b->sysfs_root), "%s",
             (sysfs_root_opt && sysfs_root_opt[0]) ? sysfs_root_opt : DUO_DEFAULT_SYSFS_GPIO);

    if (gpio_export_if_needed(b->sysfs_root, gpio_num, &b->exported) < 0) {
        return -1;
    }

    char dir_path[256];
    snprintf(dir_path, sizeof(dir_path), "%s/gpio%d/direction", b->sysfs_root, gpio_num);
    if (write_sysfs_str(dir_path, "in") < 0) {
        return -1;
    }
    return 0;
}

int duo_button_is_pressed(const duo_button_t *b, bool *pressed_out)
{
    if (!b || !pressed_out || b->gpio_num < 0) {
        errno = EINVAL;
        return -1;
    }
    char val_path[256];
    snprintf(val_path, sizeof(val_path), "%s/gpio%d/value", b->sysfs_root, b->gpio_num);
    int raw = 0;
    if (read_sysfs_int(val_path, &raw) < 0) {
        return -1;
    }
    *pressed_out = b->active_low ? (raw == 0) : (raw != 0);
    return 0;
}

void duo_button_deinit(duo_button_t *b)
{
    if (!b || b->gpio_num < 0) {
        return;
    }
    if (b->exported) {
        gpio_unexport_best_effort(b->sysfs_root, b->gpio_num);
        b->exported = false;
    }
    b->gpio_num = -1;
}

/* ============================================================================
 * Status LED Helper
 * ============================================================================ */

int duo_led_init(duo_led_t *led, int gpio_num, const char *sysfs_root_opt)
{
    if (!led || is_reserved_uart0_gpio(gpio_num)) {
        errno = EINVAL;
        return -1;
    }
    memset(led, 0, sizeof(*led));
    led->gpio_num = gpio_num;
    snprintf(led->sysfs_root, sizeof(led->sysfs_root), "%s",
             (sysfs_root_opt && sysfs_root_opt[0]) ? sysfs_root_opt : DUO_DEFAULT_SYSFS_GPIO);

    if (gpio_export_if_needed(led->sysfs_root, gpio_num, &led->exported) < 0) {
        return -1;
    }

    char dir_path[256];
    snprintf(dir_path, sizeof(dir_path), "%s/gpio%d/direction", led->sysfs_root, gpio_num);
    if (write_sysfs_str(dir_path, "out") < 0) {
        return -1;
    }
    return 0;
}

int duo_led_set(const duo_led_t *led, bool on)
{
    if (!led || led->gpio_num < 0) {
        errno = EINVAL;
        return -1;
    }
    char val_path[256];
    snprintf(val_path, sizeof(val_path), "%s/gpio%d/value", led->sysfs_root, led->gpio_num);
    return write_sysfs_str(val_path, on ? "1" : "0");
}

void duo_led_deinit(duo_led_t *led)
{
    if (!led || led->gpio_num < 0) {
        return;
    }
    (void)duo_led_set(led, false);
    if (led->exported) {
        gpio_unexport_best_effort(led->sysfs_root, led->gpio_num);
        led->exported = false;
    }
    led->gpio_num = -1;
}

/* ============================================================================
 * 1.8V Multi Level-Shifter OE Control (Default GP8 / sysfs 373, Default LOW)
 * ============================================================================ */

int duo_multi_en_init(duo_led_t *en, int gpio_num, const char *sysfs_root_opt)
{
    if (!en || is_reserved_uart0_gpio(gpio_num)) {
        errno = EINVAL;
        return -1;
    }
    memset(en, 0, sizeof(*en));
    en->gpio_num = gpio_num;
    snprintf(en->sysfs_root, sizeof(en->sysfs_root), "%s",
             (sysfs_root_opt && sysfs_root_opt[0]) ? sysfs_root_opt : DUO_DEFAULT_SYSFS_GPIO);

    if (gpio_export_if_needed(en->sysfs_root, gpio_num, &en->exported) < 0) {
        return -1;
    }

    char dir_path[256];
    char val_path[256];
    snprintf(dir_path, sizeof(dir_path), "%s/gpio%d/direction", en->sysfs_root, gpio_num);
    snprintf(val_path, sizeof(val_path), "%s/gpio%d/value", en->sysfs_root, gpio_num);

    /* Atomically force output LOW (isolated) before enabling OE */
    if (write_sysfs_str(dir_path, "low") == 0) {
        (void)write_sysfs_str(val_path, "0");
        return 0;
    }
    if (write_sysfs_str(dir_path, "out") < 0) {
        return -1;
    }
    return write_sysfs_str(val_path, "0");
}

int duo_multi_en_set(const duo_led_t *en, bool enable)
{
    return duo_led_set(en, enable);
}

void duo_multi_en_deinit(duo_led_t *en)
{
    if (!en || en->gpio_num < 0) {
        return;
    }
    /* Always leave OE forced LOW (isolated); do not unexport so sysfs stays low */
    (void)duo_led_set(en, false);
    en->gpio_num = -1;
}
