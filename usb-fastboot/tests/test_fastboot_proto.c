/*
 * SPDX-License-Identifier: MIT
 *
 * Host unit tests for Milk-V Duo Sony A7R V Fastboot USB protocol & safety layer.
 * Builds cleanly on macOS and Linux with -Wall -Wextra -Werror using a mock USB transport.
 */
#define _POSIX_C_SOURCE 200809L

#include "fastboot_proto.h"
#include "sha256.h"
#include "sha512.h"
#include "usb_transport.h"

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_passed = 0;
static int g_failed = 0;

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __func__, __LINE__, #cond); \
        g_failed++; \
        return; \
    } \
} while (0)

#define ASSERT_EQ_INT(a, b) do { \
    long long _a = (long long)(a); \
    long long _b = (long long)(b); \
    if (_a != _b) { \
        fprintf(stderr, "FAIL [%s:%d]: %s (%lld) != %s (%lld)\n", \
                __func__, __LINE__, #a, _a, #b, _b); \
        g_failed++; \
        return; \
    } \
} while (0)

#define ASSERT_STREQ(a, b) do { \
    if (strcmp((a), (b)) != 0) { \
        fprintf(stderr, "FAIL [%s:%d]: \"%s\" != \"%s\"\n", \
                __func__, __LINE__, (a), (b)); \
        g_failed++; \
        return; \
    } \
} while (0)

#define RUN_TEST(fn) do { \
    int _before = g_failed; \
    fn(); \
    if (g_failed == _before) { \
        g_passed++; \
        printf("PASS %s\n", #fn); \
    } \
} while (0)

/* ---- Mock USB transport ---- */

#define MOCK_MAX_PACKETS 64
#define MOCK_MAX_BUF     65536

typedef struct {
    const uint8_t *data;
    size_t         len;
    int            err;
} mock_pkt_t;

typedef struct {
    mock_pkt_t rx_pkts[MOCK_MAX_PACKETS];
    size_t     rx_count;
    size_t     rx_index;

    uint8_t    tx_buf[MOCK_MAX_BUF];
    size_t     tx_len;
    size_t     tx_calls;
    int        tx_err;
} mock_usb_t;

static int mock_bulk_write(usb_transport_t *t, const uint8_t *buf, size_t len,
                           unsigned int timeout_ms, size_t *transferred) {
    (void)timeout_ms;
    mock_usb_t *m = (mock_usb_t *)t->ctx;
    m->tx_calls++;
    if (m->tx_err != USB_OK) {
        if (transferred) *transferred = 0;
        return m->tx_err;
    }
    if (m->tx_len + len <= sizeof(m->tx_buf)) {
        memcpy(m->tx_buf + m->tx_len, buf, len);
        m->tx_len += len;
    }
    if (transferred) *transferred = len;
    return USB_OK;
}

static int mock_bulk_read(usb_transport_t *t, uint8_t *buf, size_t len,
                          unsigned int timeout_ms, size_t *transferred) {
    (void)timeout_ms;
    mock_usb_t *m = (mock_usb_t *)t->ctx;
    if (m->rx_index >= m->rx_count) {
        if (transferred) *transferred = 0;
        return USB_ERR_TIMEOUT;
    }
    mock_pkt_t p = m->rx_pkts[m->rx_index++];
    if (p.err != USB_OK) {
        if (transferred) *transferred = 0;
        return p.err;
    }
    size_t take = p.len < len ? p.len : len;
    if (take > 0) {
        memcpy(buf, p.data, take);
    }
    if (transferred) *transferred = take;
    return USB_OK;
}

static void mock_close(usb_transport_t *t) {
    (void)t;
}

static const usb_transport_ops_t MOCK_OPS = {
    .bulk_write = mock_bulk_write,
    .bulk_read  = mock_bulk_read,
    .close      = mock_close,
};

static void mock_init(mock_usb_t *m, usb_transport_t *t) {
    memset(m, 0, sizeof(*m));
    memset(t, 0, sizeof(*t));
    t->ops = &MOCK_OPS;
    t->ctx = m;
}

