/*
 * SPDX-License-Identifier: MIT
 *
 * r5_fastboot_cli — Safe Sony A7R V Fastboot USB CLI for Milk-V Duo Linux.
 *
 * Portions derived from sony-a7r5-custom-firmware (tools/r5-slots/native,
 * MIT License, Copyright (c) 2026 Hearts-Ace and R5 firmware research
 * contributors). See THIRD_PARTY_NOTICES.md.
 *
 * Defaults to MODE_READONLY (rejects download: and flash:).
 * Write operations require explicit --allow-write-slots --expected-sha256 <64hex>
 * and only permit flash:nflasha2 immediately after a verified download: in the
 * same process.
 */
#define _POSIX_C_SOURCE 200809L

#include "fastboot_proto.h"
#include "sha256.h"
#include "usb_transport.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static volatile sig_atomic_t g_abort = 0;

static void handle_sig(int sig) {
    (void)sig;
    g_abort = 1;
}

static void sleep_ms_interruptible(unsigned int ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000U);
    ts.tv_nsec = (long)((ms % 1000U) * 1000000UL);
    while (!g_abort && nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [options] [cmd1 cmd2 ...]\n"
        "\n"
        "Options:\n"
        "  --configure-only             Set USB configuration 1 on 18d1:4ee0 and exit\n"
        "  --wait-ms <ms>               Poll up to <ms> for 18d1:4ee0 to appear (default: 0)\n"
        "  --timeout-ms <ms>            USB bulk transfer timeout in ms (default: 5000)\n"
        "  --check-darwin               Query getvar:version + oem darwin and validate quiescent WDT\n"
        "  --allow-write-slots          Enable MODE_WRITE_SLOTS (default: MODE_READONLY)\n"
        "  --expected-sha256 <64hex>    Required with --allow-write-slots; pins staged sparse image\n"
        "  --help                       Show this help message\n"
        "\n"
        "Read-only commands (default):\n"
        "  getvar:<var>, oem help, oem partition, oem cetus, oem darwin, oem dumpbrom,\n"
        "  oem dumpkey, oem partition dump nflasha*, upload:<path>, reboot\n",
        prog);
}

