/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Android Fastboot protocol command server for Sony A7R V (CXD90057) RAM mode.
 *
 * Strictly read-only backup & diagnostic command set (no eMMC flash writes):
 *   getvar:version | getvar:product | getvar:max-download-size
 *   oem help
 *   oem darwin
 *   oem cetus
 *   oem dumpbrom
 *   oem partition
 *   oem partition dump <nflasha|nflashaN> [<off_sectors> [<cnt_sectors>]]
 *   upload
 *   reboot
 */
#include "r5_payload.h"

#define FB_RESP_MAX         64u
#define FB_PART_SECTORS     4u      /* 2048 B SDM2 table (up to 126 entries) */
#define FB_PART_MAX_ENTRIES 126u
#define FB_STREAM_SECTORS   32u     /* 16 KiB DMA streaming chunk */
#define FB_STREAM_BYTES     (FB_STREAM_SECTORS * 512u)

static uint8_t g_resp_buf[FB_RESP_MAX] R5_DMA_BUF;
static uint8_t g_part_sec[FB_PART_SECTORS * 512u] R5_DMA_BUF;
static uint8_t g_key_stage[64]         R5_DMA_BUF;
static uint8_t g_stream_buf[FB_STREAM_BYTES] R5_DMA_BUF;

static void wipe_key_stage(void)
{
    r5_memzero_explicit(g_key_stage, sizeof(g_key_stage));
}

enum stage_kind {
    STAGE_NONE = 0,
    STAGE_MEM,
    STAGE_EMMC_RAW,
    STAGE_EMMC_XTS,
    STAGE_EMMC_BOOT0,
    STAGE_EMMC_BOOT1,
    STAGE_CETUS_MEM,
    STAGE_CETUS_NOR
};

static enum stage_kind g_stage_kind;
static uint64_t g_stage_mem_addr;
static uint32_t g_stage_lba;
static uint32_t g_stage_bytes;

static int st_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a++ != *b++) {
            return 0;
        }
    }
    return *a == *b;
}

static const char *st_prefix(const char *s, const char *pfx)
{
    while (*pfx) {
        if (*s++ != *pfx++) {
            return NULL;
        }
    }
    return s;
}

static uint32_t append_str(char *dst, uint32_t pos, uint32_t cap, const char *src)
{
    while (*src && pos + 1u < cap) {
        dst[pos++] = *src++;
    }
    return pos;
}

static uint32_t append_hex(char *dst, uint32_t pos, uint32_t cap, uint32_t val, int digits)
{
    static const char lut[] = "0123456789abcdef";
    for (int i = digits - 1; i >= 0 && pos + 1u < cap; i--) {
        dst[pos++] = lut[(val >> (i * 4)) & 0xFu];
    }
    return pos;
}

static uint32_t append_dec(char *dst, uint32_t pos, uint32_t cap, uint32_t val)
{
    char tmp[12];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (val % 10u));
        val /= 10u;
    } while (val > 0u && n < 11);
    while (n-- > 0 && pos + 1u < cap) {
        dst[pos++] = tmp[n];
    }
    return pos;
}

static int parse_u32_base(const char *s, uint32_t default_base,
                          uint32_t *out, const char **endp)
{
    uint32_t base = default_base;
    uint32_t v = 0u;
    int any = 0;
    while (*s == ' ') {
        s++;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16u;
        s += 2;
    }
    while (*s) {
        uint32_t d;
        if (*s >= '0' && *s <= '9') d = (uint32_t)(*s - '0');
        else if (base == 16u && *s >= 'a' && *s <= 'f') d = (uint32_t)(*s - 'a' + 10);
        else if (base == 16u && *s >= 'A' && *s <= 'F') d = (uint32_t)(*s - 'A' + 10);
        else break;
        if (v > (0xFFFFFFFFu - d) / base) {
            return -1;
        }
        v = v * base + d;
        any = 1;
        s++;
    }
    if (!any || (*s != '\0' && *s != ' ' && *s != ':')) {
        return -1;
    }
    *out = v;
    if (endp != NULL) {
        *endp = s;
    }
    return 0;
}