static void mock_push_str(mock_usb_t *m, const char *s) {
    if (m->rx_count < MOCK_MAX_PACKETS) {
        m->rx_pkts[m->rx_count].data = (const uint8_t *)s;
        m->rx_pkts[m->rx_count].len  = strlen(s);
        m->rx_pkts[m->rx_count].err  = USB_OK;
        m->rx_count++;
    }
}

static void mock_push_bytes(mock_usb_t *m, const uint8_t *b, size_t len) {
    if (m->rx_count < MOCK_MAX_PACKETS) {
        m->rx_pkts[m->rx_count].data = b;
        m->rx_pkts[m->rx_count].len  = len;
        m->rx_pkts[m->rx_count].err  = USB_OK;
        m->rx_count++;
    }
}

static FILE *open_devnull(void) {
    FILE *f = fopen("/dev/null", "w");
    return f ? f : stderr;
}

static int write_temp_file(char *tmpl, const uint8_t *data, size_t len) {
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, data + done, len - done);
        if (w <= 0) {
            close(fd);
            unlink(tmpl);
            return -1;
        }
        done += (size_t)w;
    }
    close(fd);
    return 0;
}

/* ---- Tests ---- */

static void test_sha256_vectors(void) {
    uint8_t dig[SHA256_DIGEST_LEN];
    char hex[SHA256_HEX_LEN];

    /* Vector 1: empty string */
    sha256_buffer(NULL, 0, dig);
    sha256_to_hex(dig, hex);
    ASSERT_STREQ(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    /* Vector 2: "abc" */
    sha256_buffer((const uint8_t *)"abc", 3, dig);
    sha256_to_hex(dig, hex);
    ASSERT_STREQ(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    /* Vector 3: two-block NIST message */
    const char *v3 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha256_buffer((const uint8_t *)v3, strlen(v3), dig);
    sha256_to_hex(dig, hex);
    ASSERT_STREQ(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    /* Vector 4: streaming 1,000,000 'a' bytes in irregular chunks */
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    uint8_t block[1000];
    memset(block, 'a', sizeof(block));
    for (int i = 0; i < 1000; i++) {
        sha256_update(&ctx, block, 13);
        sha256_update(&ctx, block + 13, 987);
    }
    sha256_final(&ctx, dig);
    sha256_to_hex(dig, hex);
    ASSERT_STREQ(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    /* Hex validators */
    ASSERT_EQ_INT(sha256_is_valid_hex(hex), 1);
    ASSERT_EQ_INT(sha256_hex_equal(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"), 1);
    ASSERT_EQ_INT(sha256_hex_equal(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), 0);
    ASSERT_EQ_INT(sha256_is_valid_hex("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"), 0);
    ASSERT_EQ_INT(sha256_is_valid_hex("short"), 0);
}

static void test_readonly_allowlist(void) {
    /* Allowed read-only commands */
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "getvar:version"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "getvar:max-download-size"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem help"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem partition"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem cetus"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem darwin"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem dumpbrom"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem dumpkey"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem partition dump nflasha2"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem partition dump nflasha 0 0x80"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem partition dump nflasha 0xc000 0xa000"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "upload:/tmp/dump.bin"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "upload:relative.bin"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "reboot"), 1);

    /* Strictly rejected in MODE_READONLY */
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "flash:nflasha2"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "flash:nflasha6"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "download:/tmp/patch.sparse.img"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "download:00001000"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "erase:nflasha2"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem poke 0x2000003c 0"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem peek 0x2000003c"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "oem wdt disable"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "boot"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "continue"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "getvar:"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "upload:"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, ""), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, NULL), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_READONLY, "reboot\nflash:nflasha2"), 0);
}

static void test_write_slots_allowlist(void) {
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "download:/tmp/patch.sparse.img"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "flash:nflasha2"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "oem darwin"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "oem partition dump nflasha2"), 1);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "reboot"), 1);

    /* Never permit writing other partitions or arbitrary oem commands */
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "flash:nflasha"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "flash:nflasha6"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "flash:boot"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "erase:nflasha2"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "oem poke 0 0"), 0);
    ASSERT_EQ_INT(fb_command_allowed(FB_MODE_WRITE_SLOTS, "download:"), 0);
}