static int parse_uint_arg(const char *s, unsigned int *out) {
    if (s == NULL || s[0] == '\0') {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v > 3600000UL) {
        return -1;
    }
    *out = (unsigned int)v;
    return 0;
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sig;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);

    int configure_only = 0;
    int check_darwin = 0;
    int allow_write_slots = 0;
    const char *expected_sha256 = NULL;
    unsigned int wait_ms = 0U;
    unsigned int timeout_ms = R5_USB_DEFAULT_TIMEOUT_MS;

    int cmd_start = argc;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--configure-only") == 0) {
            configure_only = 1;
        } else if (strcmp(argv[i], "--check-darwin") == 0) {
            check_darwin = 1;
        } else if (strcmp(argv[i], "--allow-write-slots") == 0) {
            allow_write_slots = 1;
        } else if (strcmp(argv[i], "--expected-sha256") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Missing argument for --expected-sha256\n");
                return 2;
            }
            expected_sha256 = argv[++i];
        } else if (strcmp(argv[i], "--wait-ms") == 0) {
            if (i + 1 >= argc || parse_uint_arg(argv[i + 1], &wait_ms) != 0) {
                fprintf(stderr, "Invalid --wait-ms value\n");
                return 2;
            }
            i++;
        } else if (strcmp(argv[i], "--timeout-ms") == 0) {
            if (i + 1 >= argc || parse_uint_arg(argv[i + 1], &timeout_ms) != 0 || timeout_ms == 0U) {
                fprintf(stderr, "Invalid --timeout-ms value\n");
                return 2;
            }
            i++;
        } else if (strcmp(argv[i], "--") == 0) {
            cmd_start = i + 1;
            break;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 2;
        } else {
            cmd_start = i;
            break;
        }
    }

    if (allow_write_slots && expected_sha256 == NULL) {
        fprintf(stderr, "--allow-write-slots requires --expected-sha256 <64hex>\n");
        return 2;
    }
    if (!allow_write_slots && expected_sha256 != NULL) {
        fprintf(stderr, "--expected-sha256 requires --allow-write-slots\n");
        return 2;
    }
    if (configure_only && (allow_write_slots || check_darwin || cmd_start < argc)) {
        fprintf(stderr, "--configure-only cannot be combined with commands or write options\n");
        return 2;
    }
    if (!configure_only && !check_darwin && cmd_start >= argc) {
        print_usage(argv[0]);
        return 2;
    }

    fb_mode_t mode = allow_write_slots ? FB_MODE_WRITE_SLOTS : FB_MODE_READONLY;

    /* Pre-validate every command against the allowlist before touching USB. */
    for (int i = cmd_start; i < argc; i++) {
        if (!fb_command_allowed(mode, argv[i])) {
            fprintf(stderr, "Rejected command: %s\n", argv[i]);
            return 2;
        }
    }

    fb_session_t session;
    fb_session_init(&session, NULL, mode);
    fb_session_set_abort_flag(&session, &g_abort);
    session.timeout_ms = timeout_ms;
    if (allow_write_slots) {
        if (fb_session_set_expected_sha256(&session, expected_sha256) != 0) {
            fprintf(stderr, "Invalid or all-zero --expected-sha256 digest\n");
            fb_session_destroy(&session);
            return 2;
        }
    }

    usb_transport_t usb;
    int rc = usb_transport_open(&usb, configure_only, wait_ms);
    if (rc != USB_OK) {
        fprintf(stderr, "USB error: %s (%d)\n", usb_transport_strerror(rc), rc);
        fb_session_destroy(&session);
        return (rc == USB_ERR_NOT_FOUND || rc == USB_ERR_MULTIPLE) ? 3 : 4;
    }

    if (configure_only) {
        fb_session_destroy(&session);
        return 0;
    }

    session.usb = &usb;
    int exit_code = 0;

    if (check_darwin) {
        char capture[4096];
        fb_wdt_sample_t samples[2];
        fb_session_set_capture(&session, capture, sizeof(capture));
        if (fb_execute_command(&session, "getvar:version") != 0 ||
            fb_execute_command(&session, "oem darwin") != 0) {
            exit_code = 5;
        } else {
            fb_wdt_status_t st = fb_parse_darwin_watchdog(capture, &samples[0]);
            if (st == WDT_STATUS_DISABLED) {
                printf("DARWIN_WDT status=disabled counters=%s reloads=%s\n",
                       samples[0].counters_hex, samples[0].reloads_hex);
            } else if (st == WDT_STATUS_ZERO_PROVISIONAL) {
                /* Provisional 00000000 state: wait 1.2s and verify second sample is identical */
                sleep_ms_interruptible(1200U);
                fb_session_set_capture(&session, capture, sizeof(capture));
                if (g_abort || fb_execute_command(&session, "oem darwin") != 0) {
                    exit_code = 5;
                } else {
                    (void)fb_parse_darwin_watchdog(capture, &samples[1]);
                    if (fb_wdt_samples_stable(samples, 2U)) {
                        printf("DARWIN_WDT status=zero_stable counters=%s reloads=%s\n",
                               samples[1].counters_hex, samples[1].reloads_hex);
                    } else {
                        fprintf(stderr,
                                "DARWIN_WDT UNSTABLE sample0=(%s/%s) sample1=(%s/%s)\n",
                                samples[0].counters_hex, samples[0].reloads_hex,
                                samples[1].counters_hex, samples[1].reloads_hex);
                        exit_code = 6;
                    }
                }
            } else {
                fprintf(stderr, "DARWIN_WDT UNSAFE status=%d counters=%s reloads=%s\n",
                        (int)st, samples[0].counters_hex, samples[0].reloads_hex);
                exit_code = 6;
            }
        }
        fb_session_set_capture(&session, NULL, 0U);
    }

    for (int i = cmd_start; exit_code == 0 && i < argc; i++) {
        if (fb_execute_command(&session, argv[i]) != 0) {
            if (session.last_error == FB_ERR_NO_SPACE) {
                exit_code = 7;
            } else if (session.last_error == FB_ERR_ABORTED) {
                exit_code = 130;
            } else {
                exit_code = 5;
            }
        }
    }

    usb_transport_close(&usb);
    fb_session_destroy(&session);
    return exit_code;
}
