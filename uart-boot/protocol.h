/*
 * SPDX-License-Identifier: MIT
 *
 * protocol.h - Shared "uart_boot 1" wire protocol, Sony CXD90057 serial-boot
 *              record framing (IEEE CRC-32), and clean-room 8-byte Milk-V Duo
 *              mailbox ABI descriptor.
 *
 * Protocol Attribution:
 *   The 3-byte framed "uart_boot 1" bridge protocol and serial-boot record
 *   format follow the open specification documented in ILCE-7M4-RE
 *   (MIT License, Copyright (c) 2026 David Buchanan; see THIRD_PARTY_NOTICES.md).
 *
 * Target Hardware: Milk-V Duo (CV1800B) / Milk-V Duo 256M (SG2002)
 *   - GP4 (Pin 6,  PWR_GPIO[19], sysfs 371): UART TX -> 1.8V isolation -> Multi RX
 *   - GP5 (Pin 7,  PWR_GPIO[20], sysfs 372): UART RX <- 1.8V isolation <- Multi TX
 *   - GP6 (Pin 9,  PWR_GPIO[23], sysfs 375): RESET (software open-drain ONLY)
 *   - GP7 (Pin 10, PWR_GPIO[22], sysfs 374): Mode/Trigger button (active-low)
 *   - GP8 (Pin 11, PWR_GPIO[21], sysfs 373): MULTI_EN (1.8V shifter OE, default LOW)
 *   - GP12/GP13 (Pin 16/17): Reserved for Milk-V Duo Linux UART0 console
 */

#ifndef DUO_UART_BOOT_PROTOCOL_H
#define DUO_UART_BOOT_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#if defined(__STDC_HOSTED__) && __STDC_HOSTED__
#include <string.h>
#endif

static inline void ub_copy_bytes(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < len; i++) {
        d[i] = s[i];
    }
}

#ifdef __linux__
#include <sys/ioctl.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Hardware & BootROM Constants (Milk-V Duo CV1800B / Duo 256M)
 * ============================================================================ */

#define DUO_DEFAULT_UART_DEV           "/dev/ttyS2"
#define DUO_DEFAULT_RESET_GPIO         375   /* GP6 (Pin 9,  PWR_GPIO[23]) */
#define DUO_DEFAULT_BUTTON_GPIO        374   /* GP7 (Pin 10, PWR_GPIO[22]) */
#define DUO_DEFAULT_MULTI_EN_GPIO      373   /* GP8 (Pin 11, PWR_GPIO[21]) */
#define DUO_DEFAULT_LED_GPIO           440   /* Milk-V Duo onboard LED (XGPIOC24) */

#define BROM_BAUD_RATE                 48000U
#define BROM_PREAMBLE_BAUD_RATE        20000U /* 20000 8N1 0xF0 = 250 us LOW / 250 us HIGH (exact 2 kHz) */
#define BROM_PREAMBLE_BYTES            30U
#define BROM_PREAMBLE_BYTE             0xF0U
#define FASTBOOT_LOG_BAUD_RATE         115200U

#define BROM_DEFAULT_RESET_MS          10U
#define BROM_DEFAULT_TRANSMIT_START_MS 1200U
#define BROM_DEFAULT_RECORD_GAP_MS     15U
#define BROM_DEFAULT_READY_TIMEOUT_MS  15000U

/* Ready banner emitted over 115200 baud 8N1 UART once RAM fastboot starts */
#define A7R5_FASTBOOT_READY_BANNER     "[mira] fastboot ready"

/* ============================================================================
 * 2. "uart_boot 1" Framed Wire Protocol (3-Byte Header, Little-Endian)
 * ============================================================================
 *
 * Wire format (matches ILCE-7M4-RE scripts/push_payload.py & uart_boot.ino):
 *   Offset  Size  Field
 *   0       1     Type (ub_msg_type_t)
 *   1       2     Payload length N (little-endian uint16_t, 0..UB_MAX_PAYLOAD_LEN)
 *   3       N     Payload bytes
 */

#define UB_PROTOCOL_VERSION            "uart_boot 1"
#define UB_PROTOCOL_VERSION_LEN        11U