static void test_mock_info_okay_fail_and_upload(void) {
    mock_usb_t m;
    usb_transport_t t;
    mock_init(&m, &t);

    FILE *nul = open_devnull();
    fb_session_t s;
    fb_session_init(&s, &t, FB_MODE_READONLY);
    s.log_out = nul;
    s.err_out = nul;

    char cap[1024];
    fb_session_set_capture(&s, cap, sizeof(cap));

    /* INFO + INFO + OKAY */
    mock_push_str(&m, "INFOnflasha2 0000c000 0000a000 fat");
    mock_push_str(&m, "INFOdone");
    mock_push_str(&m, "OKAY");
    ASSERT_EQ_INT(fb_execute_command(&s, "oem partition"), 0);
    ASSERT_TRUE(strstr(cap, "INFOnflasha2 0000c000 0000a000 fat") != NULL);
    ASSERT_TRUE(strstr(cap, "REPLY OKAY") != NULL);

    /* FAIL response */
    mock_init(&m, &t);
    mock_push_str(&m, "FAILunsupported");
    ASSERT_EQ_INT(fb_execute_command(&s, "getvar:nonexistent"), -1);

    /* Short response (< 4 bytes) */
    mock_init(&m, &t);
    mock_push_str(&m, "OK");
    ASSERT_EQ_INT(fb_execute_command(&s, "getvar:version"), -1);

    /* Upload multi-chunk test */
    uint8_t payload[64];
    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)(i ^ 0x5aU);
    }

    char tmpl[] = "/tmp/r5_fb_upload_test_XXXXXX";
    int tmpfd = mkstemp(tmpl);
    ASSERT_TRUE(tmpfd >= 0);
    close(tmpfd);
    unlink(tmpl); /* O_EXCL requires file not to exist yet */

    mock_init(&m, &t);
    mock_push_str(&m, "DATA00000040");
    mock_push_bytes(&m, payload, 20);
    mock_push_bytes(&m, payload + 20, 44);
    mock_push_str(&m, "OKAY");

    char upload_arg[128];
    snprintf(upload_arg, sizeof(upload_arg), "upload:%s", tmpl);
    ASSERT_EQ_INT(fb_execute_command(&s, upload_arg), 0);

    /* Verify exact bytes and 0600 permissions */
    struct stat st;
    ASSERT_EQ_INT(stat(tmpl, &st), 0);
    ASSERT_EQ_INT(st.st_size, 64);
    ASSERT_EQ_INT(st.st_mode & 0777, 0600);

    uint8_t readback[64];
    int rfd = open(tmpl, O_RDONLY);
    ASSERT_TRUE(rfd >= 0);
    ASSERT_EQ_INT(read(rfd, readback, sizeof(readback)), 64);
    close(rfd);
    ASSERT_EQ_INT(memcmp(readback, payload, sizeof(payload)), 0);

    /* O_EXCL must refuse overwriting existing file */
    mock_init(&m, &t);
    mock_push_str(&m, "DATA00000040");
    mock_push_bytes(&m, payload, 64);
    mock_push_str(&m, "OKAY");
    ASSERT_EQ_INT(fb_execute_command(&s, upload_arg), -1);

    unlink(tmpl);
    fb_session_destroy(&s);
    if (nul != stderr) fclose(nul);
}

