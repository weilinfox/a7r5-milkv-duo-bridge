/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * CXD90058 (Cetus) co-processor bare-metal SPI/UART proxy agent.
 *
 * Runs at 0xFE020000 in Cetus eSRAM after being staged via the Cetus mask
 * BootROM SPI-COM monitor. Initializes Multi-port PL011 UART0 at 115200 8N1
 * and serves SPI0 slave monitor commands from Mira (CXD90057) so Mira can
 * emit Multi-port status logs (e.g. "[mira] fastboot ready") and query CP state.
 */
#include <stdint.h>

#define CP_BIT(n)           (1u << (n))

#define CP_UART0_BASE       0xF1000000ull
#define CP_UART_DR          (CP_UART0_BASE + 0x00u)
#define CP_UART_ECR         (CP_UART0_BASE + 0x04u)
#define CP_UART_FR          (CP_UART0_BASE + 0x18u)
#define CP_UART_IBRD        (CP_UART0_BASE + 0x24u)
#define CP_UART_FBRD        (CP_UART0_BASE + 0x28u)
#define CP_UART_LCRH        (CP_UART0_BASE + 0x2Cu)
#define CP_UART_CR          (CP_UART0_BASE + 0x30u)
#define CP_UART_IMSC        (CP_UART0_BASE + 0x38u)
#define CP_UART_ICR         (CP_UART0_BASE + 0x44u)

#define CP_GPIO3_BASE       0xF1020000ull
#define CP_GPIO3_INEN_SET   (CP_GPIO3_BASE + 0x24u)
#define CP_GPIO3_FUNC_CLR   (CP_GPIO3_BASE + 0x38u)

#define CP_SPI0_BASE        0xF1017000ull
#define CP_SPI_DR           (CP_SPI0_BASE + 0x08u)
#define CP_SPI_SR           (CP_SPI0_BASE + 0x0Cu)

#define CP_SR_TFE           CP_BIT(0)
#define CP_SR_TNF           CP_BIT(1)
#define CP_SR_RFF           CP_BIT(3)
#define CP_SR_BSY           CP_BIT(4)

#define CP_FRAME_LEN        16u
#define CP_POLL_MAX         24000u

#define CP_RDY_BYTE         0xC3u
#define CP_RDY_TAG          0x10u
#define CP_ACK_BYTE         0x3Au
#define CP_ACK_TAG          0x20u
#define CP_RES_TAG          0x30u

#define CP_RES_OK           0x81u
#define CP_RES_ERR          0x00u

#define CP_OP_STATUS        0x11u
#define CP_OP_DOWNLOAD      0x21u
#define CP_OP_UPLOAD        0x22u
#define CP_OP_UART_TX       0x33u
#define CP_OP_NOR_ID        0x41u
#define CP_OP_NOR_READ      0x42u

/* Cadence QSPI/OSPI controller + CXD90058 SCU NOR mux (read-only) */
#define CP_OSPI_BASE        0xF1054000ull
#define CP_OSPI_AHB_BASE    0xDFFE0000ull
#define CP_OSPI_AHB_TRIG    0x0FFE0000u
#define CP_OSPI_CFG         (CP_OSPI_BASE + 0x00u)
#define CP_OSPI_DEVRD       (CP_OSPI_BASE + 0x04u)
#define CP_OSPI_DEVWR       (CP_OSPI_BASE + 0x08u)
#define CP_OSPI_DELAY       (CP_OSPI_BASE + 0x0Cu)
#define CP_OSPI_RDDATACAP   (CP_OSPI_BASE + 0x10u)
#define CP_OSPI_DEVSZ       (CP_OSPI_BASE + 0x14u)
#define CP_OSPI_SRAMPART    (CP_OSPI_BASE + 0x18u)
#define CP_OSPI_INDAHBTRIG  (CP_OSPI_BASE + 0x1Cu)
#define CP_OSPI_DMAPER      (CP_OSPI_BASE + 0x20u)
#define CP_OSPI_REMAPADDR   (CP_OSPI_BASE + 0x24u)
#define CP_OSPI_MODEBIT     (CP_OSPI_BASE + 0x28u)
#define CP_OSPI_SRAMFILL    (CP_OSPI_BASE + 0x2Cu)
#define CP_OSPI_TXTHRESH    (CP_OSPI_BASE + 0x30u)
#define CP_OSPI_RXTHRESH    (CP_OSPI_BASE + 0x34u)
#define CP_OSPI_WRCOMPCTRL  (CP_OSPI_BASE + 0x38u)
#define CP_OSPI_IRQSTAT     (CP_OSPI_BASE + 0x40u)
#define CP_OSPI_INDRD       (CP_OSPI_BASE + 0x60u)
#define CP_OSPI_INDRDWATER  (CP_OSPI_BASE + 0x64u)
#define CP_OSPI_INDRDSTADDR (CP_OSPI_BASE + 0x68u)
#define CP_OSPI_INDRDCNT    (CP_OSPI_BASE + 0x6Cu)
#define CP_OSPI_FLASHCMD    (CP_OSPI_BASE + 0x90u)
#define CP_OSPI_FLASHRDDLO  (CP_OSPI_BASE + 0xA0u)

