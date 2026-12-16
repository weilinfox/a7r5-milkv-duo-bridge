/*
 * SPDX-License-Identifier: MIT
 *
 * test_uart_protocol.c - Host-compilable unit test suite for Milk-V Duo
 *                        Sony A7R V BootROM UART bridge.
 *
 * Covers:
 *   1. Sony CXD90057 BootROM record framing (<IHI + IEEE CRC-32) & iterator
 *   2. "uart_boot 1" 3-byte framed wire protocol encode/decode & parser recovery
 *   3. Carrier/reset/8O1 sequencing & C906 MMIO open-drain register safety
 *   4. Linux sysfs open-drain RESET, GP8 MULTI_EN, & UART0 console GPIO guard
 *   5. FIPS 180-4 SHA-256 verification
 */

#include "../protocol.h"
#include "../linux/gpio_ctrl.h"
#include "../linux/sha256.h"
#include "../rtos-c906/c906_serialboot.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define ASSERT_TRUE(cond, msg) do { \
    g_tests_run++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_tests_failed++; \
    } \
} while (0)

#define ASSERT_EQ_U64(actual, expected, msg) do { \
    g_tests_run++; \
    uint64_t _a = (uint64_t)(actual); \
    uint64_t _e = (uint64_t)(expected); \
    if (_a != _e) { \
        fprintf(stderr, "FAIL [%s:%d]: %s (got %llu, expected %llu)\n", \
                __FILE__, __LINE__, (msg), \
                (unsigned long long)_a, (unsigned long long)_e); \
        g_tests_failed++; \
    } \
} while (0)

/* ============================================================================
 * Test 1: BootROM Record Framing (<IHI + IEEE CRC-32) & Script Iterator
 * ============================================================================ */

static void test_brom_record_framing(void)
{
    ASSERT_EQ_U64(ub_crc32_ieee((const uint8_t *)"123456789", 9U),
                  0xCBF43926U, "IEEE CRC-32 standard check vector");

    const size_t sizes[] = { 1U, 512U, 600U, 2049U };

    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        size_t plen = sizes[s];
        uint8_t *payload = (uint8_t *)malloc(plen);
        uint8_t *reconstructed = (uint8_t *)malloc(plen);
        ASSERT_TRUE(payload != NULL && reconstructed != NULL, "malloc payload");
        memset(reconstructed, 0, plen);

        for (size_t i = 0; i < plen; i++) {
            payload[i] = (uint8_t)((i * 73U + 19U) & 0xFFU);
        }

        brom_script_iter_t it;
        brom_script_iter_init(&it, payload, plen,
                              BROM_DEFAULT_ESRAM_LOAD_ADDR,
                              BROM_DEFAULT_ESRAM_LOAD_ADDR,
                              BROM_MAX_CHUNK_SIZE, 1, 0xAABBCCDDU);

        size_t expected_recs = brom_record_count_for_payload(plen, BROM_MAX_CHUNK_SIZE, 1);
        size_t count = 0;
        size_t reassembled = 0;
        int end_markers = 0;
        int saw_entry = 0;
        int saw_unlock = 0;
        uint8_t rec[BROM_MAX_RECORD_SIZE];
        size_t rlen = 0;

        while ((rlen = brom_script_iter_next(&it, rec, sizeof(rec))) > 0) {
            uint16_t cmd_type = 0, dlen = 0;
            uint32_t value = 0;

            ASSERT_TRUE(brom_verify_record(rec, rlen, &cmd_type, &value, &dlen) == 0,
                        "brom_verify_record valid CRC-32");

            if (cmd_type == BROM_SER_END_MARKER) {
                ASSERT_EQ_U64(value, 0U, "END_MARKER value is 0");
                ASSERT_EQ_U64(dlen, 0U, "END_MARKER payload length is 0");
                end_markers++;
            } else if (cmd_type == BROM_SER_MEM_WRITE) {
                ASSERT_EQ_U64(value, BROM_DEFAULT_ESRAM_LOAD_ADDR + reassembled,
                              "monotonic eSRAM load addr");
                ASSERT_TRUE(dlen > 0 && dlen <= BROM_MAX_CHUNK_SIZE, "valid chunk size");
                memcpy(reconstructed + reassembled, &rec[10], dlen);
                reassembled += dlen;
            } else if (cmd_type == BROM_SER_SET_ENTRY) {
                ASSERT_EQ_U64(value, BROM_DEFAULT_ESRAM_LOAD_ADDR, "SET_ENTRY addr");
                ASSERT_EQ_U64(dlen, 0U, "SET_ENTRY payload length is 0");
                saw_entry = 1;
            } else if (cmd_type == BROM_SER_SET_UNLOCK) {
                ASSERT_EQ_U64(value, 0xAABBCCDDU, "SET_UNLOCK code");
                ASSERT_EQ_U64(dlen, 0U, "SET_UNLOCK payload length is 0");
                saw_unlock = 1;
            }

            /* Corrupt one byte and ensure CRC-32 verifier rejects */
            rec[6] ^= 0x80U;
            ASSERT_TRUE(brom_verify_record(rec, rlen, NULL, NULL, NULL) != 0,
                        "corrupted BootROM record rejected");

            count++;
        }

        ASSERT_EQ_U64(count, expected_recs, "record count matches expected");
        ASSERT_EQ_U64(end_markers, 2U, "both start and end markers emitted");
        ASSERT_EQ_U64(reassembled, plen, "reassembled length matches payload");
        ASSERT_EQ_U64(saw_entry, 1U, "SET_ENTRY record emitted");
        ASSERT_EQ_U64(saw_unlock, 1U, "SET_UNLOCK record emitted");
        ASSERT_TRUE(memcmp(payload, reconstructed, plen) == 0,
                    "reassembled payload matches original byte-for-byte");

        free(payload);
        free(reconstructed);
    }
}

