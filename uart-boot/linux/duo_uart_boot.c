/*
 * SPDX-License-Identifier: MIT
 *
 * duo_uart_boot.c - Milk-V Duo (CV1800B / Duo 256M) Sony A7R V BootROM UART
 *                   injector and "uart_boot 1" bridge daemon.
 *
 * Subcommands:
 *   inject    - Standalone offline BootROM RAM injection on Milk-V Duo
 *   bridge    - "uart_boot 1" 3-byte framed bridge server over TCP or serial/PTY
 *   selfcheck - Built-in protocol, CRC-32, record, mailbox, and SHA-256 checks
 *
 * Hardware Contract (Milk-V Duo):
 *   GP4 (Pin 6):  UART TX (/dev/ttyS2 default) -> 1.8V isolation -> Camera Multi RX
 *   GP5 (Pin 7):  UART RX                      <- 1.8V isolation <- Camera Multi TX
 *   GP6 (Pin 9):  RESET (sysfs 375, strictly software open-drain: low/out-0 or Hi-Z in)
 *   GP7 (Pin 10): Mode/Trigger button input (sysfs 374, active-low)
 *   GP8 (Pin 11): MULTI_EN (sysfs 373, 1.8V level-shifter OE, default LOW isolated)
 *   GP12/GP13 (Pin 16/17): Reserved for Milk-V Duo Linux UART0 console
 */

#include "../protocol.h"
#include "gpio_ctrl.h"
#include "rtos_mailbox.h"
#include "sha256.h"
#include "uart_dw_mmio.h"
#include "uart_termios2.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DUO_BRIDGE_CARRIER_STARVE_MS 1500U
#define DUO_MAX_RESET_PULSE_MS       1000U