#define CP_SCU_BASE         0xF1388000ull
#define CP_SCU_OSPI_CLR     (CP_SCU_BASE + 0x218u)
#define CP_SCU_NOR_EN       (CP_SCU_BASE + 0xF20u)

#define CP_NOR_CHUNK_MAX    4096u

struct cetus_mbox_state {
    uint32_t magic;
    uint32_t status;
    uint32_t last_cmd;
    uint32_t cmd_count;
};

volatile struct cetus_mbox_state g_cetus_mbox __attribute__((section(".cetus_mbox")));

static uint8_t g_ack_seq;
static uint8_t g_res_seq;
static int g_tx_err;
static int g_nor_inited;
static uint32_t g_nor_jedec;
static uint32_t g_nor_size;
static uint32_t g_nor_buf[CP_NOR_CHUNK_MAX / 4u];

static inline uint32_t cp_r32(uint64_t addr)
{
    return *(volatile uint32_t *)(uintptr_t)addr;
}

static inline void cp_w32(uint64_t addr, uint32_t val)
{
    *(volatile uint32_t *)(uintptr_t)addr = val;
}

static inline void cp_dsb(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t le32_read(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t bump_seq(uint8_t s)
{
    return (uint8_t)((s & 0xF0u) | ((s + 1u) & 0x0Fu));
}

static void cp_uart_setup(void)
{
    /* Route GPIO3[1:0] to PL011 UART0 (Multi port TX/RX) */
    cp_w32(CP_GPIO3_INEN_SET, 0x01u);
    cp_w32(CP_GPIO3_FUNC_CLR, 0x03u);
    cp_dsb();

    /* 12 MHz UARTCLK -> 115200 bps (IBRD=6, FBRD=33) */
    cp_w32(CP_UART_IMSC, 0u);
    cp_w32(CP_UART_IBRD, 6u);
    cp_w32(CP_UART_FBRD, 0x21u);
    cp_w32(CP_UART_LCRH, 0x70u);
    cp_w32(CP_UART_ECR, 0u);
    cp_w32(CP_UART_ICR, 0xFFFu);
    cp_dsb();
    cp_w32(CP_UART_CR, 0xF01u);
    cp_dsb();
}

static void cp_uart_tx_char(char c)
{
    for (uint32_t i = 0; i < 100000u; i++) {
        if (!(cp_r32(CP_UART_FR) & CP_BIT(5))) {
            break;
        }
    }
    cp_w32(CP_UART_DR, (uint8_t)c);
}

static void cp_uart_tx_str(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            cp_uart_tx_char('\r');
        }
        cp_uart_tx_char(*s++);
    }
}

static int spi_wait(uint32_t bit, int want_one)
{
    for (uint32_t i = 0; i < CP_POLL_MAX; i++) {
        uint32_t sr = cp_r32(CP_SPI_SR);
        if (want_one ? (sr & bit) : !(sr & bit)) {
            return 0;
        }
    }
    return -1;
}

static void spi_flush_rx(void)
{
    (void)spi_wait(CP_SR_BSY, 0);
    for (uint32_t i = 0; i < 8u; i++) {
        (void)cp_r32(CP_SPI_DR);
    }
}

static void spi_arm_ready(uint8_t data, uint8_t tag)
{
    (void)spi_wait(CP_SR_BSY, 0);
    while (!(cp_r32(CP_SPI_SR) & CP_SR_TNF)) {
    }
    cp_w32(CP_SPI_DR, 0xFFFFu);
    while (!(cp_r32(CP_SPI_SR) & CP_SR_TNF)) {
    }
    cp_w32(CP_SPI_DR, (uint32_t)data | ((uint32_t)tag << 8));
    while (!(cp_r32(CP_SPI_SR) & CP_SR_TFE)) {
    }
}

