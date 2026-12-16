/*
 * SPDX-License-Identifier: MIT
 *
 * Fastboot protocol state machine, strict command allowlist, SHA-256 pinned
 * sparse download/flash guard, and 'oem darwin' watchdog quiescent checker.
 *
 * Portions derived from sony-a7r5-custom-firmware (tools/r5-slots/native,
 * MIT License, Copyright (c) 2026 Hearts-Ace and R5 firmware research
 * contributors). See THIRD_PARTY_NOTICES.md.
 */
#define _POSIX_C_SOURCE 200809L

#include "fastboot_proto.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- Generic usb_transport dispatch helpers ---- */

void usb_transport_close(usb_transport_t *t) {
    if (t != NULL && t->ops != NULL && t->ops->close != NULL) {
        t->ops->close(t);
    }
}

int usb_transport_bulk_write(usb_transport_t *t, const uint8_t *buf, size_t len,
                             unsigned int timeout_ms, size_t *transferred) {
    if (t == NULL || t->ops == NULL || t->ops->bulk_write == NULL) {
        return USB_ERR_INVALID;
    }
    return t->ops->bulk_write(t, buf, len, timeout_ms, transferred);
}

int usb_transport_bulk_read(usb_transport_t *t, uint8_t *buf, size_t len,
                            unsigned int timeout_ms, size_t *transferred) {
    if (t == NULL || t->ops == NULL || t->ops->bulk_read == NULL) {
        return USB_ERR_INVALID;
    }
    return t->ops->bulk_read(t, buf, len, timeout_ms, transferred);
}

const char *usb_transport_strerror(int err) {
    switch (err) {
        case USB_OK:            return "ok";
        case USB_ERR_NOT_FOUND: return "fastboot device 18d1:4ee0 not found";
        case USB_ERR_MULTIPLE:  return "multiple 18d1:4ee0 targets detected";
        case USB_ERR_OPEN:      return "failed to open USB device";
        case USB_ERR_CONFIG:    return "failed to set USB configuration 1";
        case USB_ERR_CLAIM:     return "failed to claim Fastboot USB interface";
        case USB_ERR_ENDPOINTS: return "missing Fastboot Bulk IN/OUT endpoints";
        case USB_ERR_IO:        return "USB bulk I/O error";
        case USB_ERR_TIMEOUT:   return "USB bulk transfer timeout";
        case USB_ERR_INVALID:   return "invalid USB transport argument";
        default:                return "unknown USB error";
    }
}

/* ---- Session initialization ---- */

void fb_session_init(fb_session_t *s, usb_transport_t *usb, fb_mode_t mode) {
    memset(s, 0, sizeof(*s));
    s->usb = usb;
    s->mode = mode;
    s->timeout_ms = R5_USB_DEFAULT_TIMEOUT_MS;
    s->log_out = stdout;
    s->err_out = stderr;
}

void fb_session_set_capture(fb_session_t *s, char *buf, size_t cap) {
    s->reply_capture = buf;
    s->reply_capture_cap = cap;
    s->reply_capture_len = 0;
    if (buf != NULL && cap > 0U) {
        buf[0] = '\0';
    }
}

int fb_session_set_expected_sha256(fb_session_t *s, const char *hex) {
    static const char ZERO_HASH[SHA256_HEX_LEN] =
        "0000000000000000000000000000000000000000000000000000000000000000";

    if (s == NULL || !sha256_is_valid_hex(hex)) {
        return -1;
    }
    if (sha256_hex_equal(hex, ZERO_HASH)) {
        return -1;
    }
    memcpy(s->expected_sha256, hex, SHA256_HEX_LEN);
    s->has_expected_sha256 = 1;
    return 0;
}

/* ---- Strict command allowlist ---- */

static int has_control_chars(const char *s, size_t *out_len) {
    size_t n = 0;
    while (s[n] != '\0') {
        unsigned char c = (unsigned char)s[n];
        if (c < 0x20U || c == 0x7fU) {
            return 1;
        }
        n++;
        if (n > 4096U) {
            return 1;
        }
    }
    if (out_len != NULL) {
        *out_len = n;
    }
    return 0;
}