/* ============================================================================
 * Test 2: "uart_boot 1" 3-Byte Frame Encode/Decode & Streaming Parser
 * ============================================================================ */

static void test_uart_boot_protocol(void)
{
    uint8_t wire[UB_MAX_FRAME_SIZE];
    ub_frame_t dec;

    /* PING -> 3-byte header, empty payload */
    size_t n = ub_frame_encode(UB_CMD_PING, NULL, 0U, wire, sizeof(wire));
    ASSERT_EQ_U64(n, UB_HEADER_SIZE, "PING frame length is 3 bytes");
    ASSERT_EQ_U64(ub_frame_decode(wire, n, &dec), UB_ERR_OK, "decode PING");
    ASSERT_EQ_U64(dec.type, UB_CMD_PING, "PING type");
    ASSERT_EQ_U64(dec.payload_len, 0U, "PING empty payload");

    /* ACK("uart_boot 1") with EVT_ACK = 0x81 */
    n = ub_frame_encode(UB_EVT_ACK,
                        (const uint8_t *)UB_PROTOCOL_VERSION,
                        UB_PROTOCOL_VERSION_LEN,
                        wire, sizeof(wire));
    ASSERT_EQ_U64(n, 3U + 11U, "ACK version frame size");
    ASSERT_EQ_U64(wire[0], 0x81U, "EVT_ACK byte is 0x81");
    ASSERT_EQ_U64(ub_frame_decode(wire, n, &dec), UB_ERR_OK, "decode ACK version");
    ASSERT_EQ_U64(dec.payload_len, UB_PROTOCOL_VERSION_LEN, "version length");
    ASSERT_TRUE(memcmp(dec.payload, "uart_boot 1", 11U) == 0, "version string matches");

    /* BAUD(115200) encode/decode */
    uint8_t baud_pl[4];
    ub_write_le32(baud_pl, FASTBOOT_LOG_BAUD_RATE);
    n = ub_frame_encode(UB_CMD_BAUD, baud_pl, 4U, wire, sizeof(wire));
    ASSERT_EQ_U64(ub_frame_decode(wire, n, &dec), UB_ERR_OK, "decode BAUD");
    ASSERT_EQ_U64(ub_read_le32(dec.payload), 115200U, "baud 115200 round-trip");

    /* Back-to-back streaming: PING (0-len), CARRIER(1), CMD_UART(0x06), EVT_UART(0x83) */
    uint8_t stream[256];
    size_t slen = 0;
    slen += ub_frame_encode(UB_CMD_PING, NULL, 0U, stream + slen, sizeof(stream) - slen);
    uint8_t car_on = 1U;
    slen += ub_frame_encode(UB_CMD_CARRIER, &car_on, 1U, stream + slen, sizeof(stream) - slen);
    const char *tx_cmd = "help\n";
    slen += ub_frame_encode(UB_CMD_UART, (const uint8_t *)tx_cmd, (uint16_t)strlen(tx_cmd),
                            stream + slen, sizeof(stream) - slen);
    const char *uart_msg = A7R5_FASTBOOT_READY_BANNER;
    slen += ub_frame_encode(UB_EVT_UART, (const uint8_t *)uart_msg, (uint16_t)strlen(uart_msg),
                            stream + slen, sizeof(stream) - slen);

    ub_parser_t parser;
    ub_parser_init(&parser);
    int frames_seen = 0;
    for (size_t i = 0; i < slen; i++) {
        int r = ub_parser_feed(&parser, stream[i], &dec);
        ASSERT_TRUE(r >= 0, "no parse error on valid stream");
        if (r == 1) {
            frames_seen++;
            if (frames_seen == 1) {
                ASSERT_EQ_U64(dec.type, UB_CMD_PING, "frame 1 is PING");
                ASSERT_EQ_U64(dec.payload_len, 0U, "PING len 0");
            } else if (frames_seen == 2) {
                ASSERT_EQ_U64(dec.type, UB_CMD_CARRIER, "frame 2 is CARRIER");
                ASSERT_EQ_U64(dec.payload[0], 1U, "carrier enabled = 1");
            } else if (frames_seen == 3) {
                ASSERT_EQ_U64(dec.type, UB_CMD_UART, "frame 3 is CMD_UART (0x06)");
                ASSERT_EQ_U64(dec.payload_len, 5U, "CMD_UART len 5");
            } else if (frames_seen == 4) {
                ASSERT_EQ_U64(dec.type, UB_EVT_UART, "frame 4 is EVT_UART (0x83)");
                ASSERT_TRUE(memcmp(dec.payload, A7R5_FASTBOOT_READY_BANNER,
                                   strlen(A7R5_FASTBOOT_READY_BANNER)) == 0,
                            "EVT_UART contains [mira] fastboot ready");
            }
        }
    }
    ASSERT_EQ_U64(frames_seen, 4U, "all four back-to-back frames decoded");

    /* Oversize packet (> UB_MAX_PAYLOAD_LEN) triggers -1 and skips body cleanly */
    ub_parser_init(&parser);
    uint8_t bad_hdr[3] = { UB_CMD_BLOB, 0x05U, 0x10U }; /* len = 4101 > 4100 */
    ASSERT_EQ_U64(ub_parser_feed(&parser, bad_hdr[0], &dec), 0U, "hdr byte 0");
    ASSERT_EQ_U64(ub_parser_feed(&parser, bad_hdr[1], &dec), 0U, "hdr byte 1");
    ASSERT_TRUE(ub_parser_feed(&parser, bad_hdr[2], &dec) < 0, "oversize rejected");
    for (int i = 0; i < 4101; i++) {
        ASSERT_EQ_U64(ub_parser_feed(&parser, 0xAAU, &dec), 0U, "skipping oversize body");
    }
    /* Next valid PING must decode cleanly after skip */
    uint8_t ping_pkt[3] = { UB_CMD_PING, 0U, 0U };
    ASSERT_EQ_U64(ub_parser_feed(&parser, ping_pkt[0], &dec), 0U, "post-skip ping 0");
    ASSERT_EQ_U64(ub_parser_feed(&parser, ping_pkt[1], &dec), 0U, "post-skip ping 1");
    ASSERT_EQ_U64(ub_parser_feed(&parser, ping_pkt[2], &dec), 1U, "post-skip ping decoded");
    ASSERT_EQ_U64(dec.type, UB_CMD_PING, "post-skip type is PING");
}