static int spi_push_ack(uint8_t data, uint8_t tag)
{
    if (spi_wait(CP_SR_BSY, 0) != 0) {
        return -1;
    }
    cp_w32(CP_SPI_DR, 0xFFFFu);
    cp_w32(CP_SPI_DR, (uint32_t)data | ((uint32_t)tag << 8));
    return spi_wait(CP_SR_TFE, 1);
}

static void spi_push_res_byte(uint8_t b)
{
    if (g_tx_err) {
        return;
    }
    if (spi_wait(CP_SR_TNF, 1) != 0) {
        g_tx_err = 1;
        return;
    }
    cp_w32(CP_SPI_DR, (uint32_t)b | ((uint32_t)g_res_seq << 8));
    g_res_seq = bump_seq(g_res_seq);
}

static void spi_reply_hdr_ext(uint8_t status, uint32_t p1, uint32_t p2)
{
    uint8_t hdr[CP_FRAME_LEN];
    for (uint32_t i = 0; i < CP_FRAME_LEN; i++) {
        hdr[i] = 0u;
    }
    hdr[0] = status;
    hdr[4] = (uint8_t)(p1 & 0xFFu);
    hdr[5] = (uint8_t)((p1 >> 8) & 0xFFu);
    hdr[6] = (uint8_t)((p1 >> 16) & 0xFFu);
    hdr[7] = (uint8_t)((p1 >> 24) & 0xFFu);
    hdr[8] = (uint8_t)(p2 & 0xFFu);
    hdr[9] = (uint8_t)((p2 >> 8) & 0xFFu);
    hdr[10] = (uint8_t)((p2 >> 16) & 0xFFu);
    hdr[11] = (uint8_t)((p2 >> 24) & 0xFFu);
    for (uint32_t i = 0; i < CP_FRAME_LEN; i++) {
        spi_push_res_byte(hdr[i]);
    }
}

static void spi_reply_hdr(uint8_t status, uint32_t count)
{
    spi_reply_hdr_ext(status, count, 0u);
}

static int spi_read_frame(uint8_t frame[CP_FRAME_LEN])
{
    if (spi_wait(CP_SR_RFF, 1) != 0 || spi_wait(CP_SR_BSY, 0) != 0) {
        return -1;
    }
    for (uint32_t i = 0; i < CP_FRAME_LEN; i += 2u) {
        uint32_t w = cp_r32(CP_SPI_DR);
        frame[i] = (uint8_t)(w & 0xFFu);
        frame[i + 1u] = (uint8_t)((w >> 8) & 0xFFu);
    }
    return 0;
}

static uint32_t unit_width(uint8_t u)
{
    return (u <= 2u) ? (1u << u) : 0u;
}

static void cmd_upload(const uint8_t *cmd)
{
    uint32_t width = unit_width(cmd[1]);
    uint32_t addr = le32_read(cmd + 8);
    uint32_t count = le32_read(cmd + 12);
    if (width == 0u || count == 0u || (addr & (width - 1u)) != 0u) {
        spi_reply_hdr(CP_RES_ERR, 0u);
        return;
    }
    spi_reply_hdr(CP_RES_OK, count * width);
    for (uint32_t i = 0; i < count; i++) {
        uintptr_t p = (uintptr_t)((uint64_t)addr + (uint64_t)i * width);
        uint32_t v = (width == 4u) ? *(volatile uint32_t *)p
                   : (width == 2u) ? *(volatile uint16_t *)p
                                   : *(volatile uint8_t *)p;
        for (uint32_t k = 0; k < width; k++) {
            spi_push_res_byte((uint8_t)(v >> (k * 8u)));
        }
    }
}

static void cmd_download(const uint8_t *cmd)
{
    uint32_t width = unit_width(cmd[1]);
    uint32_t addr = le32_read(cmd + 8);
    uint32_t count = le32_read(cmd + 12);
    if (width == 0u || count == 0u || (addr & (width - 1u)) != 0u) {
        spi_reply_hdr(CP_RES_ERR, 0u);
        return;
    }
    uint32_t done = 0u;
    while (done < count) {
        uint8_t blk[CP_FRAME_LEN];
        if (spi_read_frame(blk) != 0) {
            g_tx_err = 1;
            return;
        }
        for (uint32_t i = 0; i + width <= CP_FRAME_LEN && done < count; i += width) {
            uint32_t v = 0u;
            for (uint32_t k = 0; k < width; k++) {
                v |= (uint32_t)blk[i + k] << (k * 8u);
            }
            uintptr_t p = (uintptr_t)((uint64_t)addr + (uint64_t)done * width);
            if (width == 4u) {
                *(volatile uint32_t *)p = v;
            } else if (width == 2u) {
                *(volatile uint16_t *)p = (uint16_t)v;
            } else {
                *(volatile uint8_t *)p = (uint8_t)v;
            }
            done++;
        }
        if (spi_push_ack(CP_ACK_BYTE, g_ack_seq) != 0) {
            g_tx_err = 1;
            return;
        }
        g_ack_seq = bump_seq(g_ack_seq);
        spi_flush_rx();
    }
    spi_reply_hdr(CP_RES_OK, 0u);
}