static void test_write_slots_sha256_pinning_and_state_machine(void) {
    uint8_t sparse_data[128];
    for (size_t i = 0; i < sizeof(sparse_data); i++) {
        sparse_data[i] = (uint8_t)(0xa0U + (i & 0x3fU));
    }
    uint8_t dig[SHA256_DIGEST_LEN];
    char good_hex[SHA256_HEX_LEN];
    sha256_buffer(sparse_data, sizeof(sparse_data), dig);
    sha256_to_hex(dig, good_hex);

    char tmpl[] = "/tmp/r5_fb_sparse_test_XXXXXX";
    ASSERT_EQ_INT(write_temp_file(tmpl, sparse_data, sizeof(sparse_data)), 0);

    char dl_arg[128];
    snprintf(dl_arg, sizeof(dl_arg), "download:%s", tmpl);

    FILE *nul = open_devnull();
    mock_usb_t m;
    usb_transport_t t;
    fb_session_t s;

    /* 1. All-zero pin must be rejected */
    mock_init(&m, &t);
    fb_session_init(&s, &t, FB_MODE_WRITE_SLOTS);
    s.log_out = nul;
    s.err_out = nul;
    ASSERT_EQ_INT(fb_session_set_expected_sha256(
        &s, "0000000000000000000000000000000000000000000000000000000000000000"), -1);

    /* 2. Flash without prior download must be rejected before USB write */
    ASSERT_EQ_INT(fb_session_set_expected_sha256(&s, good_hex), 0);
    ASSERT_EQ_INT(fb_execute_command(&s, "flash:nflasha2"), -1);
    ASSERT_EQ_INT(m.tx_calls, 0);

    /* 3. Wrong SHA-256 pin rejects download before touching USB */
    char wrong_hex[SHA256_HEX_LEN];
    memcpy(wrong_hex, good_hex, sizeof(wrong_hex));
    wrong_hex[0] = (wrong_hex[0] == 'a') ? 'b' : 'a';
    ASSERT_EQ_INT(fb_session_set_expected_sha256(&s, wrong_hex), 0);
    ASSERT_EQ_INT(fb_execute_command(&s, dl_arg), -1);
    ASSERT_EQ_INT(m.tx_calls, 0);

    /* 4. Premature OKAY before DATA transfer must fail and NOT approve flash */
    ASSERT_EQ_INT(fb_session_set_expected_sha256(&s, good_hex), 0);
    mock_init(&m, &t);
    mock_push_str(&m, "OKAY");
    ASSERT_EQ_INT(fb_execute_command(&s, dl_arg), -1);
    ASSERT_EQ_INT(s.download_approved, 0);
    ASSERT_EQ_INT(fb_execute_command(&s, "flash:nflasha2"), -1);

    /* 5. Wrong DATA length must fail */
    mock_init(&m, &t);
    mock_push_str(&m, "DATA00000040"); /* expects 0x80 */
    ASSERT_EQ_INT(fb_execute_command(&s, dl_arg), -1);
    ASSERT_EQ_INT(s.download_approved, 0);

    /* 6. Valid download + immediate flash:nflasha2 succeeds, then approval expires */
    mock_init(&m, &t);
    mock_push_str(&m, "DATA00000080");
    mock_push_str(&m, "OKAY");
    ASSERT_EQ_INT(fb_execute_command(&s, dl_arg), 0);
    ASSERT_EQ_INT(s.download_approved, 1);
    /* Verify wire command + payload were sent */
    ASSERT_EQ_INT(m.tx_len, strlen("download:00000080") + sizeof(sparse_data));
    ASSERT_EQ_INT(memcmp(m.tx_buf, "download:00000080", 17), 0);
    ASSERT_EQ_INT(memcmp(m.tx_buf + 17, sparse_data, sizeof(sparse_data)), 0);

    mock_init(&m, &t);
    mock_push_str(&m, "INFOwrote 10 sectors to nflasha2");
    mock_push_str(&m, "OKAY");
    ASSERT_EQ_INT(fb_execute_command(&s, "flash:nflasha2"), 0);
    ASSERT_EQ_INT(s.download_approved, 0);

    /* Second flash without fresh download must fail */
    mock_init(&m, &t);
    ASSERT_EQ_INT(fb_execute_command(&s, "flash:nflasha2"), -1);
    ASSERT_EQ_INT(m.tx_calls, 0);

    /* 7. Intervening command between download and flash clears approval */
    mock_init(&m, &t);
    mock_push_str(&m, "DATA00000080");
    mock_push_str(&m, "OKAY");
    ASSERT_EQ_INT(fb_execute_command(&s, dl_arg), 0);
    ASSERT_EQ_INT(s.download_approved, 1);

    mock_init(&m, &t);
    mock_push_str(&m, "OKAY0.5");
    ASSERT_EQ_INT(fb_execute_command(&s, "getvar:version"), 0);
    ASSERT_EQ_INT(s.download_approved, 0);
    ASSERT_EQ_INT(fb_execute_command(&s, "flash:nflasha2"), -1);

    /* 8. Oversized file (> 512 KiB) must be rejected */
    size_t over_sz = FB_MAX_STAGED_SIZE + 1U;
    uint8_t *big = (uint8_t *)calloc(1U, over_sz);
    ASSERT_TRUE(big != NULL);
    char big_tmpl[] = "/tmp/r5_fb_big_test_XXXXXX";
    ASSERT_EQ_INT(write_temp_file(big_tmpl, big, over_sz), 0);
    free(big);
    char big_arg[128];
    snprintf(big_arg, sizeof(big_arg), "download:%s", big_tmpl);
    mock_init(&m, &t);
    ASSERT_EQ_INT(fb_execute_command(&s, big_arg), -1);
    ASSERT_EQ_INT(m.tx_calls, 0);
    unlink(big_tmpl);

    unlink(tmpl);
    fb_session_destroy(&s);
    if (nul != stderr) fclose(nul);
}