/* ============================================================================
 * Test 3: Carrier/Reset/8O1 Sequencing & C906 Open-Drain Register Safety
 * ============================================================================ */

static void test_c906_carrier_reset_sequencing(void)
{
    uint32_t fake_regs[32];
    memset(fake_regs, 0, sizeof(fake_regs));
    fake_regs[0] = 0xFFFFFFFFU;

    c906_serialboot_ctx_t ctx;
    c906_serialboot_init(&ctx, (uintptr_t)fake_regs,
                         C906_DEFAULT_TX_BIT, C906_DEFAULT_RESET_BIT);

    uint32_t tx_mask  = (1U << C906_DEFAULT_TX_BIT);
    uint32_t rst_mask = (1U << C906_DEFAULT_RESET_BIT);

    ASSERT_EQ_U64(fake_regs[0] & (tx_mask | rst_mask), 0U, "init clears DR bits for open-drain");
    ASSERT_EQ_U64(fake_regs[1] & (tx_mask | rst_mask), 0U, "init sets DDR=0 (Hi-Z)");

    duo_mbox_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.channel = DUO_SB_MAILBOX_CHANNEL;
    msg.cmd_and_flags = DUO_SB_CMD_PING;
    ASSERT_EQ_U64(c906_serialboot_handle_cmdqu(&ctx, &msg), 0U, "C906 PING succeeds");
    ASSERT_EQ_U64(msg.param, DUO_SB_MAGIC_ACK, "C906 PING returns DUO1 magic");

    msg.cmd_and_flags = DUO_SB_CMD_CARRIER_SET;
    msg.param = 1U | ((BROM_BAUD_RATE / 100U) << 16);
    ASSERT_EQ_U64(c906_serialboot_handle_cmdqu(&ctx, &msg), 0U, "carrier(1) succeeds");

    msg.cmd_and_flags = DUO_SB_CMD_GET_STATUS;
    msg.param = 0U;
    ASSERT_EQ_U64(c906_serialboot_handle_cmdqu(&ctx, &msg), 0U, "status query");
    ASSERT_TRUE((msg.param & DUO_SB_STATUS_CARRIER_ON) != 0U, "status reflects carrier ON");
    ASSERT_TRUE((msg.param & DUO_SB_STATUS_OPEN_DRAIN) != 0U, "status reflects open-drain");

    msg.cmd_and_flags = DUO_SB_CMD_RESET_PULSE;
    msg.param = 1U;
    ASSERT_EQ_U64(c906_serialboot_handle_cmdqu(&ctx, &msg), 0U, "reset pulse with carrier active");
    ASSERT_EQ_U64(fake_regs[0] & rst_mask, 0U, "RESET DR stays strictly 0");
    ASSERT_EQ_U64(fake_regs[1] & rst_mask, 0U, "RESET DDR released back to Hi-Z (0)");

    uint8_t sample3[3] = { 0x00U, 0xFFU, 0x5AU };
    msg.cmd_and_flags = DUO_SB_CMD_TX_INLINE;
    msg.param = duo_sb_pack_inline3(sample3, 3U);
    ASSERT_EQ_U64(c906_serialboot_handle_cmdqu(&ctx, &msg), 0U, "inline 8O1 TX succeeds");
    ASSERT_EQ_U64(fake_regs[0] & tx_mask, 0U, "TX DR stays strictly 0");
    ASSERT_EQ_U64(fake_regs[1] & tx_mask, 0U, "TX returns to stop-bit Hi-Z (0)");

    duo_sb_shmem_blob_t shmem;
    memset(&shmem, 0, sizeof(shmem));
    shmem.magic = DUO_SB_SHMEM_MAGIC;
    shmem.baud_rate = BROM_BAUD_RATE;
    shmem.length = 8U;
    memcpy(shmem.data, "DUO_TEST", 8U);
    shmem.crc32 = ub_crc32_ieee(shmem.data, shmem.length);

    if ((uintptr_t)&shmem <= 0xFFFFFFFFULL) {
        msg.cmd_and_flags = DUO_SB_CMD_TX_SHMEM;
        msg.param = (uint32_t)(uintptr_t)&shmem;
        ASSERT_EQ_U64(c906_serialboot_handle_cmdqu(&ctx, &msg), 0U, "shmem TX valid CRC-32");
        ASSERT_EQ_U64(shmem.status, 0U, "shmem status OK");

        shmem.crc32 ^= 0x0001U;
        ASSERT_TRUE(c906_serialboot_handle_cmdqu(&ctx, &msg) != 0, "shmem TX bad CRC-32 rejected");
        ASSERT_EQ_U64(shmem.status, 2U, "shmem CRC error code");
    }

    msg.cmd_and_flags = DUO_SB_CMD_CARRIER_SET;
    msg.param = 0U;
    ASSERT_EQ_U64(c906_serialboot_handle_cmdqu(&ctx, &msg), 0U, "carrier(0) succeeds");

    msg.cmd_and_flags = DUO_SB_CMD_SET_BAUD;
    msg.param = FASTBOOT_LOG_BAUD_RATE;
    ASSERT_EQ_U64(c906_serialboot_handle_cmdqu(&ctx, &msg), 0U, "baud(115200) succeeds");
    ASSERT_EQ_U64(ctx.baud_rate, 115200U, "ctx baud updated to 115200");
    ASSERT_EQ_U64(fake_regs[0] & (tx_mask | rst_mask), 0U, "open-drain DR invariant preserved");
}