static int fb_send(const char *tag4, const char *msg)
{
    uint32_t n = 0u;
    for (uint32_t i = 0; i < 4u; i++) {
        g_resp_buf[n++] = (uint8_t)tag4[i];
    }
    if (msg != NULL) {
        while (*msg && n < FB_RESP_MAX) {
            g_resp_buf[n++] = (uint8_t)*msg++;
        }
    }
    return r5_usb_bulk_send(g_resp_buf, n);
}

static void fb_okay(const char *msg) { (void)fb_send("OKAY", msg); }
static void fb_fail(const char *msg) { (void)fb_send("FAIL", msg); }
static void fb_info(const char *msg) { (void)fb_send("INFO", msg); }

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int load_sdm2_header(uint32_t *n_parts_out)
{
    if (!r5_mmc_is_ready() && r5_mmc_init() != 0) {
        return -1;
    }
    if (r5_mmc_select_part(0u) != 0 ||
        r5_mmc_read_sectors(0u, g_part_sec, FB_PART_SECTORS) != 0) {
        return -2;
    }
    if (g_part_sec[0] != '8' || g_part_sec[1] != '2' ||
        g_part_sec[2] != '4' || g_part_sec[3] != '6') {
        return -3;
    }
    uint32_t n = le32(g_part_sec + 8u);
    if (n > FB_PART_MAX_ENTRIES) {
        n = FB_PART_MAX_ENTRIES;
    }
    *n_parts_out = n;
    return 0;
}

static const char *sdm2_type_name(uint32_t t)
{
    if (t == 4u) return "ext2";
    if (t == 5u) return "fat";
    if (t == 6u) return "wbi2";
    return "raw";
}

static void cmd_oem_darwin(void)
{
    uint8_t cnt[4];
    uint8_t rel[3];
    if (r5_darwin_read_vwdt(cnt, rel) != 0) {
        fb_fail("darwin sio read failed");
        return;
    }

    char line[60];
    uint32_t n = 0u;
    n = append_str(line, n, sizeof(line), "counters @200026fc:");
    for (uint32_t i = 0; i < 4u; i++) {
        line[n++] = ' ';
        n = append_hex(line, n, sizeof(line), cnt[i], 2);
    }
    line[n] = '\0';
    fb_info(line);

    n = 0u;
    n = append_str(line, n, sizeof(line), "reloads  @2000003c:");
    for (uint32_t i = 0; i < 3u; i++) {
        line[n++] = ' ';
        n = append_hex(line, n, sizeof(line), rel[i], 2);
    }
    line[n] = '\0';
    fb_info(line);
    fb_okay("");
}

static void cmd_oem_partition_list(void)
{
    uint32_t n_parts = 0u;
    if (load_sdm2_header(&n_parts) != 0) {
        fb_fail("sdm2 table read failed");
        return;
    }
    uint32_t max_end = 0u;
    for (uint32_t i = 0; i < n_parts; i++) {
        const uint8_t *e = g_part_sec + 32u + i * 16u;
        uint32_t start = le32(e + 0u);
        uint32_t count = le32(e + 4u);
        uint32_t flag  = le32(e + 12u);
        if ((flag & 1u) != 0u && count <= 0xFFFFFFFFu - start && start + count > max_end) {
            max_end = start + count;
        }
    }
    if (max_end > 0u) {
        char line[60];
        uint32_t pos = 0u;
        pos = append_str(line, pos, sizeof(line), "nflasha 00000000 ");
        pos = append_hex(line, pos, sizeof(line), max_end, 8);
        pos = append_str(line, pos, sizeof(line), " raw");
        line[pos] = '\0';
        fb_info(line);
    }
    for (uint32_t i = 0; i < n_parts; i++) {
        const uint8_t *e = g_part_sec + 32u + i * 16u;
        uint32_t start = le32(e + 0u);
        uint32_t count = le32(e + 4u);
        uint32_t type  = le32(e + 8u);
        uint32_t flag  = le32(e + 12u);
        if ((flag & 1u) == 0u) {
            continue;
        }
        char line[60];
        uint32_t pos = 0u;
        pos = append_str(line, pos, sizeof(line), "nflasha");
        pos = append_dec(line, pos, sizeof(line), i + 1u);
        pos = append_str(line, pos, sizeof(line), " ");
        pos = append_hex(line, pos, sizeof(line), start, 8);
        pos = append_str(line, pos, sizeof(line), " ");
        pos = append_hex(line, pos, sizeof(line), count, 8);
        pos = append_str(line, pos, sizeof(line), " ");
        pos = append_str(line, pos, sizeof(line), sdm2_type_name(type));
        line[pos] = '\0';
        fb_info(line);
    }
    fb_okay("");
}

