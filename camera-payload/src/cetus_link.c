/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Mira (CXD90057) PL022 SPI0 master link to Cetus (CXD90058) co-processor.
 * Resets Cetus into its mask ROM SPI-COM monitor, stages our embedded GPL-2.0
 * Cetus UART/SPI proxy agent at 0xFE020000, and routes Mira log lines to the
 * camera Multi-port UART.
 */
#include "r5_payload.h"

extern const uint8_t r5_cetus_agent_start[];
extern const uint8_t r5_cetus_agent_end[];

#define SPI0_CR0        (R5_SPI0_BASE + 0x00u)
#define SPI0_CR1        (R5_SPI0_BASE + 0x04u)
#define SPI0_DR         (R5_SPI0_BASE + 0x08u)
#define SPI0_SR         (R5_SPI0_BASE + 0x0Cu)
#define SPI0_CPSR       (R5_SPI0_BASE + 0x10u)
#define SPI0_IMSC       (R5_SPI0_BASE + 0x14u)
#define SPI0_ICR        (R5_SPI0_BASE + 0x20u)
#define SPI0_DMACR      (R5_SPI0_BASE + 0x24u)

#define SR_TFE          R5_BIT(0)
#define SR_TNF          R5_BIT(1)
#define SR_RNE          R5_BIT(2)
#define SR_BSY          R5_BIT(4)

#define CETUS_FRM_LEN   16u
#define CETUS_ENTRY_VA  0xFE020000u
#define CETUS_SCRATCH   0xFE031000u

#define OP_STATUS       0x11u
#define OP_ENTRY        0x13u
#define OP_DOWNLOAD     0x21u
#define OP_UPLOAD       0x22u
#define OP_UART_TX      0x33u
#define OP_NOR_ID       0x41u
#define OP_NOR_READ     0x42u
#define OP_CL_PREP      0x51u
#define OP_CL_GO        0x52u
#define CETUS_RD_CHUNK  4096u

static int g_spi_inited;
static int g_cetus_up;
static int g_cetus_last_err;
static uint8_t g_ack_seq;
static uint8_t g_res_seq;

static void spi0_configure(void)
{
    /* Select 96 MHz SSPCLK -> 96 / (2 * (1 + 2)) = 16 MHz SCK */
    mmio_w32(R5_SCU_CLKSEL_SPI_CLR, 0x3u);
    mmio_w32(R5_SCU_CLKSEL_SPI_SET, 1u);
    mmio_w32(R5_SCU_CLK_PERI_SET, R5_BIT(12));
    mmio_w32(R5_SCU_RST5_DEASSERT, R5_BIT(12) | R5_BIT(13));
    r5_udelay(2u);

    mmio_w32(R5_GPIO_FUNC_CLR(1), 0x0Fu);
    mmio_w32(R5_GPIO_INEN_SET(1), R5_BIT(0));

    mmio_w16(SPI0_CR1, 0u);
    mmio_w16(SPI0_CR0, (uint16_t)(0x0Fu | R5_BIT(6) | R5_BIT(7) | (2u << 8)));
    mmio_w16(SPI0_CPSR, 2u);
    mmio_w16(SPI0_IMSC, 0u);
    mmio_w16(SPI0_DMACR, 0u);
    mmio_w16(SPI0_ICR, 3u);
    mmio_w16(SPI0_CR1, R5_BIT(1));
    r5_dsb();
    g_spi_inited = 1;
}

static int spi_wait_sr(uint32_t mask, int want_set)
{
    uint32_t t0 = r5_timer_now();
    for (;;) {
        uint32_t sr = mmio_r16(SPI0_SR);
        if (want_set ? (sr & mask) : !(sr & mask)) {
            return 0;
        }
        if ((uint32_t)(r5_timer_now() - t0) > (R5_TIMER0_HZ / 100u)) {
            return -1;
        }
    }
}

static void spi_drain_rx(void)
{
    while (mmio_r16(SPI0_SR) & SR_RNE) {
        (void)mmio_r16(SPI0_DR);
    }
}

static int spi_xfer16(uint16_t tx, uint16_t *rx)
{
    if (spi_wait_sr(SR_TNF, 1) != 0) {
        return -1;
    }
    mmio_w16(SPI0_DR, tx);
    if (spi_wait_sr(SR_RNE, 1) != 0) {
        return -1;
    }
    *rx = mmio_r16(SPI0_DR);
    return 0;
}