static void test_darwin_watchdog_parser(void) {
    fb_wdt_sample_t s1, s2, s3;

    /* Case 1: Disabled (ff ff ff ff, reloads 00 0a 00) */
    const char *disabled_out =
        "COMMAND oem darwin\n"
        "REPLY INFOcounters @200026fc: ff ff ff ff\n"
        "REPLY INFOreloads  @2000003c: 00 0a 00\n"
        "REPLY OKAY\n";
    ASSERT_EQ_INT(fb_parse_darwin_watchdog(disabled_out, &s1), WDT_STATUS_DISABLED);
    ASSERT_STREQ(s1.counters_hex, "ffffffff");
    ASSERT_STREQ(s1.reloads_hex, "000a00");
    ASSERT_EQ_INT(fb_wdt_samples_stable(&s1, 1), 1);

    /* Case 2: Zero provisional requires repeated matching samples */
    const char *zero_out =
        "REPLY INFOcounters @200026fc: 00 00 00 00\n"
        "REPLY INFOreloads  @2000003c: 0a 0a 00\n"
        "REPLY OKAY\n";
    ASSERT_EQ_INT(fb_parse_darwin_watchdog(zero_out, &s1), WDT_STATUS_ZERO_PROVISIONAL);
    ASSERT_STREQ(s1.counters_hex, "00000000");
    ASSERT_STREQ(s1.reloads_hex, "0a0a00");
    ASSERT_EQ_INT(fb_wdt_samples_stable(&s1, 1), 0); /* single 00 sample is provisional */

    s2 = s1;
    s3 = s1;
    fb_wdt_sample_t triple[3] = { s1, s2, s3 };
    ASSERT_EQ_INT(fb_wdt_samples_stable(triple, 3), 1);

    /* Drift between samples fails stability */
    triple[2].reloads[0] = 0x00;
    ASSERT_EQ_INT(fb_wdt_samples_stable(triple, 3), 0);

    /* Case 3: Active counter rejected */
    const char *active_out =
        "REPLY INFOcounters @200026fc: ff 05 ff ff\n"
        "REPLY INFOreloads  @2000003c: 00 00 00\n";
    ASSERT_EQ_INT(fb_parse_darwin_watchdog(active_out, &s1), WDT_STATUS_ACTIVE_OR_UNKNOWN);
    ASSERT_EQ_INT(fb_wdt_samples_stable(&s1, 1), 0);

    /* Case 4: Unrecognized reload byte rejected */
    const char *bad_reload =
        "REPLY INFOcounters @200026fc: ff ff ff ff\n"
        "REPLY INFOreloads  @2000003c: 00 05 00\n";
    ASSERT_EQ_INT(fb_parse_darwin_watchdog(bad_reload, &s1), WDT_STATUS_ACTIVE_OR_UNKNOWN);

    /* Case 5: Missing or duplicate lines -> parse error */
    ASSERT_EQ_INT(fb_parse_darwin_watchdog("REPLY OKAY\n", &s1), WDT_STATUS_PARSE_ERROR);
    const char *dup_out =
        "REPLY INFOcounters @200026fc: ff ff ff ff\n"
        "REPLY INFOcounters @200026fc: ff ff ff ff\n"
        "REPLY INFOreloads  @2000003c: 00 00 00\n";
    ASSERT_EQ_INT(fb_parse_darwin_watchdog(dup_out, &s1), WDT_STATUS_PARSE_ERROR);
}