static void cmd_oem_partition_dump(const char *args)
{
    while (*args == ' ') {
        args++;
    }
    const char *p = st_prefix(args, "nflasha");
    if (p == NULL) {
        fb_fail("unknown target");
        return;
    }

    int raw_device = 0;
    int boot_hw_part = 0; /* 1=boot0 (nflashaB0), 2=boot1 (nflashaB1) */
    uint32_t part_num = 0u;
    if (*p == ' ' || *p == '\0') {
        raw_device = 1;
    } else if ((p[0] == 'B' || p[0] == 'b') && (p[1] == '0' || p[1] == '1') &&
               (p[2] == ' ' || p[2] == '\0')) {
        boot_hw_part = (p[1] == '0') ? 1 : 2;
        p += 2;
    } else {
        if (parse_u32_base(p, 10u, &part_num, &p) != 0 || part_num == 0u) {
            fb_fail("bad partition index");
            return;
        }
    }

    uint32_t opt_off = 0u;
    uint32_t opt_cnt = 0u;
    int has_off = 0;
    int has_cnt = 0;
    while (*p == ' ') p++;
    if (*p != '\0') {
        /* Sector offsets/counts default to hex (matching oem partition output) */
        if (parse_u32_base(p, 16u, &opt_off, &p) != 0) {
            fb_fail("bad sector offset");
            return;
        }
        has_off = 1;
        while (*p == ' ') p++;
        if (*p != '\0') {
            if (parse_u32_base(p, 16u, &opt_cnt, &p) != 0) {
                fb_fail("bad sector count");
                return;
            }
            has_cnt = 1;
            while (*p == ' ') p++;
            if (*p != '\0') {
                fb_fail("unexpected trailing args");
                return;
            }
        }
    }

    if (raw_device || boot_hw_part != 0) {
        if (boot_hw_part != 0) {
            uint32_t bsec = r5_mmc_boot_sectors();
            if (!has_off && !has_cnt) {
                if (bsec == 0u) {
                    fb_fail("boot partition size unknown");
                    return;
                }
                opt_off = 0u;
                opt_cnt = bsec;
                has_off = 1;
                has_cnt = 1;
            } else if (has_off && !has_cnt) {
                if (bsec == 0u || opt_off >= bsec) {
                    fb_fail("boot partition out of range");
                    return;
                }
                opt_cnt = bsec - opt_off;
                has_cnt = 1;
            }
            if (bsec > 0u && (opt_off >= bsec || opt_cnt > bsec - opt_off)) {
                fb_fail("boot partition out of range");
                return;
            }
        }
        if (!has_off || !has_cnt || opt_cnt == 0u || opt_cnt > 0x100000u) {
            fb_fail("raw dump needs offset and count");
            return;
        }
        if (boot_hw_part == 1) {
            g_stage_kind = STAGE_EMMC_BOOT0;
        } else if (boot_hw_part == 2) {
            g_stage_kind = STAGE_EMMC_BOOT1;
        } else {
            g_stage_kind = STAGE_EMMC_RAW;
        }
        g_stage_lba = opt_off;
        g_stage_bytes = opt_cnt * 512u;
        fb_okay("");
        return;
    }

    uint32_t n_parts = 0u;
    if (load_sdm2_header(&n_parts) != 0) {
        fb_fail("sdm2 table read failed");
        return;
    }
    if (part_num > n_parts) {
        fb_fail("partition not found");
        return;
    }
    const uint8_t *e = g_part_sec + 32u + (part_num - 1u) * 16u;
    uint32_t start = le32(e + 0u);
    uint32_t count = le32(e + 4u);
    uint32_t flag  = le32(e + 12u);
    if ((flag & 1u) == 0u || count == 0u) {
        fb_fail("partition invalid");
        return;
    }

    uint32_t off = has_off ? opt_off : 0u;
    if (off >= count) {
        fb_fail("offset out of range");
        return;
    }
    uint32_t cnt = has_cnt ? opt_cnt : (count - off);
    if (cnt == 0u || cnt > count - off || cnt > 0x400000u) {
        fb_fail("count out of range");
        return;
    }

    /* Dynamically derive AES-256-XTS user key on-camera (0 hardcoded keys) */
    if (r5_crypto_ensure_user_key() != 0) {
        fb_fail("runtime xts key derivation failed");
        return;
    }

    g_stage_kind = STAGE_EMMC_XTS;
    g_stage_lba = start + off;
    g_stage_bytes = cnt * 512u;
    fb_okay("");
}

