/* SPDX-License-Identifier: MIT */
#ifndef R5_FASTBOOT_PROTO_H
#define R5_FASTBOOT_PROTO_H

#include "sha256.h"
#include "sha512.h"
#include "usb_transport.h"

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define FB_MAX_STAGED_SIZE         524288UL      /* 512 KiB max sparse image */
#define FB_MAX_UPLOAD_SIZE         2147483648UL  /* 2 GiB max dump */
#define FB_UPLOAD_MIN_FREE_MARGIN  (16ULL * 1024ULL * 1024ULL) /* 16 MiB free-space safety margin */
#define FB_MAX_REPLIES             256
#define FB_CHUNK_SIZE              65536U
#define FB_STATUS_READ_SIZE        512U          /* >= USB 2.0 HS wMaxPacketSize to avoid -EOVERFLOW */
#define FB_PROGRESS_INTERVAL       (64UL * 1024UL * 1024UL)

#define FB_ERR_NONE                0
#define FB_ERR_GENERIC            -1
#define FB_ERR_NO_SPACE           -2
#define FB_ERR_ABORTED            -3

typedef enum {
    FB_MODE_READONLY = 0,
    FB_MODE_WRITE_SLOTS = 1
} fb_mode_t;

typedef enum {
    WDT_STATUS_DISABLED = 0,      /* counters=ffffffff, reloads in {0, 10} */
    WDT_STATUS_ZERO_PROVISIONAL,  /* counters=00000000, reloads in {0, 10}; needs repeated samples */
    WDT_STATUS_ACTIVE_OR_UNKNOWN, /* active/unrecognized counter or reload state */
    WDT_STATUS_PARSE_ERROR        /* missing or duplicate INFOcounters/INFOreloads lines */
} fb_wdt_status_t;

typedef struct {
    fb_wdt_status_t status;
    uint8_t         counters[4];
    uint8_t         reloads[3];
    char            counters_hex[9];
    char            reloads_hex[7];
} fb_wdt_sample_t;

typedef struct {
    usb_transport_t *usb;
    fb_mode_t        mode;
    int              has_expected_sha256;
    char             expected_sha256[SHA256_HEX_LEN];
    int              download_approved;
    unsigned int     timeout_ms;
    FILE            *log_out;
    FILE            *err_out;
    char            *reply_capture;
    size_t           reply_capture_cap;
    size_t           reply_capture_len;
    uint8_t               *staged;
    size_t                 staged_size;
    uint8_t               *io_buf;
    size_t                 io_buf_cap;
    volatile sig_atomic_t *abort_flag;
    int                    last_error;
    uint64_t               min_free_margin;
    unsigned long          last_upload_bytes;
    char                   last_upload_sha256[SHA256_HEX_LEN];
    char                   last_upload_sha512[SHA512_HEX_LEN];
} fb_session_t;

/* Initialize a Fastboot session (defaults to FB_MODE_READONLY). */
void fb_session_init(fb_session_t *s, usb_transport_t *usb, fb_mode_t mode);

/* Release heap buffers owned by a Fastboot session. */
void fb_session_destroy(fb_session_t *s);

/* Attach an optional signal-set abort flag to interrupt uploads and clean up .part files. */
void fb_session_set_abort_flag(fb_session_t *s, volatile sig_atomic_t *flag);

/* Attach an optional buffer to capture REPLY lines for inspection (e.g. oem darwin). */
void fb_session_set_capture(fb_session_t *s, char *buf, size_t cap);

/* Pin the expected SHA-256 hex digest for MODE_WRITE_SLOTS. Returns 0 on success, -1 on invalid/zero hash. */
int fb_session_set_expected_sha256(fb_session_t *s, const char *hex);

/* Strict command allowlist validator. Returns 1 if allowed in mode, 0 otherwise. */
int fb_command_allowed(fb_mode_t mode, const char *arg);

/* Execute a single Fastboot CLI command argument (enforces allowlist and write-slots invariants). */
int fb_execute_command(fb_session_t *s, const char *arg);

/* Parse 'oem darwin' Fastboot output and classify watchdog quiescent state. */
fb_wdt_status_t fb_parse_darwin_watchdog(const char *output, fb_wdt_sample_t *out);

/* Verify repeated watchdog samples are quiescent and unchanged across observations.
 * For WDT_STATUS_ZERO_PROVISIONAL, requires count >= 2 matching samples.
 */
int fb_wdt_samples_stable(const fb_wdt_sample_t *samples, size_t count);

#endif /* R5_FASTBOOT_PROTO_H */