int fb_command_allowed(fb_mode_t mode, const char *arg) {
    size_t len = 0;
    if (arg == NULL || arg[0] == '\0' || has_control_chars(arg, &len)) {
        return 0;
    }

    if (mode == FB_MODE_READONLY) {
        return (strncmp(arg, "getvar:", 7) == 0 && arg[7] != '\0') ||
               strcmp(arg, "oem help") == 0 ||
               strcmp(arg, "oem partition") == 0 ||
               strcmp(arg, "oem cetus") == 0 ||
               strcmp(arg, "oem cetus dumpbrom") == 0 ||
               strcmp(arg, "oem cetus dumpnor") == 0 ||
               (strncmp(arg, "oem cetus dumpnor:", 18) == 0 && arg[18] != '\0') ||
               strcmp(arg, "oem darwin") == 0 ||
               strcmp(arg, "oem dumpbrom") == 0 ||
               strncmp(arg, "oem partition dump nflasha", 26) == 0 ||
               (strncmp(arg, "upload:", 7) == 0 && arg[7] != '\0') ||
               strcmp(arg, "reboot") == 0;
    }

    if (mode == FB_MODE_WRITE_SLOTS) {
        return (strncmp(arg, "getvar:", 7) == 0 && arg[7] != '\0') ||
               strcmp(arg, "oem partition") == 0 ||
               strcmp(arg, "oem darwin") == 0 ||
               strcmp(arg, "oem partition dump nflasha2") == 0 ||
               strcmp(arg, "oem partition dump nflasha 0 0x80") == 0 ||
               strcmp(arg, "oem partition dump nflasha 0xc000 0xa000") == 0 ||
               strcmp(arg, "oem dumpbrom") == 0 ||
               (strncmp(arg, "upload:", 7) == 0 && arg[7] != '\0') ||
               (strncmp(arg, "download:", 9) == 0 && arg[9] != '\0') ||
               strcmp(arg, "flash:nflasha2") == 0 ||
               strcmp(arg, "reboot") == 0;
    }

    return 0;
}

/* ---- Helpers ---- */

static void capture_append(fb_session_t *s, const char *prefix, const uint8_t *data, size_t n) {
    if (s->reply_capture == NULL || s->reply_capture_cap == 0U) {
        return;
    }
    size_t plen = strlen(prefix);
    size_t avail = (s->reply_capture_cap - 1U) - s->reply_capture_len;
    if (avail == 0U) {
        return;
    }
    size_t take_p = plen < avail ? plen : avail;
    memcpy(s->reply_capture + s->reply_capture_len, prefix, take_p);
    s->reply_capture_len += take_p;
    avail -= take_p;

    size_t take_d = n < avail ? n : avail;
    if (take_d > 0U) {
        memcpy(s->reply_capture + s->reply_capture_len, data, take_d);
        s->reply_capture_len += take_d;
        avail -= take_d;
    }
    if (avail > 0U) {
        s->reply_capture[s->reply_capture_len++] = '\n';
    }
    s->reply_capture[s->reply_capture_len] = '\0';
}

static int write_all_fd(int fd, const uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, buf + done, len - done);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (w == 0) {
            return -1;
        }
        done += (size_t)w;
    }
    return 0;
}