static void cmd_upload(void)
{
    if (g_stage_kind == STAGE_NONE || g_stage_bytes == 0u) {
        fb_fail("nothing staged");
        return;
    }

    uint32_t target_hw_part = 0u;
    if (g_stage_kind == STAGE_EMMC_BOOT0) {
        target_hw_part = 1u;
    } else if (g_stage_kind == STAGE_EMMC_BOOT1) {
        target_hw_part = 2u;
    }

    /* Perform hardware partition select BEFORE sending DATA<8hex> */
    int is_emmc = (g_stage_kind == STAGE_EMMC_RAW || g_stage_kind == STAGE_EMMC_XTS ||
                   g_stage_kind == STAGE_EMMC_BOOT0 || g_stage_kind == STAGE_EMMC_BOOT1);
    if (is_emmc) {
        if (r5_mmc_select_part(target_hw_part) != 0) {
            g_stage_kind = STAGE_NONE;
            g_stage_bytes = 0u;
            fb_fail("mmc select failed");
            return;
        }
    }

    char hexlen[9];
    uint32_t p = append_hex(hexlen, 0u, sizeof(hexlen), g_stage_bytes, 8);
    hexlen[p] = '\0';
    if (fb_send("DATA", hexlen) != 0) {
        if (is_emmc && target_hw_part != 0u) {
            (void)r5_mmc_select_part(0u);
        }
        g_stage_kind = STAGE_NONE;
        g_stage_bytes = 0u;
        wipe_key_stage();
        return;
    }

    if (g_stage_kind == STAGE_MEM) {
        uint32_t done = 0u;
        while (done < g_stage_bytes) {
            uint32_t chunk = g_stage_bytes - done;
            if (chunk > FB_STREAM_BYTES) {
                chunk = FB_STREAM_BYTES;
            }
            for (uint32_t i = 0; i < chunk; i++) {
                g_stream_buf[i] = mmio_r8(g_stage_mem_addr + done + i);
            }
            if (r5_usb_bulk_send(g_stream_buf, chunk) != 0) {
                g_stage_kind = STAGE_NONE;
                g_stage_bytes = 0u;
                wipe_key_stage();
                return;
            }
            done += chunk;
        }
        wipe_key_stage();
    } else if (g_stage_kind == STAGE_CETUS_MEM || g_stage_kind == STAGE_CETUS_NOR) {
        uint32_t done = 0u;
        while (done < g_stage_bytes) {
            uint32_t chunk = g_stage_bytes - done;
            if (chunk > 4096u) {
                chunk = 4096u;
            }
            int rc = (g_stage_kind == STAGE_CETUS_MEM)
                         ? r5_cetus_read((uint32_t)g_stage_mem_addr + done, g_stream_buf, chunk, 2u)
                         : r5_cetus_nor_read((uint32_t)g_stage_mem_addr + done, g_stream_buf, chunk);
            if (rc != 0) {
                g_stage_kind = STAGE_NONE;
                g_stage_bytes = 0u;
                r5_usb_bulk_stall_in();
                return;
            }
            if (r5_usb_bulk_send(g_stream_buf, chunk) != 0) {
                g_stage_kind = STAGE_NONE;
                g_stage_bytes = 0u;
                return;
            }
            done += chunk;
        }
    } else {
        uint32_t total_sec = g_stage_bytes / 512u;
        uint32_t sec_done = 0u;
        int decrypt = (g_stage_kind == STAGE_EMMC_XTS);

        while (sec_done < total_sec) {
            uint32_t batch = total_sec - sec_done;
            if (batch > FB_STREAM_SECTORS) {
                batch = FB_STREAM_SECTORS;
            }
            if (r5_mmc_read_sectors(g_stage_lba + sec_done, g_stream_buf, batch) != 0) {
                if (target_hw_part != 0u) {
                    (void)r5_mmc_select_part(0u);
                }
                g_stage_kind = STAGE_NONE;
                g_stage_bytes = 0u;
                /* Never emit ASCII FAIL after DATA<8hex>; STALL Bulk IN instead */
                r5_usb_bulk_stall_in();
                return;
            }
            if (decrypt) {
                for (uint32_t s = 0; s < batch; s++) {
                    uint8_t *blk = g_stream_buf + s * 512u;
                    if (r5_spacc_xts_sector(blk, blk, g_stage_lba + sec_done + s, 0) != 0) {
                        g_stage_kind = STAGE_NONE;
                        g_stage_bytes = 0u;
                        r5_usb_bulk_stall_in();
                        return;
                    }
                }
            }
            if (r5_usb_bulk_send(g_stream_buf, batch * 512u) != 0) {
                if (target_hw_part != 0u) {
                    (void)r5_mmc_select_part(0u);
                }
                g_stage_kind = STAGE_NONE;
                g_stage_bytes = 0u;
                return;
            }
            sec_done += batch;
        }
        if (target_hw_part != 0u) {
            (void)r5_mmc_select_part(0u);
        }
    }

    g_stage_kind = STAGE_NONE;
    g_stage_bytes = 0u;
    fb_okay("");
}