static int spi_write_frame(const uint8_t f[CETUS_FRM_LEN])
{
    if (spi_wait_sr(SR_BSY, 0) != 0) {
        return -1;
    }
    spi_drain_rx();
    for (uint32_t i = 0; i < CETUS_FRM_LEN; i += 2u) {
        if (spi_wait_sr(SR_TNF, 1) != 0) {
            return -1;
        }
        mmio_w16(SPI0_DR, (uint16_t)((uint16_t)f[i] | ((uint16_t)f[i + 1u] << 8)));
    }
    if (spi_wait_sr(SR_TFE, 1) != 0 || spi_wait_sr(SR_BSY, 0) != 0) {
        return -1;
    }
    spi_drain_rx();
    return 0;
}

static int spi_poll_word(uint8_t expect_data, uint8_t expect_tag)
{
    uint32_t t0 = r5_timer_now();
    while ((uint32_t)(r5_timer_now() - t0) <= (R5_TIMER0_HZ / 20u)) {
        uint16_t w = 0u;
        if (spi_xfer16(0u, &w) != 0) {
            return -1;
        }
        if ((uint8_t)(w >> 8) == expect_tag && (uint8_t)(w & 0xFFu) == expect_data) {
            return 0;
        }
    }
    return -1;
}

static uint8_t next_seq(uint8_t s)
{
    return (uint8_t)((s & 0xF0u) | ((s + 1u) & 0x0Fu));
}

static int wait_ready_pair(void)
{
    if (spi_poll_word(0xC3u, 0x10u) != 0 || spi_poll_word(0xC3u, 0x11u) != 0) {
        return -1;
    }
    g_ack_seq = 0x20u;
    g_res_seq = 0x30u;
    r5_udelay(180u);
    return 0;
}

static int wait_ack(void)
{
    if (spi_poll_word(0x3Au, g_ack_seq) != 0) {
        return -1;
    }
    g_ack_seq = next_seq(g_ack_seq);
    r5_udelay(180u);
    return 0;
}

static int read_tagged_bytes_tmo(uint8_t *dst, uint32_t n, uint32_t tmo_ticks)
{
    uint32_t got = 0u;
    uint32_t t0 = r5_timer_now();
    while (got < n) {
        uint16_t w = 0u;
        if (spi_xfer16(0u, &w) != 0) {
            return -1;
        }
        if ((uint8_t)(w >> 8) == g_res_seq) {
            dst[got++] = (uint8_t)(w & 0xFFu);
            g_res_seq = next_seq(g_res_seq);
            t0 = r5_timer_now();
        } else if ((uint32_t)(r5_timer_now() - t0) > tmo_ticks) {
            return -1;
        }
    }
    return 0;
}

static int read_tagged_bytes(uint8_t *dst, uint32_t n)
{
    return read_tagged_bytes_tmo(dst, n, R5_TIMER0_HZ / 5u);
}

static void build_frame(uint8_t f[CETUS_FRM_LEN], uint8_t op, uint8_t unit,
                        uint32_t p1, uint32_t p2, uint32_t p3)
{
    for (uint32_t i = 0; i < CETUS_FRM_LEN; i++) {
        f[i] = 0u;
    }
    f[0] = op;
    f[1] = unit;
    f[4] = (uint8_t)p1;         f[5] = (uint8_t)(p1 >> 8);
    f[6] = (uint8_t)(p1 >> 16); f[7] = (uint8_t)(p1 >> 24);
    f[8] = (uint8_t)p2;         f[9] = (uint8_t)(p2 >> 8);
    f[10] = (uint8_t)(p2 >> 16); f[11] = (uint8_t)(p2 >> 24);
    f[12] = (uint8_t)p3;        f[13] = (uint8_t)(p3 >> 8);
    f[14] = (uint8_t)(p3 >> 16); f[15] = (uint8_t)(p3 >> 24);
}

static int simple_cmd(const uint8_t f[CETUS_FRM_LEN])
{
    uint8_t res[CETUS_FRM_LEN];
    spi_drain_rx();
    if (wait_ready_pair() != 0 || spi_write_frame(f) != 0 ||
        wait_ack() != 0 || read_tagged_bytes(res, CETUS_FRM_LEN) != 0) {
        return -1;
    }
    return (res[0] == 0x81u) ? 0 : -2;
}

static int cetus_download(uint32_t addr, const uint8_t *buf, uint32_t len, uint8_t unit)
{
    uint8_t f[CETUS_FRM_LEN];
    uint8_t res[CETUS_FRM_LEN];
    uint32_t width = 1u << unit;
    if (len == 0u || (len % width) != 0u) {
        return -1;
    }

    build_frame(f, OP_DOWNLOAD, unit, len, addr, len / width);
    spi_drain_rx();
    if (wait_ready_pair() != 0 || spi_write_frame(f) != 0 || wait_ack() != 0) {
        return -1;
    }

    for (uint32_t off = 0; off < len; off += CETUS_FRM_LEN) {
        uint8_t blk[CETUS_FRM_LEN];
        for (uint32_t i = 0; i < CETUS_FRM_LEN; i++) {
            blk[i] = (off + i < len) ? buf[off + i] : 0u;
        }
        if (spi_write_frame(blk) != 0 || wait_ack() != 0) {
            return -1;
        }
    }

    if (read_tagged_bytes(res, CETUS_FRM_LEN) != 0) {
        return -1;
    }
    return (res[0] == 0x81u) ? 0 : -2;
}