static int parse_int_strict(const char *s, int *out)
{
    if (!s || s[0] == '\0' || !out) {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0' || v < INT_MIN || v > INT_MAX) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

static int parse_u32_strict(const char *s, uint32_t *out)
{
    if (!s || s[0] == '\0' || s[0] == '-' || !out) {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0' || v > 0xFFFFFFFFUL) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static volatile sig_atomic_t g_stop = 0;

static void handle_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void msleep(uint32_t ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000U);
    ts.tv_nsec = (long)((ms % 1000U) * 1000000UL);
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
        if (g_stop) {
            break;
        }
    }
}

/* ============================================================================
 * Backend Abstraction (Linux termios2 + sysfs GPIO vs C906 RTOS Mailbox)
 * ============================================================================ */

typedef enum {
    BACKEND_LINUX = 0,
    BACKEND_RTOS  = 1,
    BACKEND_DRYRUN = 2
} duo_backend_kind_t;

typedef struct {
    duo_backend_kind_t kind;
    duo_uart_t         uart;
    duo_od_reset_t     reset_gpio;
    duo_led_t          multi_en_gpio;
    duo_rtos_mbox_t    mbox;
    bool               uart_open;
    bool               reset_open;
    bool               reset_allowed;
    bool               multi_en_open;
    int                uart_lock_fd;

    /* Linux backend continuous BootROM carrier worker + optional DW-APB MMIO */
    duo_dw_uart_t      dw;
    bool               use_dw_mmio;
    pthread_mutex_t    tx_lock;
    pthread_t          carrier_thread;
    _Atomic bool       carrier_thread_running;
    _Atomic bool       carrier_enabled;
    _Atomic bool       tx_paused;
    uint32_t           active_baud;
    bool               active_odd_parity;
    uint64_t           carrier_last_activity_ms;
} duo_hw_ctx_t;

static void *linux_carrier_worker(void *arg)
{
    duo_hw_ctx_t *hw = (duo_hw_ctx_t *)arg;
    uint8_t burst[8];
    memset(burst, BROM_CARRIER_BYTE, sizeof(burst));

    while (hw->carrier_thread_running && !g_stop) {
        if (hw->carrier_enabled && !hw->tx_paused && hw->uart_open) {
            bool paced_mmio = false;
            pthread_mutex_lock(&hw->tx_lock);
            if (hw->carrier_enabled && !hw->tx_paused) {
                if (hw->use_dw_mmio && hw->dw.active) {
                    /* Keep TX FIFO topped up (clamped to fifo_depth - 2) -> zero gap, <5% CPU */
                    (void)duo_dw_uart_prime_carrier(&hw->dw, 48U);
                    paced_mmio = true;
                } else {
                    (void)duo_uart_write_all(&hw->uart, burst, sizeof(burst));
                    (void)duo_uart_drain(&hw->uart);
                }
            }
            pthread_mutex_unlock(&hw->tx_lock);
            if (paced_mmio) {
                msleep(2);
            } else if (hw->tx_paused) {
                msleep(1);
            }
        } else {
            msleep(2);
        }
    }
    return NULL;
}

static void hw_set_multi_en(duo_hw_ctx_t *hw, bool enable)
{
    if (hw && hw->multi_en_open) {
        (void)duo_multi_en_set(&hw->multi_en_gpio, enable);
    }
}

static int hw_init(duo_hw_ctx_t *hw,
                   duo_backend_kind_t kind,
                   const char *uart_dev,
                   int reset_gpio,
                   int multi_en_gpio,
                   bool allow_rtos_fallback,
                   bool enable_multi_en_now)
{
    memset(hw, 0, sizeof(*hw));
    hw->kind = kind;
    hw->uart.fd = -1;
    hw->uart_lock_fd = -1;
    hw->dw.mem_fd = -1;
    hw->reset_gpio.gpio_num = -1;
    hw->reset_allowed = (reset_gpio >= 0);
    hw->multi_en_gpio.gpio_num = -1;
    hw->mbox.fd = -1;
    pthread_mutex_init(&hw->tx_lock, NULL);

    if (kind == BACKEND_DRYRUN) {
        return 0;
    }

    /* Acquire exclusive lock BEFORE touching MULTI_EN, RESET, or opening /dev/ttyS2 */
    {
        int lfd = open("/tmp/r5-duo-uart.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (lfd >= 0) {
            if (flock(lfd, LOCK_EX | LOCK_NB) < 0) {
                fprintf(stderr,
                        "[duo] error: UART %s is busy (another duo_uart_boot is running; stop S99z-r5-duo-bridge first)\n",
                        uart_dev ? uart_dev : DUO_DEFAULT_UART_DEV);
                close(lfd);
                errno = EBUSY;
                return -1;
            }
            hw->uart_lock_fd = lfd;
        } else {
            fprintf(stderr, "[duo] warning: cannot open /tmp/r5-duo-uart.lock (%s); continuing without flock\n",
                    strerror(errno));
        }
    }

    if (multi_en_gpio >= 0) {
        if (duo_multi_en_init(&hw->multi_en_gpio, multi_en_gpio, NULL) < 0) {
            fprintf(stderr, "[duo] warning: MULTI_EN GPIO %d unavailable (%s); continuing\n",
                    multi_en_gpio, strerror(errno));
        } else {
            hw->multi_en_open = true;
            (void)duo_multi_en_set(&hw->multi_en_gpio, enable_multi_en_now);
        }
    }

    if (kind == BACKEND_RTOS) {
        if (duo_rtos_mbox_open(&hw->mbox, DUO_MBOX_DEV_PATH) == 0) {
            fprintf(stderr, "[duo] C906 real-time Mailbox backend online (%s)\n",
                    DUO_MBOX_DEV_PATH);
            /* Open Linux UART as well for 115200 baud 8N1 fastboot RX log monitoring */
            if (duo_uart_open(&hw->uart, uart_dev, FASTBOOT_LOG_BAUD_RATE) == 0) {
                hw->uart_open = true;
            } else {
                fprintf(stderr, "[duo] warning: UART RX monitor %s unavailable: %s\n",
                        uart_dev, strerror(errno));
            }
            return 0;
        }
        if (!allow_rtos_fallback) {
            fprintf(stderr,
                    "[duo] error: C906 Mailbox %s unavailable (%s); "
                    "pass --backend linux or --fallback-linux\n",
                    DUO_MBOX_DEV_PATH, strerror(errno));
            if (hw->multi_en_open) {
                duo_multi_en_deinit(&hw->multi_en_gpio);
                hw->multi_en_open = false;
            }
            if (hw->uart_lock_fd >= 0) {
                close(hw->uart_lock_fd);
                hw->uart_lock_fd = -1;
            }
            return -1;
        }
        fprintf(stderr,
                "[duo] warning: C906 Mailbox %s unavailable (%s); "
                "falling back to Linux termios2 backend\n",
                DUO_MBOX_DEV_PATH, strerror(errno));
        hw->kind = BACKEND_LINUX;
    }

    /* Linux termios2 + sysfs open-drain GPIO backend (48000 baud 8O1 for BootROM) */
    if (duo_uart_open(&hw->uart, uart_dev, BROM_BAUD_RATE) < 0 ||
        duo_uart_set_config(&hw->uart, BROM_BAUD_RATE, true) < 0) {
        fprintf(stderr, "[duo] error: failed to open UART %s at %u baud 8O1: %s\n",
                uart_dev, BROM_BAUD_RATE, strerror(errno));
        duo_uart_close(&hw->uart);
        if (hw->multi_en_open) {
            duo_multi_en_deinit(&hw->multi_en_gpio);
            hw->multi_en_open = false;
        }
        if (hw->uart_lock_fd >= 0) {
            close(hw->uart_lock_fd);
            hw->uart_lock_fd = -1;
        }
        return -1;
    }
    hw->uart_open = true;
    hw->active_baud = BROM_BAUD_RATE;
    hw->active_odd_parity = true;

    if (reset_gpio >= 0) {
        if (duo_reset_init(&hw->reset_gpio, reset_gpio, NULL) < 0) {
            fprintf(stderr, "[duo] error: failed to init open-drain RESET GPIO %d: %s\n",
                    reset_gpio, strerror(errno));
            duo_uart_close(&hw->uart);
            hw->uart_open = false;
            if (hw->multi_en_open) {
                duo_multi_en_deinit(&hw->multi_en_gpio);
                hw->multi_en_open = false;
            }
            if (hw->uart_lock_fd >= 0) {
                close(hw->uart_lock_fd);
                hw->uart_lock_fd = -1;
            }
            return -1;
        }
        hw->reset_open = true;
    }

    hw->carrier_thread_running = true;
    if (pthread_create(&hw->carrier_thread, NULL, linux_carrier_worker, hw) != 0) {
        hw->carrier_thread_running = false;
        fprintf(stderr, "[duo] error: failed to start carrier thread\n");
        if (hw->reset_open) duo_reset_deinit(&hw->reset_gpio);
        duo_uart_close(&hw->uart);
        hw->uart_open = false;
        if (hw->multi_en_open) {
            duo_multi_en_deinit(&hw->multi_en_gpio);
            hw->multi_en_open = false;
        }
        if (hw->uart_lock_fd >= 0) {
            close(hw->uart_lock_fd);
            hw->uart_lock_fd = -1;
        }
        return -1;
    }
    return 0;
}

static void hw_cleanup(duo_hw_ctx_t *hw)
{
    if (!hw) {
        return;
    }
    hw->carrier_enabled = false;
    if (hw->carrier_thread_running) {
        pthread_mutex_lock(&hw->tx_lock);
        hw->carrier_enabled = false;
        hw->carrier_thread_running = false;
        pthread_mutex_unlock(&hw->tx_lock);
        pthread_join(hw->carrier_thread, NULL);
    }
    if (hw->kind == BACKEND_RTOS && duo_rtos_mbox_is_available(&hw->mbox)) {
        (void)duo_rtos_mbox_set_carrier(&hw->mbox, false, 0);
        (void)duo_rtos_mbox_set_baud(&hw->mbox, 0);
        duo_rtos_mbox_close(&hw->mbox);
    }
    if (hw->use_dw_mmio || hw->dw.active) {
        duo_dw_uart_release(&hw->dw);
        hw->use_dw_mmio = false;
    }
    if (hw->reset_open) {
        duo_reset_deinit(&hw->reset_gpio);
        hw->reset_open = false;
    }
    if (hw->uart_open) {
        duo_uart_close(&hw->uart);
        hw->uart_open = false;
    }
    if (hw->multi_en_open) {
        duo_multi_en_deinit(&hw->multi_en_gpio);
        hw->multi_en_open = false;
    }
    if (hw->uart_lock_fd >= 0) {
        close(hw->uart_lock_fd);
        hw->uart_lock_fd = -1;
    }
    pthread_mutex_destroy(&hw->tx_lock);
}

static int hw_reset_pulse(duo_hw_ctx_t *hw, uint32_t pulse_ms)
{
    if (pulse_ms > DUO_MAX_RESET_PULSE_MS) {
        pulse_ms = DUO_MAX_RESET_PULSE_MS;
    }
    if (hw->kind == BACKEND_DRYRUN) {
        fprintf(stderr, "[duo:dry-run] open-drain RESET pulse %u ms\n", pulse_ms);
        return 0;
    }
    if (!hw->reset_allowed) {
        errno = ENODEV;
        return -1;
    }
    if (hw->kind == BACKEND_RTOS) {
        return duo_rtos_mbox_reset_pulse(&hw->mbox, pulse_ms);
    }
    if (!hw->reset_open) {
        errno = ENODEV;
        return -1;
    }
    return duo_reset_pulse(&hw->reset_gpio, pulse_ms);
}

static int hw_set_carrier(duo_hw_ctx_t *hw, bool enable)
{
    if (hw->kind == BACKEND_DRYRUN) {
        hw->carrier_enabled = enable;
        hw->carrier_last_activity_ms = monotonic_ms();
        fprintf(stderr, "[duo:dry-run] carrier(%d)\n", enable ? 1 : 0);
        return 0;
    }
    if (hw->kind == BACKEND_RTOS) {
        int rc = duo_rtos_mbox_set_carrier(&hw->mbox, enable, BROM_BAUD_RATE);
        if (rc == 0) {
            hw->carrier_enabled = enable;
            hw->carrier_last_activity_ms = monotonic_ms();
        }
        return rc;
    }

    hw->tx_paused = true;
    pthread_mutex_lock(&hw->tx_lock);
    if (enable) {
        if (!hw->dw.active && duo_dw_uart_acquire(&hw->dw, hw->uart.dev_path) == 0) {
            hw->use_dw_mmio = true;
        }
        if (hw->use_dw_mmio && hw->dw.active) {
            if (duo_dw_uart_prime_carrier(&hw->dw, 24U) < 0) {
                duo_dw_uart_release(&hw->dw);
                hw->use_dw_mmio = false;
            }
        }
        if (!hw->use_dw_mmio && (hw->active_baud != BROM_BAUD_RATE || !hw->active_odd_parity)) {
            if (duo_uart_set_config(&hw->uart, BROM_BAUD_RATE, true) < 0) {
                pthread_mutex_unlock(&hw->tx_lock);
                hw->tx_paused = false;
                return -1;
            }
            hw->active_baud = BROM_BAUD_RATE;
            hw->active_odd_parity = true;
        }
    } else if (hw->use_dw_mmio || hw->dw.active) {
        duo_dw_uart_release(&hw->dw);
        hw->use_dw_mmio = false;
    }
    hw->carrier_enabled = enable;
    hw->carrier_last_activity_ms = monotonic_ms();
    pthread_mutex_unlock(&hw->tx_lock);
    hw->tx_paused = false;
    return 0;
}

static int hw_tx_blob(duo_hw_ctx_t *hw, const uint8_t *data, size_t len)
{
    if (hw->kind == BACKEND_DRYRUN) {
        hw->carrier_last_activity_ms = monotonic_ms();
        return 0;
    }
    if (hw->kind == BACKEND_RTOS) {
        int rc = duo_rtos_mbox_tx_blob(&hw->mbox, data, len);
        if (rc == 0) {
            hw->carrier_last_activity_ms = monotonic_ms();
        }
        return rc;
    }

    hw->tx_paused = true;
    pthread_mutex_lock(&hw->tx_lock);

    if (hw->use_dw_mmio && hw->dw.active) {
        int rc = duo_dw_uart_tx_record(&hw->dw, data, len, &g_stop);
        if (rc == 0) {
            hw->carrier_last_activity_ms = monotonic_ms();
            if (hw->carrier_enabled) {
                (void)duo_dw_uart_prime_carrier(&hw->dw, 32U);
            }
        }
        pthread_mutex_unlock(&hw->tx_lock);
        hw->tx_paused = false;
        return rc;
    }

    /* Fallback Linux termios2 path (non-CV1800B hosts / dry-run environments) */
    uint8_t preamble[BROM_PREAMBLE_BYTES];
    memset(preamble, BROM_PREAMBLE_BYTE, sizeof(preamble));

    int rc = duo_uart_set_config(&hw->uart, BROM_PREAMBLE_BAUD_RATE, false);
    if (rc == 0) {
        hw->active_baud = BROM_PREAMBLE_BAUD_RATE;
        hw->active_odd_parity = false;
        rc = duo_uart_write_all(&hw->uart, preamble, sizeof(preamble));
    }
    if (rc == 0) {
        rc = duo_uart_set_config(&hw->uart, BROM_BAUD_RATE, true);
    }
    if (rc == 0) {
        hw->active_baud = BROM_BAUD_RATE;
        hw->active_odd_parity = true;
        rc = duo_uart_write_all(&hw->uart, data, len);
    }
    if (rc == 0) {
        rc = duo_uart_drain(&hw->uart);
        hw->carrier_last_activity_ms = monotonic_ms();
    } else if (hw->carrier_enabled &&
               (hw->active_baud != BROM_BAUD_RATE || !hw->active_odd_parity)) {
        if (duo_uart_set_config(&hw->uart, BROM_BAUD_RATE, true) == 0) {
            hw->active_baud = BROM_BAUD_RATE;
            hw->active_odd_parity = true;
        }
    }
    pthread_mutex_unlock(&hw->tx_lock);
    hw->tx_paused = false;
    return rc;
}

static int hw_set_baud(duo_hw_ctx_t *hw, uint32_t baud)
{
    if (hw->kind == BACKEND_DRYRUN) {
        hw->active_baud = baud;
        hw->active_odd_parity = false;
        fprintf(stderr, "[duo:dry-run] baud(%u)\n", baud);
        return 0;
    }
    if (hw->kind == BACKEND_RTOS) {
        if (duo_rtos_mbox_set_baud(&hw->mbox, baud) < 0) {
            return -1;
        }
        hw->active_baud = baud;
        hw->active_odd_parity = false;
        if (hw->uart_open && baud > 0) {
            (void)duo_uart_set_config(&hw->uart, baud, false);
            (void)duo_uart_flush(&hw->uart);
        }
        return 0;
    }

    hw->tx_paused = true;
    pthread_mutex_lock(&hw->tx_lock);
    hw->carrier_enabled = false;
    if (hw->use_dw_mmio || hw->dw.active) {
        duo_dw_uart_release(&hw->dw);
        hw->use_dw_mmio = false;
    } else {
        (void)duo_uart_drain(&hw->uart);
    }
    int rc = duo_uart_set_config(&hw->uart, baud, false);
    if (rc == 0) {
        hw->active_baud = baud;
        hw->active_odd_parity = false;
        if (baud > 0) {
            (void)duo_uart_flush(&hw->uart);
        }
    }
    pthread_mutex_unlock(&hw->tx_lock);
    hw->tx_paused = false;
    return rc;
}

static int hw_write_console_uart(duo_hw_ctx_t *hw, const uint8_t *data, size_t len)
{
    if (hw->kind == BACKEND_DRYRUN) {
        return 0;
    }
    if (!hw->uart_open || hw->active_baud == 0 || hw->carrier_enabled) {
        errno = ENODEV;
        return -1;
    }
    pthread_mutex_lock(&hw->tx_lock);
    int rc = duo_uart_write_all(&hw->uart, data, len);
    pthread_mutex_unlock(&hw->tx_lock);
    return rc;
}

static ssize_t hw_read_uart(duo_hw_ctx_t *hw, uint8_t *buf, size_t cap, int timeout_ms)
{
    if (hw->kind == BACKEND_DRYRUN || !hw->uart_open || hw->active_baud == 0) {
        if (timeout_ms > 0) {
            msleep((uint32_t)timeout_ms);
        }
        return 0;
    }
    return duo_uart_read(&hw->uart, buf, cap, timeout_ms);
}

/* ============================================================================
 * Payload Loading (user-supplied raw RAM payload binary)
 * ============================================================================ */

static int read_entire_fd(int fd, uint8_t **out_buf, size_t *out_len)
{
    size_t cap = 65536U;
    size_t len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
        return -1;
    }

    for (;;) {
        if (len + 4096U > cap) {
            size_t new_cap = cap * 2U;
            if (new_cap > 16U * 1024U * 1024U) {
                free(buf);
                errno = EFBIG;
                return -1;
            }
            uint8_t *nb = (uint8_t *)realloc(buf, new_cap);
            if (!nb) {
                free(buf);
                return -1;
            }
            buf = nb;
            cap = new_cap;
        }
        ssize_t n = read(fd, buf + len, cap - len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            return -1;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }

    *out_buf = buf;
    *out_len = len;
    return 0;
}

static int load_payload_file(const char *path, uint8_t **out_buf, size_t *out_len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    int rc = read_entire_fd(fd, out_buf, out_len);
    int saved = errno;
    close(fd);
    errno = saved;
    return rc;
}

/* ============================================================================
 * Subcommand 1: `inject` (Standalone Milk-V Duo Offline BootROM Injection)
 * ============================================================================ */

typedef struct {
    const char *uart_dev;
    int         reset_gpio;
    int         multi_en_gpio;
    const char *payload_path;
    const char *expected_sha256;
    const char *log_out_path;
    const char *backend_str;
    bool        carrier_before_reset;
    bool        fallback_linux;
    bool        wait_button;
    bool        no_wait_ready;
    bool        has_entry_addr;
    bool        has_unlock_code;
    int         button_gpio;
    uint32_t    reset_ms;
    uint32_t    transmit_start_ms;
    uint32_t    record_gap_ms;
    uint32_t    ready_timeout_ms;
    uint32_t    load_addr;
    uint32_t    entry_addr;
    uint32_t    unlock_code;
    uint32_t    brom_baud;
} inject_opts_t;

static void inject_opts_init(inject_opts_t *opts)
{
    memset(opts, 0, sizeof(*opts));
    opts->uart_dev = DUO_DEFAULT_UART_DEV;
    opts->reset_gpio = DUO_DEFAULT_RESET_GPIO;
    opts->multi_en_gpio = DUO_DEFAULT_MULTI_EN_GPIO;
    opts->backend_str = "linux";
    opts->button_gpio = DUO_DEFAULT_BUTTON_GPIO;
    opts->reset_ms = BROM_DEFAULT_RESET_MS;
    opts->transmit_start_ms = BROM_DEFAULT_TRANSMIT_START_MS;
    opts->record_gap_ms = BROM_DEFAULT_RECORD_GAP_MS;
    opts->ready_timeout_ms = BROM_DEFAULT_READY_TIMEOUT_MS;
    opts->load_addr = BROM_DEFAULT_ESRAM_LOAD_ADDR;
    opts->entry_addr = BROM_DEFAULT_ESRAM_LOAD_ADDR;
    opts->brom_baud = BROM_BAUD_RATE;
}

static int parse_inject_args(int argc, char **argv, inject_opts_t *opts)
{
    inject_opts_init(opts);

    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--uart") == 0 && i + 1 < argc) {
            opts->uart_dev = argv[++i];
        } else if (strcmp(argv[i], "--reset-gpio") == 0 && i + 1 < argc) {
            if (parse_int_strict(argv[++i], &opts->reset_gpio) < 0) {
                fprintf(stderr, "error: invalid --reset-gpio '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--multi-en-gpio") == 0 && i + 1 < argc) {
            if (parse_int_strict(argv[++i], &opts->multi_en_gpio) < 0) {
                fprintf(stderr, "error: invalid --multi-en-gpio '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--no-multi-en") == 0) {
            opts->multi_en_gpio = -1;
        } else if (strcmp(argv[i], "--payload") == 0 && i + 1 < argc) {
            opts->payload_path = argv[++i];
        } else if (strcmp(argv[i], "--expected-sha256") == 0 && i + 1 < argc) {
            opts->expected_sha256 = argv[++i];
        } else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            opts->backend_str = argv[++i];
        } else if (strcmp(argv[i], "--carrier-before-reset") == 0) {
            opts->carrier_before_reset = true;
        } else if (strcmp(argv[i], "--log-out") == 0 && i + 1 < argc) {
            opts->log_out_path = argv[++i];
        } else if (strcmp(argv[i], "--fallback-linux") == 0) {
            opts->fallback_linux = true;
        } else if (strcmp(argv[i], "--wait-button") == 0) {
            opts->wait_button = true;
        } else if (strcmp(argv[i], "--no-wait-ready") == 0) {
            opts->no_wait_ready = true;
        } else if (strcmp(argv[i], "--button-gpio") == 0 && i + 1 < argc) {
            if (parse_int_strict(argv[++i], &opts->button_gpio) < 0) {
                fprintf(stderr, "error: invalid --button-gpio '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--reset-ms") == 0 && i + 1 < argc) {
            if (parse_u32_strict(argv[++i], &opts->reset_ms) < 0) {
                fprintf(stderr, "error: invalid --reset-ms '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--transmit-start-ms") == 0 && i + 1 < argc) {
            if (parse_u32_strict(argv[++i], &opts->transmit_start_ms) < 0) {
                fprintf(stderr, "error: invalid --transmit-start-ms '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--record-gap-ms") == 0 && i + 1 < argc) {
            if (parse_u32_strict(argv[++i], &opts->record_gap_ms) < 0) {
                fprintf(stderr, "error: invalid --record-gap-ms '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--ready-timeout-ms") == 0 && i + 1 < argc) {
            if (parse_u32_strict(argv[++i], &opts->ready_timeout_ms) < 0) {
                fprintf(stderr, "error: invalid --ready-timeout-ms '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--load-addr") == 0 && i + 1 < argc) {
            if (parse_u32_strict(argv[++i], &opts->load_addr) < 0) {
                fprintf(stderr, "error: invalid --load-addr '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--entry-addr") == 0 && i + 1 < argc) {
            if (parse_u32_strict(argv[++i], &opts->entry_addr) < 0) {
                fprintf(stderr, "error: invalid --entry-addr '%s'\n", argv[i]);
                return 2;
            }
            opts->has_entry_addr = true;
        } else if (strcmp(argv[i], "--unlock-code") == 0 && i + 1 < argc) {
            if (parse_u32_strict(argv[++i], &opts->unlock_code) < 0) {
                fprintf(stderr, "error: invalid --unlock-code '%s'\n", argv[i]);
                return 2;
            }
            opts->has_unlock_code = true;
        } else if (strcmp(argv[i], "--brom-baud") == 0 && i + 1 < argc) {
            if (parse_u32_strict(argv[++i], &opts->brom_baud) < 0 ||
                opts->brom_baud < 9600U || opts->brom_baud > 230400U) {
                fprintf(stderr, "error: invalid --brom-baud '%s'\n", argv[i]);
                return 2;
            }
        } else {
            fprintf(stderr, "Unknown or incomplete inject option: %s\n", argv[i]);
            return 2;
        }
    }

    if (!opts->has_entry_addr) {
        opts->entry_addr = opts->load_addr;
    }
    return 0;
}

static int run_uart_ready_wait(duo_hw_ctx_t *hw,
                               FILE *out_fp,
                               FILE *log_fp,
                               uint32_t ready_timeout_ms,
                               bool no_wait_ready)
{
    uint64_t deadline = monotonic_ms() + (uint64_t)ready_timeout_ms;
    char ring[256];
    size_t ring_len = 0;
    bool ready_seen = false;

    while (!g_stop) {
        uint64_t now = monotonic_ms();
        if (now >= deadline) {
            break;
        }
        uint64_t rem = deadline - now;
        int poll_ms = (rem > 100ULL) ? 100 : (int)rem;
        uint8_t rx[256];
        ssize_t n = hw_read_uart(hw, rx, sizeof(rx), poll_ms);
        if (n < 0) {
            fprintf(stderr, "[duo] error: UART read failed: %s\n", strerror(errno));
            break;
        }
        if (n == 0) {
            continue;
        }
        if (out_fp) {
            fwrite(rx, 1, (size_t)n, out_fp);
            fflush(out_fp);
        }
        if (log_fp) {
            fwrite(rx, 1, (size_t)n, log_fp);
            fflush(log_fp);
        }

        if (!no_wait_ready) {
            /* Maintain rolling tail buffer to detect banner across chunk boundaries */
            for (ssize_t k = 0; k < n; k++) {
                if (ring_len == sizeof(ring) - 1U) {
                    memmove(ring, ring + 1, sizeof(ring) - 2U);
                    ring_len--;
                }
                ring[ring_len++] = (rx[k] == '\0') ? ' ' : (char)rx[k];
                ring[ring_len] = '\0';
            }
            if (strstr(ring, A7R5_FASTBOOT_READY_BANNER) != NULL) {
                ready_seen = true;
                break;
            }
        }
    }

    if (g_stop) {
        return 130;
    }
    if (no_wait_ready) {
        fprintf(stderr,
                "\n[duo] injection complete (--no-wait-ready, drained UART %u ms)\n",
                ready_timeout_ms);
        return 0;
    }
    if (ready_seen) {
        fprintf(stderr, "\n[duo] observed banner: %s\n", A7R5_FASTBOOT_READY_BANNER);
        return 0;
    }
    fprintf(stderr,
            "\n[duo] note: '%s' not seen within %u ms "
            "(camera USB fastboot 18d1:4ee0 may still be active)\n",
            A7R5_FASTBOOT_READY_BANNER, ready_timeout_ms);
    return 1;
}

static int cmd_inject(int argc, char **argv)
{
    inject_opts_t opts;
    int parse_rc = parse_inject_args(argc, argv, &opts);
    if (parse_rc != 0) {
        return parse_rc;
    }

    const char *uart_dev = opts.uart_dev;
    int reset_gpio = opts.reset_gpio;
    int multi_en_gpio = opts.multi_en_gpio;
    const char *payload_path = opts.payload_path;
    const char *expected_sha256 = opts.expected_sha256;
    const char *log_out_path = opts.log_out_path;
    const char *backend_str = opts.backend_str;
    bool carrier_before_reset = opts.carrier_before_reset;
    bool fallback_linux = opts.fallback_linux;
    bool wait_button = opts.wait_button;
    bool no_wait_ready = opts.no_wait_ready;
    bool has_unlock_code = opts.has_unlock_code;
    int button_gpio = opts.button_gpio;
    uint32_t reset_ms = opts.reset_ms;
    uint32_t transmit_start_ms = opts.transmit_start_ms;
    uint32_t record_gap_ms = opts.record_gap_ms;
    uint32_t ready_timeout_ms = opts.ready_timeout_ms;
    uint32_t load_addr = opts.load_addr;
    uint32_t entry_addr = opts.entry_addr;
    uint32_t unlock_code = opts.unlock_code;
    uint32_t brom_baud = opts.brom_baud;

    if (!has_unlock_code) {
        const char *env_unlock = getenv("R5_UNLOCK_CODE");
        if (env_unlock != NULL && env_unlock[0] != '\0') {
            if (parse_u32_strict(env_unlock, &unlock_code) < 0) {
                fprintf(stderr, "error: invalid R5_UNLOCK_CODE '%s'\n", env_unlock);
                return 2;
            }
            has_unlock_code = true;
        }
    }

    if (!payload_path) {
        fprintf(stderr, "error: must supply --payload /path/to/fastboot.bin\n");
        return 2;
    }

    duo_backend_kind_t backend = BACKEND_LINUX;
    if (strcmp(backend_str, "linux") == 0) {
        backend = BACKEND_LINUX;
    } else if (strcmp(backend_str, "rtos") == 0) {
        backend = BACKEND_RTOS;
    } else if (strcmp(backend_str, "dry-run") == 0) {
        backend = BACKEND_DRYRUN;
    } else {
        fprintf(stderr, "error: invalid --backend '%s' (expected linux, rtos, or dry-run)\n",
                backend_str);
        return 2;
    }

    uint8_t *payload = NULL;
    size_t payload_len = 0;
    if (load_payload_file(payload_path, &payload, &payload_len) < 0) {
        fprintf(stderr, "error: cannot read payload %s: %s\n",
                payload_path, strerror(errno));
        return 3;
    }

    if (payload_len == 0) {
        fprintf(stderr, "error: payload is empty\n");
        free(payload);
        return 3;
    }

    if (payload_len > (size_t)(0xFFFFFFFFU - load_addr)) {
        fprintf(stderr, "error: payload_len %zu overflows 32-bit address space from 0x%08X\n",
                payload_len, load_addr);
        free(payload);
        return 3;
    }

    char actual_sha[SHA256_HEX_SIZE];
    uint8_t digest[SHA256_DIGEST_SIZE];
    sha256_compute(payload, payload_len, digest);
    sha256_to_hex(digest, actual_sha);
    fprintf(stderr, "[duo] payload size=%zu bytes sha256=%s\n", payload_len, actual_sha);
    if (expected_sha256) {
        if (sha256_verify_hex(payload, payload_len, expected_sha256, actual_sha) != 0) {
            fprintf(stderr,
                    "[duo] error: payload SHA-256 mismatch!\n"
                    "  expected: %s\n"
                    "  actual:   %s\n",
                    expected_sha256, actual_sha);
            free(payload);
            return 3;
        }
    }

    if (wait_button && backend != BACKEND_DRYRUN) {
        duo_button_t btn;
        if (duo_button_init(&btn, button_gpio, true, NULL) < 0) {
            fprintf(stderr, "[duo] error: failed to init trigger button GPIO %d: %s\n",
                    button_gpio, strerror(errno));
            free(payload);
            return 4;
        }
        fprintf(stderr, "[duo] waiting for trigger button press on GPIO %d...\n", button_gpio);
        while (!g_stop) {
            bool pressed = false;
            if (duo_button_is_pressed(&btn, &pressed) == 0 && pressed) {
                msleep(30); /* debounce */
                if (duo_button_is_pressed(&btn, &pressed) == 0 && pressed) {
                    break;
                }
            }
            msleep(20);
        }
        duo_button_deinit(&btn);
        if (g_stop) {
            free(payload);
            return 130;
        }
    }

    duo_hw_ctx_t hw;
    if (hw_init(&hw, backend, uart_dev, reset_gpio, multi_en_gpio, fallback_linux, true) < 0) {
        free(payload);
        return 4;
    }

    int exit_code = 4;
    FILE *log_fp = NULL;

    if (log_out_path) {
        log_fp = fopen(log_out_path, "wb");
        if (!log_fp) {
            fprintf(stderr, "[duo] error: cannot open log file %s: %s\n",
                    log_out_path, strerror(errno));
            goto cleanup;
        }
    }

    if (hw.kind == BACKEND_LINUX && duo_dw_uart_acquire(&hw.dw, uart_dev) == 0) {
        hw.use_dw_mmio = true;
        hw.dw.brom_baud = brom_baud;
        fprintf(stderr,
                "[duo] DW-APB UART MMIO real-time TX active (0x%08x, base_baud=%u, fifo=%u, dlf_bits=%u, data_baud=%u)\n",
                (unsigned)hw.dw.phys_base,
                (unsigned)hw.dw.base_baud,
                (unsigned)hw.dw.fifo_depth,
                (unsigned)hw.dw.dlf_size,
                (unsigned)brom_baud);
    }

    fprintf(stderr, "[duo] sequence: %s (48000 baud -> 115200 baud)\n",
            carrier_before_reset ? "carrier_before_reset" : "reset_before_carrier");

    brom_script_iter_t it;
    brom_script_iter_init(&it, payload, payload_len, load_addr, entry_addr,
                          BROM_MAX_CHUNK_SIZE, has_unlock_code ? 1 : 0, unlock_code);
    size_t total_recs = brom_record_count_for_payload(payload_len, BROM_MAX_CHUNK_SIZE,
                                                      has_unlock_code ? 1 : 0);
    size_t sent_recs = 0;
    uint8_t rec_buf[BROM_MAX_RECORD_SIZE];
    size_t rec_len = 0;

    if (hw.use_dw_mmio && hw.dw.active) {
        if (carrier_before_reset) {
            /* Leave carrier FIFO primed (up to fifo_depth - 4 bytes) across RESET GPIO syscalls */
            if (duo_dw_uart_run_carrier_ms(&hw.dw, 50U, true, &g_stop) < 0) {
                fprintf(stderr, "[duo] error: pre-reset carrier failed: %s\n", strerror(errno));
                goto cleanup;
            }
            if (!hw.reset_open) {
                errno = ENODEV;
                fprintf(stderr, "[duo] error: reset assert failed: %s\n", strerror(errno));
                goto cleanup;
            }
            if (duo_reset_assert_low(&hw.reset_gpio) < 0) {
                fprintf(stderr, "[duo] error: reset assert failed: %s\n", strerror(errno));
                goto cleanup;
            }
            if (duo_dw_uart_run_carrier_ms(&hw.dw,
                                           reset_ms > 0U ? reset_ms : BROM_DEFAULT_RESET_MS,
                                           true, &g_stop) < 0) {
                (void)duo_reset_release_hiz(&hw.reset_gpio);
                fprintf(stderr, "[duo] error: carrier during reset failed: %s\n", strerror(errno));
                goto cleanup;
            }
            if (duo_reset_release_hiz(&hw.reset_gpio) < 0) {
                fprintf(stderr, "[duo] error: reset release failed: %s\n", strerror(errno));
                goto cleanup;
            }
        } else {
            /* Pre-configure 4 kHz carrier mode BEFORE reset so TX starts < 1 us after release */
            if (duo_dw_uart_set_mode(&hw.dw, DW_CARRIER_BAUD_HZ, false) < 0) {
                fprintf(stderr, "[duo] error: carrier mode setup failed: %s\n", strerror(errno));
                goto cleanup;
            }
            if (hw_reset_pulse(&hw, reset_ms) < 0) {
                fprintf(stderr, "[duo] error: reset() failed: %s\n", strerror(errno));
                goto cleanup;
            }
        }

        if (duo_dw_uart_run_carrier_ms(&hw.dw, transmit_start_ms, false, &g_stop) < 0) {
            fprintf(stderr, "[duo] error: boot carrier failed: %s\n", strerror(errno));
            goto cleanup;
        }

        while (!g_stop && (rec_len = brom_script_iter_next(&it, rec_buf, sizeof(rec_buf))) > 0) {
            if (duo_dw_uart_tx_record(&hw.dw, rec_buf, rec_len, &g_stop) < 0) {
                fprintf(stderr, "[duo] error: mmio blob tx failed at record %zu/%zu: %s\n",
                        sent_recs + 1U, total_recs, strerror(errno));
                goto cleanup;
            }
            sent_recs++;
            /*
             * Emit trailing 4 kHz carrier after EVERY record, INCLUDING the final
             * END_MARKER record! The serial receiver checks for a trailing falling
             * edge within ~91 us after the stop bit of each record's final byte
             * (matching serialboot.pio `jmp carrier` and ram_boot.py `RECORD_GAP`).
             */
            uint32_t gap_ms = (sent_recs < total_recs) ? record_gap_ms : 5U;
            if (gap_ms > 0U) {
                if (duo_dw_uart_run_carrier_ms(&hw.dw, gap_ms, false, &g_stop) < 0) {
                    fprintf(stderr, "[duo] error: inter-record carrier failed: %s\n", strerror(errno));
                    goto cleanup;
                }
            }
        }

        fprintf(stderr,
                "[duo] mmio stats: fifo=%u max_switch_us=%u sleep_probe_us=%u max_sleep_us=%u pace_sleeps=%u tx_underflows=%u hires=%u busy_hits=%u srr_resets=%u\n",
                (unsigned)hw.dw.fifo_depth,
                (unsigned)hw.dw.max_switch_us,
                (unsigned)hw.dw.sleep_probe_us,
                (unsigned)hw.dw.max_sleep_us,
                (unsigned)hw.dw.pace_sleeps,
                (unsigned)hw.dw.tx_underflows,
                hw.dw.hires_sleep_ok ? 1U : 0U,
                (unsigned)hw.dw.busy_hits,
                (unsigned)hw.dw.srr_resets);
        duo_dw_uart_release(&hw.dw);
        hw.use_dw_mmio = false;
    } else {
        if (carrier_before_reset) {
            if (hw_set_carrier(&hw, true) < 0) {
                fprintf(stderr, "[duo] error: carrier(1) failed: %s\n", strerror(errno));
                goto cleanup;
            }
            if (hw_reset_pulse(&hw, reset_ms) < 0) {
                fprintf(stderr, "[duo] error: reset() failed: %s\n", strerror(errno));
                goto cleanup;
            }
        } else {
            if (hw_reset_pulse(&hw, reset_ms) < 0) {
                fprintf(stderr, "[duo] error: reset() failed: %s\n", strerror(errno));
                goto cleanup;
            }
            if (hw_set_carrier(&hw, true) < 0) {
                fprintf(stderr, "[duo] error: carrier(1) failed: %s\n", strerror(errno));
                goto cleanup;
            }
        }

        msleep(transmit_start_ms);

        while (!g_stop && (rec_len = brom_script_iter_next(&it, rec_buf, sizeof(rec_buf))) > 0) {
            if (hw_tx_blob(&hw, rec_buf, rec_len) < 0) {
                fprintf(stderr, "[duo] error: blob tx failed at record %zu/%zu: %s\n",
                        sent_recs + 1U, total_recs, strerror(errno));
                goto cleanup;
            }
            sent_recs++;
            if (record_gap_ms > 0) {
                msleep(record_gap_ms);
            }
        }
    }

    if (g_stop) {
        exit_code = 130;
        goto cleanup;
    }

    fprintf(stderr, "[duo] streamed %zu/%zu BootROM records, switching to %u baud...\n",
            sent_recs, total_recs, FASTBOOT_LOG_BAUD_RATE);

    if (hw_set_carrier(&hw, false) < 0) {
        fprintf(stderr, "[duo] warning: carrier(0) failed: %s\n", strerror(errno));
    }
    if (hw_set_baud(&hw, FASTBOOT_LOG_BAUD_RATE) < 0) {
        fprintf(stderr, "[duo] error: baud(%u) failed: %s\n",
                FASTBOOT_LOG_BAUD_RATE, strerror(errno));
        goto cleanup;
    }

    if (backend == BACKEND_DRYRUN) {
        if (no_wait_ready) {
            fprintf(stderr,
                    "[duo:dry-run] injection sequence complete (--no-wait-ready, would drain UART %u ms and exit 0)\n",
                    ready_timeout_ms);
        } else {
            fprintf(stderr, "[duo:dry-run] injection sequence complete\n");
        }
        exit_code = 0;
        goto cleanup;
    }

    /* Monitor UART RX for "[mira] fastboot ready" (or drain diagnostics when --no-wait-ready) */
    exit_code = run_uart_ready_wait(&hw, stdout, log_fp, ready_timeout_ms, no_wait_ready);

cleanup:
    if (g_stop && exit_code != 0) {
        exit_code = 130;
    }
    if (log_fp) {
        fclose(log_fp);
    }
    hw_cleanup(&hw);
    free(payload);
    return exit_code;
}

/* ============================================================================
 * Subcommand 2: `bridge` ("uart_boot 1" Framed Server over TCP or Serial/PTY)
 * ============================================================================ */

static int write_fd_all(int fd, const uint8_t *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return -1;
    }
    return 0;
}

static int bridge_send_frame(int client_fd, uint8_t type,
                             const uint8_t *payload, uint16_t len)
{
    uint8_t out[UB_MAX_FRAME_SIZE];
    size_t n = ub_frame_encode(type, payload, len, out, sizeof(out));
    if (n == 0) {
        return -1;
    }
    return write_fd_all(client_fd, out, n);
}

static int bridge_send_err(int client_fd, const char *msg)
{
    size_t mlen = msg ? strlen(msg) : 0;
    if (mlen > 256U) {
        mlen = 256U;
    }
    return bridge_send_frame(client_fd, UB_EVT_ERR,
                             (const uint8_t *)(msg ? msg : ""), (uint16_t)mlen);
}

static void bridge_handle_command(duo_hw_ctx_t *hw, int client_fd, const ub_frame_t *f)
{
    switch (f->type) {
    case UB_CMD_PING:
        (void)bridge_send_frame(client_fd, UB_EVT_ACK,
                                (const uint8_t *)UB_PROTOCOL_VERSION,
                                UB_PROTOCOL_VERSION_LEN);
        break;

    case UB_CMD_RESET: {
        uint32_t pulse_ms = BROM_DEFAULT_RESET_MS;
        if (f->payload_len == 2U) {
            pulse_ms = ub_read_le16(f->payload);
            if (pulse_ms > DUO_MAX_RESET_PULSE_MS) {
                (void)bridge_send_err(client_fd, "reset pulse too long (max 1000 ms)");
                break;
            }
        } else if (f->payload_len != 0U) {
            (void)bridge_send_err(client_fd, "reset expects 0 or 2 bytes");
            break;
        }
        hw_set_multi_en(hw, true);
        if (hw_reset_pulse(hw, pulse_ms) == 0) {
            (void)bridge_send_frame(client_fd, UB_EVT_ACK, NULL, 0);
        } else {
            (void)bridge_send_err(client_fd, "reset pulse failed");
        }
        break;
    }

    case UB_CMD_CARRIER: {
        if (f->payload_len < 1U) {
            (void)bridge_send_err(client_fd, "short CMD_CARRIER");
            break;
        }
        bool en = (f->payload[0] != 0U);
        if (en) {
            hw_set_multi_en(hw, true);
        }
        if (hw_set_carrier(hw, en) == 0) {
            (void)bridge_send_frame(client_fd, UB_EVT_ACK, NULL, 0);
        } else {
            (void)bridge_send_err(client_fd, "carrier set failed");
        }
        break;
    }

    case UB_CMD_BLOB: {
        if (!hw->carrier_enabled) {
            (void)bridge_send_err(client_fd, "carrier off");
            break;
        }
        if (f->payload_len == 0U) {
            (void)bridge_send_err(client_fd, "empty blob");
            break;
        }
        if (hw_tx_blob(hw, f->payload, f->payload_len) == 0) {
            (void)bridge_send_frame(client_fd, UB_EVT_ACK, NULL, 0);
        } else {
            (void)bridge_send_err(client_fd, "blob tx failed");
        }
        break;
    }

    case UB_CMD_BAUD: {
        if (f->payload_len < 4U) {
            (void)bridge_send_err(client_fd, "short CMD_BAUD");
            break;
        }
        uint32_t baud = ub_read_le32(f->payload);
        if (baud > 0U && hw->carrier_enabled) {
            (void)bridge_send_err(client_fd, "carrier on");
            break;
        }
        if (hw_set_baud(hw, baud) == 0) {
            if (baud > 0U) {
                hw_set_multi_en(hw, true);
            } else if (!hw->carrier_enabled) {
                hw_set_multi_en(hw, false);
            }
            (void)bridge_send_frame(client_fd, UB_EVT_ACK, NULL, 0);
        } else {
            (void)bridge_send_err(client_fd, "baud switch failed");
        }
        break;
    }

    case UB_CMD_UART: {
        if (f->payload_len > 0U && hw_write_console_uart(hw, f->payload, f->payload_len) < 0) {
            (void)bridge_send_err(client_fd, "uart not up");
        }
        break;
    }

    default:
        (void)bridge_send_err(client_fd, "unknown command");
        break;
    }
}

static void bridge_serve_fd(duo_hw_ctx_t *hw, int client_fd)
{
    ub_parser_t parser;
    ub_parser_init(&parser);
    ub_frame_t frame;

    while (!g_stop) {
        struct pollfd pfds[2];
        nfds_t nfds = 1;
        pfds[0].fd = client_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;

        if (hw->uart_open && hw->active_baud > 0 && !hw->carrier_enabled) {
            pfds[1].fd = hw->uart.fd;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            nfds = 2;
        }

        int pr = poll(pfds, nfds, 100);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        /* Carrier starvation auto-cutoff (matches upstream uart_boot.ino STARVE_MS) */
        if (hw->carrier_enabled &&
            (monotonic_ms() - hw->carrier_last_activity_ms) >= DUO_BRIDGE_CARRIER_STARVE_MS) {
            (void)hw_set_carrier(hw, false);
            hw_set_multi_en(hw, false);
            (void)bridge_send_err(client_fd, "starved");
        }
        if (pr == 0) {
            continue;
        }

        if (pfds[0].revents & (POLLHUP | POLLERR)) {
            break;
        }
        if (pfds[0].revents & POLLIN) {
            uint8_t rx[512];
            ssize_t n = read(client_fd, rx, sizeof(rx));
            if (n <= 0) {
                break;
            }
            for (ssize_t i = 0; i < n; i++) {
                int r = ub_parser_feed(&parser, rx[i], &frame);
                if (r == 1) {
                    bridge_handle_command(hw, client_fd, &frame);
                } else if (r < 0) {
                    (void)bridge_send_err(client_fd, "packet too long");
                }
            }
        }

        if (nfds == 2 && (pfds[1].revents & POLLIN)) {
            uint8_t urx[256];
            ssize_t un = read(hw->uart.fd, urx, sizeof(urx));
            if (un > 0) {
                if (bridge_send_frame(client_fd, UB_EVT_UART, urx, (uint16_t)un) < 0) {
                    break;
                }
            }
        }
    }

    /* Safety cleanup after client disconnect: disable carrier & re-isolate GP8 */
    (void)hw_set_carrier(hw, false);
    (void)hw_set_baud(hw, 0);
    hw_set_multi_en(hw, false);
}

static int parse_host_port(const char *spec, char *host_out, size_t host_cap, uint16_t *port_out)
{
    const char *colon = strrchr(spec, ':');
    if (!colon || colon == spec || colon[1] == '\0') {
        return -1;
    }
    size_t hlen = (size_t)(colon - spec);
    if (hlen >= host_cap) {
        return -1;
    }
    memcpy(host_out, spec, hlen);
    host_out[hlen] = '\0';
    uint32_t port = 0;
    if (parse_u32_strict(colon + 1, &port) < 0 || port == 0U || port > 65535U) {
        return -1;
    }
    *port_out = (uint16_t)port;
    return 0;
}

static int cmd_bridge(int argc, char **argv)
{
    const char *uart_dev = DUO_DEFAULT_UART_DEV;
    int reset_gpio = DUO_DEFAULT_RESET_GPIO;
    int multi_en_gpio = DUO_DEFAULT_MULTI_EN_GPIO;
    const char *backend_str = "linux";
    const char *listen_tcp = NULL;
    const char *listen_serial = NULL;
    bool fallback_linux = false;

    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--uart") == 0 && i + 1 < argc) {
            uart_dev = argv[++i];
        } else if (strcmp(argv[i], "--reset-gpio") == 0 && i + 1 < argc) {
            if (parse_int_strict(argv[++i], &reset_gpio) < 0) {
                fprintf(stderr, "error: invalid --reset-gpio '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--multi-en-gpio") == 0 && i + 1 < argc) {
            if (parse_int_strict(argv[++i], &multi_en_gpio) < 0) {
                fprintf(stderr, "error: invalid --multi-en-gpio '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--no-multi-en") == 0) {
            multi_en_gpio = -1;
        } else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            backend_str = argv[++i];
        } else if (strcmp(argv[i], "--listen-tcp") == 0 && i + 1 < argc) {
            listen_tcp = argv[++i];
        } else if (strcmp(argv[i], "--listen-serial") == 0 && i + 1 < argc) {
            listen_serial = argv[++i];
        } else if (strcmp(argv[i], "--fallback-linux") == 0) {
            fallback_linux = true;
        } else {
            fprintf(stderr, "Unknown or incomplete bridge option: %s\n", argv[i]);
            return 2;
        }
    }

    if (!listen_tcp && !listen_serial) {
        listen_tcp = "192.168.42.1:4800";
    }

    duo_backend_kind_t backend = BACKEND_LINUX;
    if (strcmp(backend_str, "linux") == 0) {
        backend = BACKEND_LINUX;
    } else if (strcmp(backend_str, "rtos") == 0) {
        backend = BACKEND_RTOS;
    } else if (strcmp(backend_str, "dry-run") == 0) {
        backend = BACKEND_DRYRUN;
    } else {
        fprintf(stderr, "error: invalid --backend '%s'\n", backend_str);
        return 2;
    }

    /* Bridge starts with MULTI_EN LOW (Hi-Z isolated) until an active client command runs */
    duo_hw_ctx_t hw;
    if (hw_init(&hw, backend, uart_dev, reset_gpio, multi_en_gpio, fallback_linux, false) < 0) {
        return 4;
    }

    if (listen_serial) {
        duo_uart_t link;
        if (duo_uart_open(&link, listen_serial, FASTBOOT_LOG_BAUD_RATE) < 0) {
            fprintf(stderr, "[duo] error: cannot open serial/PTY link %s: %s\n",
                    listen_serial, strerror(errno));
            hw_cleanup(&hw);
            return 1;
        }
        fprintf(stderr, "[duo] uart_boot 1 bridge listening on serial/PTY %s\n", listen_serial);
        bridge_serve_fd(&hw, link.fd);
        duo_uart_close(&link);
        hw_cleanup(&hw);
        return 0;
    }

    char host[64];
    uint16_t port = 0;
    if (parse_host_port(listen_tcp, host, sizeof(host), &port) < 0) {
        fprintf(stderr, "[duo] error: invalid --listen-tcp '%s' (expected host:port)\n",
                listen_tcp);
        hw_cleanup(&hw);
        return 2;
    }

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) {
        perror("socket");
        hw_cleanup(&hw);
        return 1;
    }
    int one = 1;
    (void)setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef IP_FREEBIND
    (void)setsockopt(srv, IPPROTO_IP, IP_FREEBIND, &one, sizeof(one));
#endif

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        fprintf(stderr, "[duo] error: invalid IPv4 address '%s'\n", host);
        close(srv);
        hw_cleanup(&hw);
        return 2;
    }

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(srv, 1) < 0) {
        perror("bind/listen");
        close(srv);
        hw_cleanup(&hw);
        return 1;
    }

    fprintf(stderr, "[duo] uart_boot 1 bridge listening on tcp://%s:%u\n", host, port);
    while (!g_stop) {
        struct pollfd pfd;
        pfd.fd = srv;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 250);
        if (pr <= 0) {
            continue;
        }
        int cfd = accept(srv, NULL, NULL);
        if (cfd < 0) {
            continue;
        }
        int keepalive = 1;
        (void)setsockopt(cfd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
        struct timeval snd_tv;
        snd_tv.tv_sec = 5;
        snd_tv.tv_usec = 0;
        (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));
        fprintf(stderr, "[duo] bridge client connected\n");
        bridge_serve_fd(&hw, cfd);
        close(cfd);
        fprintf(stderr, "[duo] bridge client disconnected\n");
    }

    close(srv);
    hw_cleanup(&hw);
    return 0;
}

/* ============================================================================
 * Subcommand 3: `selfcheck` (Built-in Protocol, CRC, Record, Mailbox, SHA-256)
 * ============================================================================ */

static int cmd_selfcheck(void)
{
    int failures = 0;

    /* 1. IEEE 802.3 CRC-32 standard test vector: "123456789" -> 0xCBF43926 */
    const uint8_t crc_vec[] = "123456789";
    uint32_t crc = ub_crc32_ieee(crc_vec, 9U);
    if (crc != 0xCBF43926U) {
        fprintf(stderr, "FAIL: CRC-32/IEEE expected 0xCBF43926, got 0x%08X\n", crc);
        failures++;
    } else {
        printf("PASS: CRC-32/IEEE vector (0xCBF43926)\n");
    }

    /* 2. "uart_boot 1" 3-byte frame encode -> streaming parser decode */
    uint8_t wire[UB_MAX_FRAME_SIZE];
    size_t wlen = ub_frame_encode(UB_EVT_ACK,
                                  (const uint8_t *)UB_PROTOCOL_VERSION,
                                  UB_PROTOCOL_VERSION_LEN,
                                  wire, sizeof(wire));
    ub_parser_t parser;
    ub_parser_init(&parser);
    ub_frame_t decoded;
    memset(&decoded, 0, sizeof(decoded));
    int got = 0;
    for (size_t i = 0; i < wlen; i++) {
        got = ub_parser_feed(&parser, wire[i], &decoded);
    }
    if (got != 1 || decoded.type != UB_EVT_ACK ||
        decoded.payload_len != UB_PROTOCOL_VERSION_LEN ||
        memcmp(decoded.payload, UB_PROTOCOL_VERSION, UB_PROTOCOL_VERSION_LEN) != 0) {
        fprintf(stderr, "FAIL: uart_boot 1 3-byte frame encode/decode round-trip\n");
        failures++;
    } else {
        printf("PASS: uart_boot 1 3-byte framing round-trip\n");
    }

    /* 3. Sony CXD90057 BootROM record builder & iterator (<IHI + CRC-32) */
    uint8_t dummy_payload[600];
    for (size_t i = 0; i < sizeof(dummy_payload); i++) {
        dummy_payload[i] = (uint8_t)((i * 37U + 11U) & 0xFFU);
    }
    brom_script_iter_t it;
    brom_script_iter_init(&it, dummy_payload, sizeof(dummy_payload),
                          BROM_DEFAULT_ESRAM_LOAD_ADDR, BROM_DEFAULT_ESRAM_LOAD_ADDR,
                          BROM_MAX_CHUNK_SIZE, 1, 0x12345678U);
    size_t expected_recs = brom_record_count_for_payload(sizeof(dummy_payload),
                                                         BROM_MAX_CHUNK_SIZE, 1);
    size_t count = 0;
    size_t total_bytes = 0;
    int saw_entry = 0;
    int saw_unlock = 0;
    uint8_t rec[BROM_MAX_RECORD_SIZE];
    size_t rlen = 0;
    while ((rlen = brom_script_iter_next(&it, rec, sizeof(rec))) > 0) {
        uint16_t cmd_type = 0, dlen = 0;
        uint32_t value = 0;
        if (brom_verify_record(rec, rlen, &cmd_type, &value, &dlen) != 0) {
            fprintf(stderr, "FAIL: BootROM record %zu failed CRC-32 verification\n", count);
            failures++;
            break;
        }
        if (cmd_type == BROM_SER_MEM_WRITE) {
            total_bytes += dlen;
        } else if (cmd_type == BROM_SER_SET_ENTRY && value == BROM_DEFAULT_ESRAM_LOAD_ADDR) {
            saw_entry = 1;
        } else if (cmd_type == BROM_SER_SET_UNLOCK && value == 0x12345678U) {
            saw_unlock = 1;
        }
        count++;
    }
    if (count != expected_recs || total_bytes != sizeof(dummy_payload) ||
        !saw_entry || !saw_unlock) {
        fprintf(stderr, "FAIL: BootROM iterator mismatch (recs=%zu/%zu bytes=%zu entry=%d unlock=%d)\n",
                count, expected_recs, total_bytes, saw_entry, saw_unlock);
        failures++;
    } else {
        printf("PASS: BootROM record iterator (%zu records, %zu payload bytes, 0x%08X)\n",
               count, total_bytes, BROM_DEFAULT_ESRAM_LOAD_ADDR);
    }

    /* 4. Milk-V Duo 8-byte mailbox descriptor & inline 3-byte packer */
    uint8_t in3[3] = {0xA5U, 0x5AU, 0x42U};
    uint8_t out3[3] = {0, 0, 0};
    uint32_t packed = duo_sb_pack_inline3(in3, 3U);
    uint8_t cnt = duo_sb_unpack_inline3(packed, out3);
    if (sizeof(duo_mbox_msg_t) != 8U || cnt != 3U || memcmp(in3, out3, 3U) != 0) {
        fprintf(stderr, "FAIL: Milk-V Duo mailbox descriptor packing\n");
        failures++;
    } else {
        printf("PASS: Milk-V Duo 8-byte mailbox ABI descriptor & inline TX packer\n");
    }

    /* 5. SHA-256 NIST test vector ("abc") */
    char hex[SHA256_HEX_SIZE];
    const char *abc_sha = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    if (sha256_verify_hex((const uint8_t *)"abc", 3U, abc_sha, hex) != 0) {
        fprintf(stderr, "FAIL: SHA-256('abc') mismatch: got %s\n", hex);
        failures++;
    } else {
        printf("PASS: SHA-256 FIPS 180-4 verification\n");
    }

    /* 6. CLI parsing & --no-wait-ready UART wait/drain behavior */
    {
        inject_opts_t opts;
        char *argv_default[] = { (char *)"--payload", (char *)"/tmp/p.bin" };
        char *argv_og[] = {
            (char *)"--payload", (char *)"/tmp/og.bin",
            (char *)"--no-wait-ready",
            (char *)"--transmit-start-ms", (char *)"700",
            (char *)"--record-gap-ms", (char *)"5",
            (char *)"--ready-timeout-ms", (char *)"500",
            (char *)"--unlock-code", (char *)"0x12345678"
        };
        char *argv_bad[] = { (char *)"--bogus-flag" };

        if (parse_inject_args(2, argv_default, &opts) != 0 || opts.no_wait_ready) {
            fprintf(stderr, "FAIL: default inject options should have no_wait_ready=false\n");
            failures++;
        } else if (parse_inject_args(11, argv_og, &opts) != 0 ||
                   !opts.no_wait_ready ||
                   opts.transmit_start_ms != 700U ||
                   opts.record_gap_ms != 5U ||
                   opts.ready_timeout_ms != 500U ||
                   !opts.has_unlock_code ||
                   opts.unlock_code != 0x12345678U) {
            fprintf(stderr, "FAIL: --no-wait-ready inject option parsing\n");
            failures++;
        } else if (parse_inject_args(1, argv_bad, &opts) == 0) {
            fprintf(stderr, "FAIL: invalid inject flag should be rejected\n");
            failures++;
        } else {
            printf("PASS: inject CLI parsing (--no-wait-ready & timing options)\n");
        }

        int pfd[2];
        if (pipe(pfd) != 0) {
            fprintf(stderr, "FAIL: pipe() for --no-wait-ready UART wait check\n");
            failures++;
        } else {
            int fl = fcntl(pfd[0], F_GETFL, 0);
            if (fl >= 0) {
                (void)fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);
            }
            duo_hw_ctx_t mock_hw;
            memset(&mock_hw, 0, sizeof(mock_hw));
            mock_hw.kind = BACKEND_LINUX;
            mock_hw.uart.fd = pfd[0];
            mock_hw.uart_open = true;
            mock_hw.active_baud = FASTBOOT_LOG_BAUD_RATE;

            const char *boot_msg = "[cetus] linux boot diagnostics\n";
            FILE *mem_log = tmpfile();
            ssize_t w1 = write(pfd[1], boot_msg, strlen(boot_msg));
            int rc_nwr = run_uart_ready_wait(&mock_hw, NULL, mem_log, 20U, true);
            char drained[128];
            size_t drained_len = 0;
            if (mem_log) {
                rewind(mem_log);
                drained_len = fread(drained, 1, sizeof(drained) - 1U, mem_log);
                drained[drained_len] = '\0';
                fclose(mem_log);
            }

            ssize_t w2 = write(pfd[1], boot_msg, strlen(boot_msg));
            int rc_wait_miss = run_uart_ready_wait(&mock_hw, NULL, NULL, 20U, false);

            const char *banner_msg = "[cetus] ok\n" A7R5_FASTBOOT_READY_BANNER "\n";
            ssize_t w3 = write(pfd[1], banner_msg, strlen(banner_msg));
            int rc_wait_hit = run_uart_ready_wait(&mock_hw, NULL, NULL, 200U, false);

            close(pfd[0]);
            close(pfd[1]);

            if (w1 < 0 || w2 < 0 || w3 < 0 ||
                rc_nwr != 0 ||
                strstr(drained, "[cetus] linux boot diagnostics") == NULL ||
                rc_wait_miss != 1 ||
                rc_wait_hit != 0) {
                fprintf(stderr,
                        "FAIL: --no-wait-ready UART wait behavior (nwr=%d miss=%d hit=%d)\n",
                        rc_nwr, rc_wait_miss, rc_wait_hit);
                failures++;
            } else {
                printf("PASS: --no-wait-ready drains UART diagnostics and exits 0 (normal wait preserves rc=1/0)\n");
            }
        }
    }

    if (failures == 0) {
        printf("ALL SELFCHECK TESTS PASSED\n");
        return 0;
    }
    fprintf(stderr, "SELFCHECK FAILED (%d failures)\n", failures);
    return 1;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage:\n"
            "  %s inject --payload <fastboot.bin> [--expected-sha256 <64hex>]\n"
            "            [--uart /dev/ttyS2] [--reset-gpio 375] [--multi-en-gpio 373 | --no-multi-en]\n"
            "            [--backend linux|rtos|dry-run] [--fallback-linux]\n"
            "            [--carrier-before-reset] [--log-out uart.log]\n"
            "            [--wait-button] [--button-gpio 374]\n"
            "            [--reset-ms 10] [--transmit-start-ms 1200] [--record-gap-ms 15]\n"
            "            [--ready-timeout-ms 15000] [--no-wait-ready] [--load-addr 0xFE020000]\n"
            "            [--entry-addr 0xFE020000] [--unlock-code <u32>]\n"
            "  %s bridge [--listen-tcp 192.168.42.1:4800 | --listen-serial /dev/ttyGS0]\n"
            "            [--uart /dev/ttyS2] [--reset-gpio 375] [--multi-en-gpio 373 | --no-multi-en]\n"
            "            [--backend linux|rtos|dry-run] [--fallback-linux]\n"
            "  %s selfcheck\n",
            prog, prog, prog);
}

int main(int argc, char **argv)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* Do not set SA_RESTART so blocking syscalls wake cleanly */
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (argc < 2) {
        print_usage(argv[0]);
        return 2;
    }

    if (strcmp(argv[1], "inject") == 0) {
        return cmd_inject(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "bridge") == 0) {
        return cmd_bridge(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "selfcheck") == 0) {
        return cmd_selfcheck();
    }
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        print_usage(argv[0]);
        return 0;
    }

    fprintf(stderr, "Unknown subcommand: %s\n", argv[1]);
    print_usage(argv[0]);
    return 2;
}