#define UB_HEADER_SIZE                 3U
#define UB_MAX_PAYLOAD_LEN             4100U
#define UB_MAX_FRAME_SIZE              (UB_HEADER_SIZE + UB_MAX_PAYLOAD_LEN)

typedef enum {
    /* Host -> Bridge commands */
    UB_CMD_PING     = 0x01, /* Empty payload. ACK carries "uart_boot 1". */
    UB_CMD_RESET    = 0x02, /* Empty (or optional uint16_t pulse_ms). */
    UB_CMD_CARRIER  = 0x03, /* uint8_t enable (0=off, 1=on at 48000 baud 8O1). */
    UB_CMD_BLOB     = 0x04, /* Raw BootROM record bytes to transmit. */
    UB_CMD_BAUD     = 0x05, /* uint32_t LE baud (0=idle, 115200, etc.). */
    UB_CMD_UART     = 0x06, /* Raw UART TX bytes forwarded to camera console. */

    /* Bridge -> Host responses & asynchronous events */
    UB_EVT_ACK      = 0x81, /* Command succeeded; optional payload (e.g. version). */
    UB_EVT_ERR      = 0x82, /* UTF-8 ASCII error detail string. */
    UB_EVT_UART     = 0x83  /* Asynchronous UART RX bytes from camera Multi TX. */
} ub_msg_type_t;

typedef enum {
    UB_ERR_OK           = 0x00,
    UB_ERR_BAD_FRAME    = 0x01,
    UB_ERR_TOO_LONG     = 0x02,
    UB_ERR_UNKNOWN_CMD  = 0x03,
    UB_ERR_BAD_ARG      = 0x04,
    UB_ERR_HW_FAIL      = 0x05
} ub_err_code_t;

/* ============================================================================
 * 3. Endian Helpers & IEEE 802.3 CRC-32
 * ============================================================================ */