static int load_and_verify_staged(fb_session_t *s, const char *path) {
    FILE *err = s->err_out ? s->err_out : stderr;
    FILE *out = s->log_out ? s->log_out : stdout;

    if (s->mode != FB_MODE_WRITE_SLOTS || !s->has_expected_sha256) {
        fprintf(err, "Download rejected: MODE_WRITE_SLOTS with pinned SHA-256 required\n");
        return -1;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(err, "download input %s: %s\n", path, strerror(errno));
        return -1;
    }

    size_t total = 0;
    for (;;) {
        if (total == FB_MAX_STAGED_SIZE) {
            uint8_t extra = 0;
            ssize_t r = read(fd, &extra, 1U);
            if (r < 0 && errno == EINTR) {
                continue;
            }
            if (r != 0) {
                fprintf(err, "Staged image exceeds %lu bytes\n", FB_MAX_STAGED_SIZE);
                close(fd);
                return -1;
            }
            break;
        }
        ssize_t r = read(fd, s->staged + total, FB_MAX_STAGED_SIZE - total);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(err, "Failed reading %s: %s\n", path, strerror(errno));
            close(fd);
            return -1;
        }
        if (r == 0) {
            break;
        }
        total += (size_t)r;
    }
    close(fd);

    if (total == 0U) {
        fprintf(err, "Staged image %s is empty\n", path);
        return -1;
    }
    s->staged_size = total;

    uint8_t digest[SHA256_DIGEST_LEN];
    char actual_hex[SHA256_HEX_LEN];
    sha256_buffer(s->staged, s->staged_size, digest);
    sha256_to_hex(digest, actual_hex);

    if (!sha256_hex_equal(actual_hex, s->expected_sha256)) {
        fprintf(err, "Rejected staged image hash %s (expected %s)\n",
                actual_hex, s->expected_sha256);
        s->staged_size = 0;
        return -1;
    }

    fprintf(out, "APPROVED_SPARSE %zu bytes SHA256 %s\n", s->staged_size, actual_hex);
    fflush(out);
    return 0;
}

static int parse_data_length(const uint8_t *pkt, size_t pkt_len, unsigned long *out_len) {
    if (pkt_len != 12U || memcmp(pkt, "DATA", 4) != 0) {
        return -1;
    }
    char hex[9];
    for (size_t i = 0; i < 8U; i++) {
        unsigned char c = pkt[4U + i];
        if (!isxdigit(c)) {
            return -1;
        }
        hex[i] = (char)c;
    }
    hex[8] = '\0';
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(hex, &end, 16);
    if (errno != 0 || end != hex + 8) {
        return -1;
    }
    *out_len = v;
    return 0;
}

/* ---- Protocol execution ---- */