static void test_sha512_vectors(void) {
    uint8_t dig[SHA512_DIGEST_LEN];
    char hex[SHA512_HEX_LEN];

    /* Vector 1: empty string */
    sha512_buffer(NULL, 0, dig);
    sha512_to_hex(dig, hex);
    ASSERT_STREQ(hex,
        "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
        "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");

    /* Vector 2: "abc" */
    sha512_buffer((const uint8_t *)"abc", 3, dig);
    sha512_to_hex(dig, hex);
    ASSERT_STREQ(hex,
        "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
        "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");

    /* Vector 3: two-block NIST message (896 bits) */
    const char *v3 =
        "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
        "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    sha512_buffer((const uint8_t *)v3, strlen(v3), dig);
    sha512_to_hex(dig, hex);
    ASSERT_STREQ(hex,
        "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
        "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909");

    /* Vector 4: streaming 1,000,000 'a' bytes in irregular chunks */
    sha512_ctx_t ctx;
    sha512_init(&ctx);
    uint8_t block[251];
    memset(block, 'a', sizeof(block));
    size_t rem = 1000000U;
    while (rem > 0U) {
        size_t n = rem < sizeof(block) ? rem : sizeof(block);
        sha512_update(&ctx, block, n);
        rem -= n;
    }
    sha512_final(&ctx, dig);
    sha512_to_hex(dig, hex);
    ASSERT_STREQ(hex,
        "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
        "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b");
}