static void cmd_uart_tx(const uint8_t *cmd)
{
    uint32_t addr = le32_read(cmd + 8);
    uint32_t len = le32_read(cmd + 12);
    if (len == 0u || len > 512u) {
        spi_reply_hdr(CP_RES_ERR, 0u);
        return;
    }
    const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)addr;
    for (uint32_t i = 0; i < len; i++) {
        char c = (char)p[i];
        if (c == '\n') {
            cp_uart_tx_char('\r');
        }
        cp_uart_tx_char(c);
    }
    spi_reply_hdr(CP_RES_OK, 0u);
}

static int ospi_wait_idle(void)
{
    for (uint32_t i = 0; i < CP_POLL_MAX; i++) {
        if (cp_r32(CP_OSPI_CFG) & CP_BIT(31)) {
            return 0;
        }
    }
    return -1;
}

static int ospi_ensure_init(void)
{
    if (g_nor_inited) {
        return 0;
    }

    cp_w32(CP_SCU_NOR_EN, 1u);
    cp_dsb();
    for (volatile uint32_t i = 0; i < 100000u; i++) {
    }
    cp_w32(CP_SCU_OSPI_CLR, CP_BIT(4) | CP_BIT(5));
    cp_dsb();

    if (ospi_wait_idle() != 0) {
        return -1;
    }
    cp_w32(CP_OSPI_CFG, cp_r32(CP_OSPI_CFG) & ~CP_BIT(0));
    cp_dsb();

    /* Single-I/O 4-byte READ (0x13) indirect mode matching Cadence OSPI */
    cp_w32(CP_OSPI_DELAY,      0x06060303u);
    cp_w32(CP_OSPI_RDDATACAP,  0x00000021u);
    cp_w32(CP_OSPI_DEVSZ,      0x00101003u);
    cp_w32(CP_OSPI_DEVRD,      0x00000013u);
    cp_w32(CP_OSPI_DEVWR,      0x00000002u);
    cp_w32(CP_OSPI_SRAMPART,   0x00000080u);
    cp_w32(CP_OSPI_INDAHBTRIG, CP_OSPI_AHB_TRIG);
    cp_w32(CP_OSPI_INDRDWATER, 0x00000040u);
    cp_w32(CP_OSPI_REMAPADDR,  0x00000000u);
    cp_w32(CP_OSPI_DMAPER,     0x00000602u);
    cp_w32(CP_OSPI_MODEBIT,    0x00000200u);
    cp_w32(CP_OSPI_TXTHRESH,   1u);
    cp_w32(CP_OSPI_RXTHRESH,   1u);
    cp_w32(CP_OSPI_WRCOMPCTRL, 0x00010005u);
    cp_w32(CP_OSPI_IRQSTAT,    0xFFFFFFFFu);
    cp_dsb();
    cp_w32(CP_OSPI_CFG,        0x00088041u);
    cp_dsb();
    if (ospi_wait_idle() != 0) {
        return -1;
    }

    /* Probe JEDEC RDID (0x9F, 3 bytes) via STIG */
    uint32_t stig = (0x9Fu << 24) | CP_BIT(23) | (2u << 20);
    cp_w32(CP_OSPI_FLASHCMD, stig);
    cp_dsb();
    cp_w32(CP_OSPI_FLASHCMD, stig | CP_BIT(0));
    cp_dsb();
    uint32_t wait = 0;
    while (wait < CP_POLL_MAX && (cp_r32(CP_OSPI_FLASHCMD) & CP_BIT(1))) {
        wait++;
    }
    if (wait == CP_POLL_MAX) {
        return -1;
    }

    uint32_t id = cp_r32(CP_OSPI_FLASHRDDLO) & 0x00FFFFFFu;
    uint32_t mfg = id & 0xFFu;
    uint32_t cap = (id >> 16) & 0xFFu;
    /* Macronix 1.8V octal NOR (+0x20) & Micron >=512Mb BCD (0x20..0x22 -> 26..28) */
    uint32_t shift = cap;
    if (mfg == 0xC2u && cap >= 0x34u && cap <= 0x3Cu) {
        shift = cap - 0x20u;
    } else if (mfg == 0x2Cu && cap >= 0x20u && cap <= 0x22u) {
        shift = cap - 0x06u;
    }
    if (mfg == 0x00u || mfg == 0xFFu || shift < 0x14u || shift > 0x1Cu) {
        return -1;
    }
    g_nor_jedec = id;
    g_nor_size = 1u << shift;
    g_nor_inited = 1;
    return 0;
}