int fb_execute_command(fb_session_t *s, const char *arg) {
    if (s == NULL || s->usb == NULL || arg == NULL) {
        return -1;
    }
    FILE *out = s->log_out ? s->log_out : stdout;
    FILE *err = s->err_out ? s->err_out : stderr;

    if (!fb_command_allowed(s->mode, arg)) {
        fprintf(err, "Rejected command: %s\n", arg);
        return -1;
    }

    if (strcmp(arg, "flash:nflasha2") == 0) {
        if (s->mode != FB_MODE_WRITE_SLOTS || !s->has_expected_sha256 || !s->download_approved) {
            fprintf(err, "No approved download in this process\n");
            return -1;
        }
    }

    /* Approval is single-use and only valid for the immediately following flash:nflasha2. */
    s->download_approved = 0;

    char download_cmd[32];
    int is_download = (strncmp(arg, "download:", 9) == 0);
    int is_upload   = (strncmp(arg, "upload:", 7) == 0);
    int pending_download_data = is_download;

    if (is_download) {
        if (load_and_verify_staged(s, arg + 9) != 0) {
            return -1;
        }
        snprintf(download_cmd, sizeof(download_cmd), "download:%08lx",
                 (unsigned long)s->staged_size);
    }

    const char *wire_cmd = is_download ? download_cmd : (is_upload ? "upload" : arg);
    fprintf(out, "COMMAND %s\n", wire_cmd);
    fflush(out);

    size_t written = 0;
    int wrc = usb_transport_bulk_write(s->usb, (const uint8_t *)wire_cmd, strlen(wire_cmd),
                                       s->timeout_ms, &written);
    if (wrc != USB_OK || written != strlen(wire_cmd)) {
        fprintf(err, "USB write command failed: %s\n", usb_transport_strerror(wrc));
        return -1;
    }

    unsigned long saved_bytes = 0;
    const char *saved_path = NULL;
    static uint8_t io_buf[FB_CHUNK_SIZE + 1U];

    for (int replies = 0; replies < FB_MAX_REPLIES; replies++) {
        size_t n = 0;
        int rrc = usb_transport_bulk_read(s->usb, io_buf, 64U, s->timeout_ms, &n);
        if (rrc != USB_OK) {
            fprintf(err, "USB read reply failed: %s\n", usb_transport_strerror(rrc));
            return -1;
        }
        if (n < 4U) {
            fprintf(err, "Short response %zu\n", n);
            return -1;
        }
        io_buf[n] = '\0';

        fprintf(out, "REPLY %.*s\n", (int)n, (const char *)io_buf);
        fflush(out);
        capture_append(s, "REPLY ", io_buf, n);

        if (memcmp(io_buf, "OKAY", 4) == 0) {
            if (is_download) {
                if (pending_download_data) {
                    fprintf(err, "Download OKAY before complete DATA transfer\n");
                    return -1;
                }
                s->download_approved = 1;
            }
            if (saved_path != NULL) {
                fprintf(out, "SAVED %lu bytes %s\n", saved_bytes, saved_path);
                fflush(out);
            }
            return 0;
        }

        if (memcmp(io_buf, "FAIL", 4) == 0) {
            return -1;
        }

        if (memcmp(io_buf, "INFO", 4) == 0) {
            continue;
        }

        if (memcmp(io_buf, "DATA", 4) == 0 && pending_download_data) {
            unsigned long wanted = 0;
            if (parse_data_length(io_buf, n, &wanted) != 0 || wanted != (unsigned long)s->staged_size) {
                fprintf(err, "Unexpected download length\n");
                return -1;
            }
            size_t pos = 0;
            while (pos < s->staged_size) {
                size_t chunk = s->staged_size - pos;
                if (chunk > FB_CHUNK_SIZE) {
                    chunk = FB_CHUNK_SIZE;
                }
                size_t sent = 0;
                int drc = usb_transport_bulk_write(s->usb, s->staged + pos, chunk,
                                                   s->timeout_ms, &sent);
                if (drc != USB_OK || sent != chunk) {
                    fprintf(err, "Download bulk write failed: %s\n", usb_transport_strerror(drc));
                    return -1;
                }
                pos += sent;
            }
            pending_download_data = 0;
            continue;
        }

        if (memcmp(io_buf, "DATA", 4) == 0 && is_upload && saved_path == NULL) {
            unsigned long total = 0;
            if (parse_data_length(io_buf, n, &total) != 0 ||
                total == 0UL || total > FB_MAX_UPLOAD_SIZE) {
                fprintf(err, "Invalid upload DATA length\n");
                return -1;
            }
            const char *dest = arg + 7;
            int fd = open(dest, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd < 0) {
                fprintf(err, "output %s: %s\n", dest, strerror(errno));
                return -1;
            }
            unsigned long done = 0;
            unsigned long next_progress = FB_PROGRESS_INTERVAL;
            while (done < total) {
                size_t want = (size_t)(total - done);
                if (want > FB_CHUNK_SIZE) {
                    want = FB_CHUNK_SIZE;
                }
                size_t got = 0;
                int urc = usb_transport_bulk_read(s->usb, io_buf, want, s->timeout_ms, &got);
                if (urc != USB_OK || got == 0U || got > want) {
                    fprintf(err, "Upload bulk read failed: %s\n", usb_transport_strerror(urc));
                    close(fd);
                    return -1;
                }
                if (write_all_fd(fd, io_buf, got) != 0) {
                    fprintf(err, "Write failed for %s: %s\n", dest, strerror(errno));
                    close(fd);
                    return -1;
                }
                done += (unsigned long)got;
                if (done >= next_progress) {
                    fprintf(out, "PROGRESS %lu/%lu bytes %s\n", done, total, dest);
                    fflush(out);
                    next_progress += FB_PROGRESS_INTERVAL;
                }
            }
            if (fsync(fd) != 0) {
                fprintf(err, "fsync failed for %s: %s\n", dest, strerror(errno));
                close(fd);
                return -1;
            }
            if (close(fd) != 0) {
                fprintf(err, "close failed for %s: %s\n", dest, strerror(errno));
                return -1;
            }
            saved_bytes = done;
            saved_path = dest;
            continue;
        }

        fprintf(err, "Unexpected response\n");
        return -1;
    }

    fprintf(err, "Exceeded max reply count (%d)\n", FB_MAX_REPLIES);
    return -1;
}