static inline uint16_t ub_read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void ub_write_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static inline uint32_t ub_read_le32(const uint8_t *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void ub_write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint32_t ub_crc32_ieee(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

/* ============================================================================
 * 4. "uart_boot 1" Frame Encode / Decode & Streaming Parser
 * ============================================================================ */

static inline size_t ub_frame_encode(uint8_t type,
                                     const uint8_t *payload,
                                     uint16_t payload_len,
                                     uint8_t *out_buf,
                                     size_t out_cap)
{
    if (!out_buf || payload_len > UB_MAX_PAYLOAD_LEN) {
        return 0;
    }
    if (payload_len > 0 && !payload) {
        return 0;
    }
    size_t total = (size_t)UB_HEADER_SIZE + (size_t)payload_len;
    if (out_cap < total) {
        return 0;
    }

    out_buf[0] = type;
    ub_write_le16(&out_buf[1], payload_len);
    if (payload_len > 0) {
        ub_copy_bytes(&out_buf[3], payload, payload_len);
    }
    return total;
}

typedef struct {
    uint8_t  type;
    uint16_t payload_len;
    uint8_t  payload[UB_MAX_PAYLOAD_LEN];
} ub_frame_t;

static inline ub_err_code_t ub_frame_decode(const uint8_t *in_buf,
                                            size_t in_len,
                                            ub_frame_t *out_frame)
{
    if (!in_buf || !out_frame || in_len < UB_HEADER_SIZE) {
        return UB_ERR_BAD_FRAME;
    }
    uint16_t plen = ub_read_le16(&in_buf[1]);
    if (plen > UB_MAX_PAYLOAD_LEN) {
        return UB_ERR_TOO_LONG;
    }
    size_t expected = (size_t)UB_HEADER_SIZE + (size_t)plen;
    if (in_len < expected) {
        return UB_ERR_BAD_FRAME;
    }

    out_frame->type = in_buf[0];
    out_frame->payload_len = plen;
    if (plen > 0) {
        ub_copy_bytes(out_frame->payload, &in_buf[3], plen);
    }
    return UB_ERR_OK;
}

typedef struct {
    uint8_t  hdr[UB_HEADER_SIZE];
    uint8_t  hdr_got;
    uint16_t body_len;
    uint16_t body_got;
    uint16_t skip_rem;
    uint8_t  body[UB_MAX_PAYLOAD_LEN];
} ub_parser_t;

static inline void ub_parser_init(ub_parser_t *p)
{
    if (!p) {
        return;
    }
    p->hdr_got = 0;
    p->body_len = 0;
    p->body_got = 0;
    p->skip_rem = 0;
}

/*
 * Feed one byte into the streaming "uart_boot 1" parser.
 * Returns:
 *   1  when a complete frame is written to out_frame
 *   0  when more bytes are needed
 *  -1  when declared length exceeds UB_MAX_PAYLOAD_LEN (parser skips body)
 */
static inline int ub_parser_feed(ub_parser_t *p, uint8_t byte, ub_frame_t *out_frame)
{
    if (!p || !out_frame) {
        return -1;
    }

    if (p->skip_rem > 0) {
        p->skip_rem--;
        return 0;
    }

    if (p->hdr_got < UB_HEADER_SIZE) {
        p->hdr[p->hdr_got++] = byte;
        if (p->hdr_got == UB_HEADER_SIZE) {
            uint16_t plen = ub_read_le16(&p->hdr[1]);
            if (plen > UB_MAX_PAYLOAD_LEN) {
                p->skip_rem = plen;
                p->hdr_got = 0;
                p->body_len = 0;
                p->body_got = 0;
                return -1;
            }
            p->body_len = plen;
            p->body_got = 0;
            if (plen == 0) {
                out_frame->type = p->hdr[0];
                out_frame->payload_len = 0;
                p->hdr_got = 0;
                return 1;
            }
        }
        return 0;
    }

    p->body[p->body_got++] = byte;
    if (p->body_got == p->body_len) {
        out_frame->type = p->hdr[0];
        out_frame->payload_len = p->body_len;
        ub_copy_bytes(out_frame->payload, p->body, p->body_len);
        p->hdr_got = 0;
        p->body_len = 0;
        p->body_got = 0;
        return 1;
    }
    return 0;
}

/* ============================================================================
 * 5. Sony CXD90057 (Mira) BootROM Serial-Boot Record Framing
 * ============================================================================
 *
 * Record wire format (transmitted over 48000 baud 8O1 odd parity):
 *   Offset  Size  Field
 *   0       4     Body length = 10 + L (little-endian uint32_t)
 *   4       2     Command type (brom_ser_cmd_t, little-endian uint16_t)
 *   6       4     Value / Address (little-endian uint32_t)
 *   10      L     Payload bytes (0..BROM_MAX_PAYLOAD_LEN)
 *   10+L    4     IEEE 802.3 CRC-32 over bytes [0 .. 10+L-1] (little-endian)
 */

#define BROM_CARRIER_BYTE              0xF0U  /* 8O1 ~4.4 kHz UART carrier approximation */
#define BROM_REC_HEADER_SIZE           10U
#define BROM_REC_CRC_SIZE              4U
#define BROM_REC_OVERHEAD_SIZE         (BROM_REC_HEADER_SIZE + BROM_REC_CRC_SIZE)
#define BROM_MAX_CHUNK_SIZE            512U   /* Smooth chunking (protocol max 4086) */
#define BROM_MAX_PROTOCOL_PAYLOAD      4086U
#define BROM_MAX_RECORD_SIZE           (BROM_REC_OVERHEAD_SIZE + BROM_MAX_PROTOCOL_PAYLOAD)
#define BROM_DEFAULT_ESRAM_LOAD_ADDR   0xFE020000U

typedef enum {
    BROM_SER_SET_UNLOCK = 0x0000, /* Supply 32-bit BootROM unlock code */
    BROM_SER_MEM_WRITE  = 0x0001, /* Write payload bytes to target eSRAM addr */
    BROM_SER_END_MARKER = 0x0123, /* Session start/end empty marker record */
    BROM_SER_SET_ENTRY  = 0xFFFF  /* Set entry point address */
} brom_ser_cmd_t;

static inline size_t brom_build_record(uint16_t cmd_type,
                                       uint32_t value,
                                       const uint8_t *payload,
                                       uint16_t payload_len,
                                       uint8_t *out_rec,
                                       size_t out_cap)
{
    if (!out_rec || payload_len > BROM_MAX_PROTOCOL_PAYLOAD) {
        return 0;
    }
    if (payload_len > 0 && !payload) {
        return 0;
    }
    size_t body_len = (size_t)BROM_REC_HEADER_SIZE + (size_t)payload_len;
    size_t total = body_len + (size_t)BROM_REC_CRC_SIZE;
    if (out_cap < total) {
        return 0;
    }

    ub_write_le32(&out_rec[0], (uint32_t)body_len);
    ub_write_le16(&out_rec[4], cmd_type);
    ub_write_le32(&out_rec[6], value);
    if (payload_len > 0) {
        ub_copy_bytes(&out_rec[10], payload, payload_len);
    }

    uint32_t crc = ub_crc32_ieee(out_rec, body_len);
    ub_write_le32(&out_rec[body_len], crc);
    return total;
}

static inline int brom_verify_record(const uint8_t *rec,
                                     size_t rec_len,
                                     uint16_t *out_cmd,
                                     uint32_t *out_value,
                                     uint16_t *out_payload_len)
{
    if (!rec || rec_len < BROM_REC_OVERHEAD_SIZE) {
        return -1;
    }
    uint32_t body_len = ub_read_le32(&rec[0]);
    if (body_len < BROM_REC_HEADER_SIZE ||
        body_len > (uint32_t)(BROM_REC_HEADER_SIZE + BROM_MAX_PROTOCOL_PAYLOAD)) {
        return -1;
    }
    if (rec_len != (size_t)body_len + (size_t)BROM_REC_CRC_SIZE) {
        return -1;
    }
    uint32_t rx_crc = ub_read_le32(&rec[body_len]);
    uint32_t calc_crc = ub_crc32_ieee(rec, (size_t)body_len);
    if (rx_crc != calc_crc) {
        return -1;
    }

    if (out_cmd)         *out_cmd = ub_read_le16(&rec[4]);
    if (out_value)       *out_value = ub_read_le32(&rec[6]);
    if (out_payload_len) *out_payload_len = (uint16_t)(body_len - BROM_REC_HEADER_SIZE);
    return 0;
}

typedef enum {
    BROM_ITER_START_MARKER = 0,
    BROM_ITER_MEM_WRITES   = 1,
    BROM_ITER_SET_ENTRY    = 2,
    BROM_ITER_SET_UNLOCK   = 3,
    BROM_ITER_END_MARKER   = 4,
    BROM_ITER_DONE         = 5
} brom_iter_stage_t;

typedef struct {
    const uint8_t    *payload;
    size_t            payload_len;
    size_t            offset;
    uint32_t          base_addr;
    uint32_t          entry_addr;
    uint32_t          unlock_code;
    int               has_unlock_code;
    uint16_t          chunk_size;
    brom_iter_stage_t stage;
} brom_script_iter_t;

static inline void brom_script_iter_init(brom_script_iter_t *it,
                                         const uint8_t *payload,
                                         size_t payload_len,
                                         uint32_t base_addr,
                                         uint32_t entry_addr,
                                         uint16_t chunk_size,
                                         int has_unlock_code,
                                         uint32_t unlock_code)
{
    if (!it) {
        return;
    }
    if (chunk_size == 0 || chunk_size > BROM_MAX_PROTOCOL_PAYLOAD) {
        chunk_size = BROM_MAX_CHUNK_SIZE;
    }
    it->payload = payload;
    it->payload_len = payload_len;
    it->offset = 0;
    it->base_addr = base_addr;
    it->entry_addr = entry_addr;
    it->unlock_code = unlock_code;
    it->has_unlock_code = has_unlock_code ? 1 : 0;
    it->chunk_size = chunk_size;
    it->stage = BROM_ITER_START_MARKER;
}

static inline size_t brom_record_count_for_payload(size_t payload_len,
                                                   uint16_t chunk_size,
                                                   int has_unlock_code)
{
    if (chunk_size == 0 || chunk_size > BROM_MAX_PROTOCOL_PAYLOAD) {
        chunk_size = BROM_MAX_CHUNK_SIZE;
    }
    size_t write_recs = (payload_len + chunk_size - 1U) / chunk_size;
    /* START_MARKER + MEM_WRITE*N + SET_ENTRY + [SET_UNLOCK] + END_MARKER */
    return write_recs + 3U + (has_unlock_code ? 1U : 0U);
}

static inline size_t brom_script_iter_next(brom_script_iter_t *it,
                                           uint8_t *out_rec,
                                           size_t out_cap)
{
    if (!it || !out_rec) {
        return 0;
    }

    switch (it->stage) {
    case BROM_ITER_START_MARKER:
        it->stage = BROM_ITER_MEM_WRITES;
        return brom_build_record(BROM_SER_END_MARKER, 0U, NULL, 0U, out_rec, out_cap);

    case BROM_ITER_MEM_WRITES:
        if (it->offset < it->payload_len) {
            size_t rem = it->payload_len - it->offset;
            uint16_t n = (rem > it->chunk_size) ? it->chunk_size : (uint16_t)rem;
            if (it->offset > (size_t)(0xFFFFFFFFU - it->base_addr)) {
                it->stage = BROM_ITER_DONE;
                return 0;
            }
            uint32_t addr = it->base_addr + (uint32_t)it->offset;
            size_t rec_len = brom_build_record(BROM_SER_MEM_WRITE,
                                               addr,
                                               it->payload + it->offset,
                                               n,
                                               out_rec,
                                               out_cap);
            if (rec_len > 0) {
                it->offset += n;
            }
            return rec_len;
        }
        it->stage = BROM_ITER_SET_ENTRY;
        /* fall through */

    case BROM_ITER_SET_ENTRY:
        it->stage = it->has_unlock_code ? BROM_ITER_SET_UNLOCK : BROM_ITER_END_MARKER;
        return brom_build_record(BROM_SER_SET_ENTRY, it->entry_addr, NULL, 0U, out_rec, out_cap);

    case BROM_ITER_SET_UNLOCK:
        it->stage = BROM_ITER_END_MARKER;
        return brom_build_record(BROM_SER_SET_UNLOCK, it->unlock_code, NULL, 0U, out_rec, out_cap);

    case BROM_ITER_END_MARKER:
        it->stage = BROM_ITER_DONE;
        return brom_build_record(BROM_SER_END_MARKER, 0U, NULL, 0U, out_rec, out_cap);

    case BROM_ITER_DONE:
    default:
        return 0;
    }
}

/* ============================================================================
 * 6. Clean-Room Milk-V Duo 8-Byte Mailbox ABI Descriptor
 * ============================================================================
 *
 * Minimal user-space ioctl ABI interoperability layout for `/dev/cvi-rtos-cmdqu`
 * (8-byte hardware mailbox slot). Does not copy vendor kernel driver headers;
 * when building inside a local Milk-V Duo SDK tree, define
 * DUO_USE_SDK_CMDQU_HEADER to include the SDK's own header instead.
 */

#define DUO_MBOX_DEV_PATH              "/dev/cvi-rtos-cmdqu"

#ifdef __linux__
#define DUO_MBOX_IOCTL_SEND            _IOW('r', 1, unsigned long)
#define DUO_MBOX_IOCTL_SEND_WAIT       _IOW('r', 2, unsigned long)
#define DUO_MBOX_IOCTL_SEND_WAKEUP     _IOW('r', 3, unsigned long)
#else
#define DUO_MBOX_IOCTL_SEND            0x40087201UL
#define DUO_MBOX_IOCTL_SEND_WAIT       0x40087202UL
#define DUO_MBOX_IOCTL_SEND_WAKEUP     0x40087203UL
#endif

#define DUO_MBOX_FLAG_BLOCK            0x80U
#define DUO_MBOX_CMD_MASK              0x7FU

typedef struct duo_mbox_msg {
    uint8_t  channel;       /* Byte 0: mailbox channel ID (0 = system) */
    uint8_t  cmd_and_flags; /* Byte 1: bits[6:0]=cmd_id, bit[7]=blocking */
    uint16_t timeout_ms;    /* Bytes 2..3: response wait timeout in ms */
    uint32_t param;         /* Bytes 4..7: 32-bit inline payload or phys addr */
} __attribute__((packed)) __attribute__((aligned(8))) duo_mbox_msg_t;

typedef char duo_mbox_msg_size_check[(sizeof(duo_mbox_msg_t) == 8) ? 1 : -1];

/* Application-level C906 real-time serialboot mailbox commands */
#define DUO_SB_MAILBOX_CHANNEL         0U

typedef enum {
    DUO_SB_CMD_PING          = 0x20, /* Returns DUO_SB_MAGIC_ACK in param */
    DUO_SB_CMD_RESET_PULSE   = 0x21, /* param: pulse width in milliseconds (0 -> BROM_DEFAULT_RESET_MS) */
    DUO_SB_CMD_CARRIER_SET   = 0x22, /* param: bit0=enable, bits[31:16]=baud/100 */
    DUO_SB_CMD_TX_INLINE     = 0x23, /* param: bits[31:24]=len(1..3), bits[23:0]=bytes (raw) */
    DUO_SB_CMD_TX_SHMEM      = 0x24, /* param: physical addr of duo_sb_shmem_blob_t */
    DUO_SB_CMD_SET_BAUD      = 0x25, /* param: target baud rate (48000 / 115200 / 0) */
    DUO_SB_CMD_GET_STATUS    = 0x26, /* Returns status bitmask in param */
    DUO_SB_CMD_RECORD_BEGIN  = 0x27, /* param: total record length (1..BROM_MAX_RECORD_SIZE) */
    DUO_SB_CMD_RECORD_DATA   = 0x28, /* param: bits[31:24]=len(1..3), bits[23:0]=bytes */
    DUO_SB_CMD_RECORD_COMMIT = 0x29  /* param: 0 -> emit 2 kHz preamble + staged record atomically */
} duo_sb_mailbox_cmd_t;

#define DUO_SB_MAGIC_ACK               0x44554F31U /* "DUO1" */

#define DUO_SB_STATUS_READY            (1U << 0)
#define DUO_SB_STATUS_CARRIER_ON       (1U << 1)
#define DUO_SB_STATUS_RESET_ACTIVE     (1U << 2)
#define DUO_SB_STATUS_TX_BUSY          (1U << 3)
#define DUO_SB_STATUS_OPEN_DRAIN       (1U << 4)

#define DUO_SB_SHMEM_MAGIC             0x53425458U /* "SBTX" */

typedef struct duo_sb_shmem_blob {
    uint32_t magic;
    uint32_t baud_rate;
    uint16_t length;
    uint16_t reserved;
    uint32_t crc32;
    uint32_t status;
    uint8_t  data[BROM_MAX_RECORD_SIZE];
} __attribute__((packed)) duo_sb_shmem_blob_t;

static inline uint32_t duo_sb_pack_inline3(const uint8_t *bytes, uint8_t count)
{
    uint32_t v = ((uint32_t)(count & 0x03U)) << 24;
    if (count >= 1U) v |= ((uint32_t)bytes[0]);
    if (count >= 2U) v |= ((uint32_t)bytes[1] << 8);
    if (count >= 3U) v |= ((uint32_t)bytes[2] << 16);
    return v;
}

static inline uint8_t duo_sb_unpack_inline3(uint32_t param, uint8_t out_bytes[3])
{
    uint8_t count = (uint8_t)((param >> 24) & 0x03U);
    out_bytes[0] = (uint8_t)(param & 0xFFU);
    out_bytes[1] = (uint8_t)((param >> 8) & 0xFFU);
    out_bytes[2] = (uint8_t)((param >> 16) & 0xFFU);
    return count;
}

#ifdef __cplusplus
}
#endif

#endif /* DUO_UART_BOOT_PROTOCOL_H */