void r5_fastboot_on_reset(void)
{
    g_stage_kind = STAGE_NONE;
    g_stage_bytes = 0u;
    wipe_key_stage();
}

void r5_fastboot_on_command(const uint8_t *raw, uint32_t len)
{
    char cmd[128];
    uint32_t n = (len < sizeof(cmd) - 1u) ? len : (uint32_t)(sizeof(cmd) - 1u);
    for (uint32_t i = 0; i < n; i++) {
        cmd[i] = (char)raw[i];
    }
    cmd[n] = '\0';

    const char *arg;
    if ((arg = st_prefix(cmd, "getvar:")) != NULL) {
        if (st_eq(arg, "version")) {
            fb_okay("0.4");
        } else if (st_eq(arg, "product")) {
            fb_okay("cxd90057");
        } else if (st_eq(arg, "max-download-size")) {
            fb_okay("0x00080000");
        } else {
            fb_okay("");
        }
        return;
    }

    if (st_eq(cmd, "upload")) {
        cmd_upload();
        return;
    }

    if (st_eq(cmd, "reboot")) {
        fb_okay("");
        r5_mdelay(25u);
        r5_usb_disconnect();
        r5_mdelay(10u);
        r5_system_reboot();
    }

    if (st_eq(cmd, "oem help")) {
        fb_info("help | darwin | cetus [dumpbrom|dumpnor[:off[:len]]]");
        fb_info("dumpbrom | dumpkey | partition");
        fb_info("partition dump nflasha[N|B0|B1] [<hex_off> [<hex_cnt>]]");
        fb_okay("");
        return;
    }

    if (st_eq(cmd, "oem darwin")) {
        cmd_oem_darwin();
        return;
    }

    if (st_eq(cmd, "oem cetus")) {
        if (r5_cetus_is_ready()) {
            fb_info("cetus agent: ready");
            uint32_t jedec = 0u, nor_sz = 0u;
            if (r5_cetus_nor_id(&jedec, &nor_sz) == 0) {
                char msg[56];
                uint32_t pos = 0u;
                pos = append_str(msg, pos, sizeof(msg), "cetus nor: jedec=");
                pos = append_hex(msg, pos, sizeof(msg), jedec & 0xFFu, 2);
                pos = append_hex(msg, pos, sizeof(msg), (jedec >> 8) & 0xFFu, 2);
                pos = append_hex(msg, pos, sizeof(msg), (jedec >> 16) & 0xFFu, 2);
                pos = append_str(msg, pos, sizeof(msg), " size=0x");
                pos = append_hex(msg, pos, sizeof(msg), nor_sz, 8);
                msg[pos] = '\0';
                fb_info(msg);
            } else {
                fb_info("cetus nor: probe failed");
            }
        } else {
            char msg[48];
            uint32_t pos = 0u;
            int err = r5_cetus_last_error();
            pos = append_str(msg, pos, sizeof(msg), "cetus agent: offline (err=");
            if (err < 0) {
                msg[pos++] = '-';
                pos = append_dec(msg, pos, sizeof(msg), (uint32_t)(-err));
            } else {
                pos = append_dec(msg, pos, sizeof(msg), (uint32_t)err);
            }
            pos = append_str(msg, pos, sizeof(msg), ")");
            msg[pos] = '\0';
            fb_info(msg);
        }
        fb_okay("");
        return;
    }

    if (st_eq(cmd, "oem cetus dumpbrom")) {
        if (!r5_cetus_is_ready()) {
            fb_fail("cetus agent offline");
            return;
        }
        g_stage_kind = STAGE_CETUS_MEM;
        g_stage_mem_addr = R5_BOOTROM_BASE;
        g_stage_bytes = R5_BOOTROM_SIZE;
        fb_okay("");
        return;
    }

    if (st_eq(cmd, "oem cetus dumpnor") || (arg = st_prefix(cmd, "oem cetus dumpnor:")) != NULL) {
        if (!r5_cetus_is_ready()) {
            fb_fail("cetus agent offline");
            return;
        }
        uint32_t jedec = 0u, nor_sz = 0u;
        if (r5_cetus_nor_id(&jedec, &nor_sz) != 0 || nor_sz == 0u) {
            fb_fail("cetus nor init failed");
            return;
        }
        uint32_t off = 0u;
        uint32_t len = nor_sz;
        if (st_prefix(cmd, "oem cetus dumpnor:") != NULL) {
            const char *p = arg;
            if (parse_u32_base(p, 16u, &off, &p) != 0) {
                fb_fail("bad nor offset");
                return;
            }
            if (*p == ':') {
                p++;
                if (parse_u32_base(p, 16u, &len, &p) != 0) {
                    fb_fail("bad nor length");
                    return;
                }
            } else {
                len = (off < nor_sz) ? (nor_sz - off) : 0u;
            }
            if (*p != '\0') {
                fb_fail("unexpected trailing args");
                return;
            }
        }
        if ((off & 3u) != 0u || (len & 3u) != 0u || len == 0u ||
            off >= nor_sz || len > nor_sz - off) {
            fb_fail("nor range out of bounds");
            return;
        }
        g_stage_kind = STAGE_CETUS_NOR;
        g_stage_mem_addr = off;
        g_stage_bytes = len;
        fb_okay("");
        return;
    }

    if (st_eq(cmd, "oem dumpbrom")) {
        g_stage_kind = STAGE_MEM;
        g_stage_mem_addr = R5_BOOTROM_BASE;
        g_stage_bytes = R5_BOOTROM_SIZE;
        fb_okay("");
        return;
    }

    if (st_eq(cmd, "oem dumpkey")) {
        if (r5_crypto_get_user_key(g_key_stage) != 0) {
            wipe_key_stage();
            fb_fail("runtime xts key derivation failed");
            return;
        }
        g_stage_kind = STAGE_MEM;
        g_stage_mem_addr = (uint64_t)(uintptr_t)g_key_stage;
        g_stage_bytes = 64u;
        fb_okay("");
        return;
    }

    if (st_eq(cmd, "oem partition")) {
        cmd_oem_partition_list();
        return;
    }

    if ((arg = st_prefix(cmd, "oem partition dump ")) != NULL) {
        cmd_oem_partition_dump(arg);
        return;
    }

    fb_fail("unsupported command");
}