static void cmd_nor_id(void)
{
    if (ospi_ensure_init() != 0) {
        spi_reply_hdr(CP_RES_ERR, 0u);
        return;
    }
    spi_reply_hdr_ext(CP_RES_OK, g_nor_size, g_nor_jedec);
}

static void cmd_nor_read(const uint8_t *cmd)
{
    uint32_t off = le32_read(cmd + 8);
    uint32_t len = le32_read(cmd + 12);
    if (ospi_ensure_init() != 0 || len == 0u || (len & 3u) != 0u ||
        len > CP_NOR_CHUNK_MAX || off >= g_nor_size || len > g_nor_size - off) {
        spi_reply_hdr(CP_RES_ERR, 0u);
        return;
    }

    cp_w32(CP_OSPI_INDRD, CP_BIT(5));
    cp_w32(CP_OSPI_INDRDSTADDR, off);
    cp_w32(CP_OSPI_INDRDCNT, len);
    cp_dsb();
    cp_w32(CP_OSPI_INDRD, CP_BIT(0));
    cp_dsb();

    uint32_t words = len / 4u;
    uint32_t got = 0u;
    uint32_t guard = 0u;
    while (got < words) {
        uint32_t fill = cp_r32(CP_OSPI_SRAMFILL) & 0xFFFFu;
        if (fill == 0u) {
            if (++guard > CP_POLL_MAX) {
                cp_w32(CP_OSPI_INDRD, CP_BIT(1) | CP_BIT(5));
                cp_dsb();
                g_nor_inited = 0;
                spi_reply_hdr(CP_RES_ERR, 0u);
                return;
            }
            continue;
        }
        guard = 0u;
        while (fill-- && got < words) {
            g_nor_buf[got++] = cp_r32(CP_OSPI_AHB_BASE);
        }
    }
    cp_w32(CP_OSPI_INDRD, CP_BIT(5));
    cp_dsb();

    spi_reply_hdr(CP_RES_OK, len);
    const uint8_t *bp = (const uint8_t *)g_nor_buf;
    for (uint32_t i = 0; i < len; i++) {
        spi_push_res_byte(bp[i]);
    }
}

void cetus_agent_main(void)
{
    cp_uart_setup();
    cp_uart_tx_str("[cetus] hello uart!\n");

    g_cetus_mbox.magic = 0x52354350u; /* "R5CP" */
    g_cetus_mbox.status = 1u;
    g_cetus_mbox.last_cmd = 0u;
    g_cetus_mbox.cmd_count = 0u;

    for (;;) {
        uint8_t cmd[CP_FRAME_LEN];
        uint8_t rdy = CP_RDY_TAG;
        g_ack_seq = CP_ACK_TAG;
        g_res_seq = CP_RES_TAG;
        g_tx_err = 0;

        spi_arm_ready(CP_RDY_BYTE, rdy);
        rdy = bump_seq(rdy);
        spi_arm_ready(CP_RDY_BYTE, rdy);
        spi_flush_rx();

        if (spi_read_frame(cmd) != 0) {
            spi_flush_rx();
            continue;
        }
        if (spi_push_ack(CP_ACK_BYTE, g_ack_seq) != 0) {
            spi_flush_rx();
            continue;
        }
        g_ack_seq = bump_seq(g_ack_seq);
        spi_flush_rx();

        g_cetus_mbox.last_cmd = cmd[0];
        g_cetus_mbox.cmd_count++;

        switch (cmd[0]) {
        case CP_OP_STATUS:
            spi_reply_hdr(CP_RES_OK, 0u);
            break;
        case CP_OP_UPLOAD:
            cmd_upload(cmd);
            break;
        case CP_OP_DOWNLOAD:
            cmd_download(cmd);
            break;
        case CP_OP_UART_TX:
            cmd_uart_tx(cmd);
            break;
        case CP_OP_NOR_ID:
            cmd_nor_id();
            break;
        case CP_OP_NOR_READ:
            cmd_nor_read(cmd);
            break;
        default:
            spi_reply_hdr(CP_RES_ERR, 0u);
            break;
        }

        if (g_tx_err) {
            spi_flush_rx();
        }
    }
}