/* ---- 'oem darwin' watchdog quiescent parser ---- */

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static int parse_hex_bytes(const char *p, uint8_t *out, size_t count) {
    for (size_t i = 0; i < count; i++) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        int hi = hex_nibble(p[0]);
        int lo = hex_nibble(p[1]);
        if (hi < 0 || lo < 0) {
            return -1;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
        p += 2;
    }
    return 0;
}

fb_wdt_status_t fb_parse_darwin_watchdog(const char *output, fb_wdt_sample_t *out) {
    fb_wdt_sample_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.status = WDT_STATUS_PARSE_ERROR;

    if (output == NULL) {
        if (out != NULL) *out = tmp;
        return WDT_STATUS_PARSE_ERROR;
    }

    int counters_matches = 0;
    int reloads_matches = 0;

    const char *p = output;
    while (*p != '\0') {
        const char *c_tag = strstr(p, "INFOcounters @200026fc:");
        if (c_tag == NULL) {
            break;
        }
        const char *val = c_tag + strlen("INFOcounters @200026fc:");
        if (parse_hex_bytes(val, tmp.counters, 4U) == 0) {
            counters_matches++;
        }
        p = val;
    }

    p = output;
    while (*p != '\0') {
        const char *r_tag = strstr(p, "INFOreloads");
        if (r_tag == NULL) {
            break;
        }
        const char *q = r_tag + strlen("INFOreloads");
        if (*q != ' ') {
            p = q;
            continue;
        }
        while (*q == ' ') {
            q++;
        }
        if (strncmp(q, "@2000003c:", 10) == 0) {
            const char *val = q + 10;
            if (parse_hex_bytes(val, tmp.reloads, 3U) == 0) {
                reloads_matches++;
            }
            p = val;
        } else {
            p = q;
        }
    }

    if (counters_matches != 1 || reloads_matches != 1) {
        if (out != NULL) *out = tmp;
        return WDT_STATUS_PARSE_ERROR;
    }

    snprintf(tmp.counters_hex, sizeof(tmp.counters_hex), "%02x%02x%02x%02x",
             tmp.counters[0], tmp.counters[1], tmp.counters[2], tmp.counters[3]);
    snprintf(tmp.reloads_hex, sizeof(tmp.reloads_hex), "%02x%02x%02x",
             tmp.reloads[0], tmp.reloads[1], tmp.reloads[2]);

    int all_ff = (tmp.counters[0] == 0xffU && tmp.counters[1] == 0xffU &&
                  tmp.counters[2] == 0xffU && tmp.counters[3] == 0xffU);
    int all_00 = (tmp.counters[0] == 0x00U && tmp.counters[1] == 0x00U &&
                  tmp.counters[2] == 0x00U && tmp.counters[3] == 0x00U);

    int reloads_ok = 1;
    for (size_t i = 0; i < 3U; i++) {
        if (tmp.reloads[i] != 0x00U && tmp.reloads[i] != 0x0aU) {
            reloads_ok = 0;
            break;
        }
    }

    if (!reloads_ok || (!all_ff && !all_00)) {
        tmp.status = WDT_STATUS_ACTIVE_OR_UNKNOWN;
    } else if (all_ff) {
        tmp.status = WDT_STATUS_DISABLED;
    } else {
        tmp.status = WDT_STATUS_ZERO_PROVISIONAL;
    }

    if (out != NULL) {
        *out = tmp;
    }
    return tmp.status;
}

int fb_wdt_samples_stable(const fb_wdt_sample_t *samples, size_t count) {
    if (samples == NULL || count == 0U) {
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        if (samples[i].status != WDT_STATUS_DISABLED &&
            samples[i].status != WDT_STATUS_ZERO_PROVISIONAL) {
            return 0;
        }
        if (i > 0U) {
            if (memcmp(samples[i].counters, samples[0].counters, 4U) != 0 ||
                memcmp(samples[i].reloads, samples[0].reloads, 3U) != 0) {
                return 0;
            }
        }
    }
    if (samples[0].status == WDT_STATUS_ZERO_PROVISIONAL && count < 2U) {
        return 0;
    }
    return 1;
}