int r5_cetus_bringup(void)
{
    uint8_t f[CETUS_FRM_LEN];
    g_cetus_up = 0;
    g_cetus_last_err = 0;
    spi0_configure();

    /* Reset CXD90058 (Cetus) into SPI-COM boot monitor mode */
    mmio_w32(R5_SCU_CP_RESET, 0u);
    mmio_w32(R5_SCU_CP_BOOTMODE, 1u);
    r5_dsb();
    r5_udelay(1000u);
    mmio_w32(R5_SCU_CP_RESET, 1u);
    r5_dsb();
    r5_mdelay(50u);

    uint32_t img_len = (uint32_t)(r5_cetus_agent_end - r5_cetus_agent_start);
    if (img_len == 0u || cetus_download(CETUS_ENTRY_VA, r5_cetus_agent_start, img_len, 2u) != 0) {
        g_cetus_last_err = -1;
        return -1;
    }

    build_frame(f, OP_ENTRY, 0u, 0u, CETUS_ENTRY_VA, 0u);
    if (simple_cmd(f) != 0) {
        g_cetus_last_err = -2;
        return -2;
    }

    r5_mdelay(15u);
    if (r5_cetus_status() != 0) {
        g_cetus_last_err = -3;
        return -3;
    }

    g_cetus_up = 1;
    return 0;
}

void r5_cetus_release_nor_boot(void)
{
    /* Quiesce Mira PL022 SPI0 master so loader_emmc Init SPI starts clean */
    if (g_spi_inited) {
        mmio_w16(SPI0_CR1, 0u);
        mmio_w16(SPI0_ICR, 3u);
        g_spi_inited = 0;
    }
    g_cetus_up = 0;

    /* Reset CXD90058 (Cetus) into normal OSPI-NOR cold boot (CP_BOOTMODE = 0) */
    mmio_w32(R5_SCU_CP_RESET, 0u);
    mmio_w32(R5_SCU_CP_BOOTMODE, 0u);
    r5_dsb();
    r5_udelay(1000u);
    mmio_w32(R5_SCU_CP_RESET, 1u);
    r5_dsb();
}

static uint32_t le32_u8(const uint8_t *p);

int r5_cetus_chainload_prepare(uint32_t *out_p1, uint32_t *out_p2)
{
    if (!g_cetus_up) {
        return -1;
    }
    uint8_t f[CETUS_FRM_LEN];
    uint8_t res[CETUS_FRM_LEN];
    build_frame(f, OP_CL_PREP, 0u, 0u, 0u, 0u);
    spi_drain_rx();
    if (wait_ready_pair() != 0 || spi_write_frame(f) != 0 || wait_ack() != 0 ||
        read_tagged_bytes_tmo(res, CETUS_FRM_LEN, R5_TIMER0_HZ * 2u) != 0) {
        return -2;
    }
    if (out_p1 != NULL) {
        *out_p1 = le32_u8(res + 4);
    }
    if (out_p2 != NULL) {
        *out_p2 = le32_u8(res + 8);
    }
    return (res[0] == 0x81u) ? 0 : -3;
}

int r5_cetus_chainload_go(void)
{
    if (!g_cetus_up) {
        return -1;
    }
    uint8_t f[CETUS_FRM_LEN];
    uint8_t res[CETUS_FRM_LEN];
    build_frame(f, OP_CL_GO, 0u, 0u, 0u, 0u);
    spi_drain_rx();
    if (wait_ready_pair() != 0 || spi_write_frame(f) != 0 || wait_ack() != 0 ||
        read_tagged_bytes_tmo(res, CETUS_FRM_LEN, R5_TIMER0_HZ / 2u) != 0 ||
        res[0] != 0x81u) {
        return -2;
    }

    /*
     * Restore CP_BOOTMODE = 0 WITHOUT resetting Cetus, then quiesce Mira SPI0
     * so both loaders synchronize cleanly at SPI 1st.
     */
    mmio_w32(R5_SCU_CP_BOOTMODE, 0u);
    if (g_spi_inited) {
        mmio_w16(SPI0_CR1, 0u);
        mmio_w16(SPI0_ICR, 3u);
        g_spi_inited = 0;
    }
    g_cetus_up = 0;
    r5_dsb();
    return 0;
}

int r5_cetus_status(void)
{
    uint8_t f[CETUS_FRM_LEN];
    if (!g_spi_inited) {
        spi0_configure();
    }
    build_frame(f, OP_STATUS, 0u, 0u, 0u, 0u);
    return simple_cmd(f);
}