static void test_upload_dual_hash_space_guard_and_cleanup(void) {
    mock_usb_t m;
    usb_transport_t t;
    fb_session_t s;
    FILE *nul = open_devnull();

    /* 1. Upload with automatic dual-hash + cold readback verification */
    char out_path[] = "/tmp/r5_fb_dual_XXXXXX";
    int fd = mkstemp(out_path);
    ASSERT_TRUE(fd >= 0);
    close(fd);
    unlink(out_path); /* ensure non-existent target */

    char log_path[] = "/tmp/r5_fb_log_XXXXXX";
    int lfd = mkstemp(log_path);
    ASSERT_TRUE(lfd >= 0);
    FILE *logf = fdopen(lfd, "w+");
    ASSERT_TRUE(logf != NULL);

    const uint8_t payload[] = "abc";
    mock_init(&m, &t);
    mock_push_str(&m, "DATA00000003");
    mock_push_bytes(&m, payload, 3U);
    mock_push_str(&m, "OKAY");

    fb_session_init(&s, &t, FB_MODE_READONLY);
    s.log_out = logf;
    s.err_out = nul;

    char cmd[256];
    snprintf(cmd, sizeof(cmd), "upload:%s", out_path);
    ASSERT_EQ_INT(fb_execute_command(&s, cmd), 0);
    ASSERT_EQ_INT(s.last_upload_bytes, 3);
    ASSERT_STREQ(s.last_upload_sha256,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    ASSERT_STREQ(s.last_upload_sha512,
        "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
        "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");

    /* Verify structured VERIFIED_DUAL_HASH output line */
    fflush(logf);
    fseek(logf, 0, SEEK_SET);
    char log_buf[2048];
    size_t lgot = fread(log_buf, 1, sizeof(log_buf) - 1, logf);
    log_buf[lgot] = '\0';
    ASSERT_TRUE(strstr(log_buf, "VERIFIED_DUAL_HASH ") != NULL);
    ASSERT_TRUE(strstr(log_buf, "readback=ok") != NULL);
    fclose(logf);
    unlink(log_path);

    /* Ensure .part file was cleaned up and target file exists with exact content */
    char part_path[300];
    snprintf(part_path, sizeof(part_path), "%s.part.%ld", out_path, (long)getpid());
    struct stat st;
    ASSERT_EQ_INT(lstat(part_path, &st), -1);
    ASSERT_EQ_INT(lstat(out_path, &st), 0);
    ASSERT_EQ_INT(st.st_size, 3);

    /* 2. Refuses to overwrite existing file BEFORE sending any USB bytes (no Bulk IN wedge) */
    mock_init(&m, &t);
    mock_push_str(&m, "DATA00000003");
    mock_push_bytes(&m, (const uint8_t *)"xyz", 3U);
    mock_push_str(&m, "OKAY");
    fb_session_destroy(&s);
    fb_session_init(&s, &t, FB_MODE_READONLY);
    s.log_out = nul;
    s.err_out = nul;
    ASSERT_EQ_INT(fb_execute_command(&s, cmd), -1);
    ASSERT_EQ_INT(m.tx_calls, 0);
    unlink(out_path);

    /* 3. Refuses upload when free space < total + min_free_margin & sets FB_ERR_NO_SPACE */
    mock_init(&m, &t);
    mock_push_str(&m, "DATA00000003");
    mock_push_bytes(&m, payload, 3U);
    mock_push_str(&m, "OKAY");
    fb_session_destroy(&s);
    fb_session_init(&s, &t, FB_MODE_READONLY);
    s.log_out = nul;
    s.err_out = nul;
    s.min_free_margin = UINT64_MAX - 1024ULL;
    ASSERT_EQ_INT(fb_execute_command(&s, cmd), -1);
    ASSERT_EQ_INT(s.last_error, FB_ERR_NO_SPACE);
    ASSERT_EQ_INT(m.tx_calls, 0);
    ASSERT_EQ_INT(lstat(out_path, &st), -1);
    ASSERT_EQ_INT(lstat(part_path, &st), -1);

    /* 4. Cleans up .part file if device replies FAIL after DATA */
    mock_init(&m, &t);
    mock_push_str(&m, "DATA00000003");
    mock_push_bytes(&m, payload, 3U);
    mock_push_str(&m, "FAILread error");
    fb_session_destroy(&s);
    fb_session_init(&s, &t, FB_MODE_READONLY);
    s.log_out = nul;
    s.err_out = nul;
    ASSERT_EQ_INT(fb_execute_command(&s, cmd), -1);
    ASSERT_EQ_INT(lstat(out_path, &st), -1);
    ASSERT_EQ_INT(lstat(part_path, &st), -1);
    fb_session_destroy(&s);

    if (nul != stderr) fclose(nul);
}

int main(void) {
    RUN_TEST(test_sha256_vectors);
    RUN_TEST(test_sha512_vectors);
    RUN_TEST(test_readonly_allowlist);
    RUN_TEST(test_write_slots_allowlist);
    RUN_TEST(test_mock_info_okay_fail_and_upload);
    RUN_TEST(test_upload_dual_hash_space_guard_and_cleanup);
    RUN_TEST(test_write_slots_sha256_pinning_and_state_machine);
    RUN_TEST(test_darwin_watchdog_parser);

    printf("SUMMARY: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