/* ============================================================================
 * Test 4: Linux sysfs Open-Drain RESET, GP8 MULTI_EN, & UART0 Protection
 * ============================================================================ */

static void read_file_str(const char *path, char *out, size_t cap)
{
    memset(out, 0, cap);
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, out, cap - 1U);
        if (n > 0) out[n] = '\0';
        close(fd);
    }
}

static void test_sysfs_gpio_safety(void)
{
    char tmpl[] = "/tmp/duo_gpio_test_XXXXXX";
    char *root = mkdtemp(tmpl);
    ASSERT_TRUE(root != NULL, "mkdtemp for mock sysfs");
    if (!root) return;

    /* Reserved UART0 console GPIO numbers MUST be rejected */
    duo_od_reset_t bad_rst;
    ASSERT_TRUE(duo_reset_init(&bad_rst, 496, root) < 0, "reject UART0 GPIO 496");
    ASSERT_TRUE(duo_reset_init(&bad_rst, 497, root) < 0, "reject UART0 GPIO 497");
    ASSERT_TRUE(duo_reset_init(&bad_rst, 508, root) < 0, "reject UART0 GPIO 508");
    ASSERT_TRUE(duo_reset_init(&bad_rst, 509, root) < 0, "reject UART0 GPIO 509");

    char gdir[256], dir_file[256], val_file[256];
    snprintf(gdir, sizeof(gdir), "%s/gpio375", root);
    ASSERT_TRUE(mkdir(gdir, 0700) == 0, "mkdir mock gpio375");
    snprintf(dir_file, sizeof(dir_file), "%s/direction", gdir);
    snprintf(val_file, sizeof(val_file), "%s/value", gdir);

    int fd1 = open(dir_file, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    int fd2 = open(val_file, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    ASSERT_TRUE(fd1 >= 0 && fd2 >= 0, "create mock gpio375 files");
    if (fd1 >= 0) close(fd1);
    if (fd2 >= 0) close(fd2);

    duo_od_reset_t rst;
    ASSERT_TRUE(duo_reset_init(&rst, DUO_DEFAULT_RESET_GPIO, root) == 0,
                "duo_reset_init on mock sysfs");

    char buf[32];
    read_file_str(dir_file, buf, sizeof(buf));
    ASSERT_TRUE(strcmp(buf, "in") == 0, "initial RESET direction is 'in' (Hi-Z)");

    ASSERT_TRUE(duo_reset_assert_low(&rst) == 0, "duo_reset_assert_low");
    read_file_str(dir_file, buf, sizeof(buf));
    ASSERT_TRUE(strcmp(buf, "low") == 0 || strcmp(buf, "out") == 0,
                "asserted RESET direction is 'low' or 'out' (never 'high')");
    read_file_str(val_file, buf, sizeof(buf));
    ASSERT_TRUE(strcmp(buf, "0") == 0, "asserted RESET value is strictly '0' (never '1')");

    ASSERT_TRUE(duo_reset_release_hiz(&rst) == 0, "duo_reset_release_hiz");
    read_file_str(dir_file, buf, sizeof(buf));
    ASSERT_TRUE(strcmp(buf, "in") == 0, "released RESET direction returns to 'in' (Hi-Z)");
    duo_reset_deinit(&rst);

    /* Mock GP8 MULTI_EN (gpio373) must start LOW, toggle HIGH, and return LOW on deinit */
    char edir[256], edir_file[256], eval_file[256];
    snprintf(edir, sizeof(edir), "%s/gpio373", root);
    ASSERT_TRUE(mkdir(edir, 0700) == 0, "mkdir mock gpio373");
    snprintf(edir_file, sizeof(edir_file), "%s/direction", edir);
    snprintf(eval_file, sizeof(eval_file), "%s/value", edir);
    int fd3 = open(edir_file, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    int fd4 = open(eval_file, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd3 >= 0) close(fd3);
    if (fd4 >= 0) close(fd4);

    duo_led_t en;
    ASSERT_TRUE(duo_multi_en_init(&en, DUO_DEFAULT_MULTI_EN_GPIO, root) == 0,
                "duo_multi_en_init succeeds");
    read_file_str(eval_file, buf, sizeof(buf));
    ASSERT_TRUE(strcmp(buf, "0") == 0, "MULTI_EN defaults to 0 (isolated)");
    ASSERT_TRUE(duo_multi_en_set(&en, true) == 0, "MULTI_EN enable");
    read_file_str(eval_file, buf, sizeof(buf));
    ASSERT_TRUE(strcmp(buf, "1") == 0, "MULTI_EN driven to 1");
    duo_multi_en_deinit(&en);
    read_file_str(eval_file, buf, sizeof(buf));
    ASSERT_TRUE(strcmp(buf, "0") == 0, "MULTI_EN returns to 0 on deinit");

    unlink(dir_file);
    unlink(val_file);
    rmdir(gdir);
    unlink(edir_file);
    unlink(eval_file);
    rmdir(edir);
    rmdir(root);
}

/* ============================================================================
 * Test 5: SHA-256 Verification
 * ============================================================================ */

static void test_sha256(void)
{
    char hex[SHA256_HEX_SIZE];

    ASSERT_TRUE(sha256_verify_hex((const uint8_t *)"", 0U,
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", hex) == 0,
        "SHA-256('') matches FIPS 180-4");

    ASSERT_TRUE(sha256_verify_hex((const uint8_t *)"abc", 3U,
        "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD", hex) == 0,
        "SHA-256('abc') matches FIPS 180-4");

    uint8_t data[1000];
    memset(data, 'a', sizeof(data));
    sha256_ctx_t ctx;
    uint8_t digest[SHA256_DIGEST_SIZE];
    sha256_init(&ctx);
    sha256_update(&ctx, data, 333U);
    sha256_update(&ctx, data + 333U, 667U);
    sha256_final(&ctx, digest);
    sha256_to_hex(digest, hex);
    ASSERT_TRUE(strcmp(hex,
        "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3") == 0,
        "SHA-256(1000*'a') matches known digest");

    ASSERT_TRUE(sha256_verify_hex(data, sizeof(data),
        "0000000000000000000000000000000000000000000000000000000000000000", hex) != 0,
        "SHA-256 verifier rejects mismatched expected digest");
}

int main(void)
{
    test_brom_record_framing();
    test_uart_boot_protocol();
    test_c906_carrier_reset_sequencing();
    test_sysfs_gpio_safety();
    test_sha256();

    printf("test_uart_protocol: %d assertions run, %d failed\n",
           g_tests_run, g_tests_failed);
    return (g_tests_failed == 0) ? 0 : 1;
}