int r5_cetus_is_ready(void)
{
    return g_cetus_up;
}

int r5_cetus_last_error(void)
{
    return g_cetus_last_err;
}

static uint32_t le32_u8(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int r5_cetus_read(uint32_t addr, uint8_t *dst, uint32_t len, uint8_t unit)
{
    uint32_t width = (unit <= 2u) ? (1u << unit) : 0u;
    if (!g_cetus_up || dst == NULL || width == 0u || len == 0u ||
        (addr & (width - 1u)) != 0u || (len & (width - 1u)) != 0u) {
        return -1;
    }

    uint32_t done = 0u;
    while (done < len) {
        uint32_t chunk = len - done;
        if (chunk > CETUS_RD_CHUNK) {
            chunk = CETUS_RD_CHUNK;
        }
        uint8_t f[CETUS_FRM_LEN];
        uint8_t res[CETUS_FRM_LEN];
        build_frame(f, OP_UPLOAD, unit, chunk, addr + done, chunk / width);
        spi_drain_rx();
        if (wait_ready_pair() != 0 || spi_write_frame(f) != 0 || wait_ack() != 0 ||
            read_tagged_bytes(res, CETUS_FRM_LEN) != 0 || res[0] != 0x81u) {
            return -2;
        }
        if (read_tagged_bytes(dst + done, chunk) != 0) {
            return -3;
        }
        done += chunk;
    }
    return 0;
}

int r5_cetus_nor_id(uint32_t *jedec_out, uint32_t *size_out)
{
    if (!g_cetus_up) {
        return -1;
    }
    uint8_t f[CETUS_FRM_LEN];
    uint8_t res[CETUS_FRM_LEN];
    build_frame(f, OP_NOR_ID, 0u, 0u, 0u, 0u);
    spi_drain_rx();
    if (wait_ready_pair() != 0 || spi_write_frame(f) != 0 || wait_ack() != 0 ||
        read_tagged_bytes(res, CETUS_FRM_LEN) != 0 || res[0] != 0x81u) {
        return -2;
    }
    if (size_out != NULL) {
        *size_out = le32_u8(res + 4);
    }
    if (jedec_out != NULL) {
        *jedec_out = le32_u8(res + 8);
    }
    return 0;
}

int r5_cetus_nor_read(uint32_t offset, uint8_t *dst, uint32_t len)
{
    if (!g_cetus_up || dst == NULL || len == 0u ||
        (offset & 3u) != 0u || (len & 3u) != 0u) {
        return -1;
    }

    uint32_t done = 0u;
    while (done < len) {
        uint32_t chunk = len - done;
        if (chunk > CETUS_RD_CHUNK) {
            chunk = CETUS_RD_CHUNK;
        }
        uint8_t f[CETUS_FRM_LEN];
        uint8_t res[CETUS_FRM_LEN];
        build_frame(f, OP_NOR_READ, 0u, 0u, offset + done, chunk);
        spi_drain_rx();
        if (wait_ready_pair() != 0 || spi_write_frame(f) != 0 || wait_ack() != 0 ||
            read_tagged_bytes(res, CETUS_FRM_LEN) != 0 || res[0] != 0x81u) {
            return -2;
        }
        if (read_tagged_bytes(dst + done, chunk) != 0) {
            return -3;
        }
        done += chunk;
    }
    return 0;
}

void r5_cetus_log(const char *msg)
{
    uint8_t line[96];
    uint32_t n = 0u;
    const char *tag = "[mira] ";

    if (!g_cetus_up || msg == NULL) {
        return;
    }
    while (*tag && n + 2u < sizeof(line)) {
        line[n++] = (uint8_t)*tag++;
    }
    while (*msg && n + 2u < sizeof(line)) {
        line[n++] = (uint8_t)*msg++;
    }
    line[n++] = '\n';

    if (cetus_download(CETUS_SCRATCH, line, n, 0u) != 0) {
        return;
    }
    uint8_t f[CETUS_FRM_LEN];
    build_frame(f, OP_UART_TX, 0u, 0u, CETUS_SCRATCH, n);
    (void)simple_cmd(f);
}

void r5_cetus_log_hex(const char *prefix, uint32_t val)
{
    static const char hex[] = "0123456789abcdef";
    char buf[80];
    uint32_t n = 0u;
    while (prefix && *prefix && n + 12u < sizeof(buf)) {
        buf[n++] = *prefix++;
    }
    buf[n++] = ' ';
    buf[n++] = '0';
    buf[n++] = 'x';
    for (int sh = 28; sh >= 0; sh -= 4) {
        buf[n++] = hex[(val >> sh) & 0xFu];
    }
    buf[n] = '\0';
    r5_cetus_log(buf);
}
