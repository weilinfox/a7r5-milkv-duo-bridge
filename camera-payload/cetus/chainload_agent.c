/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * CXD90058 (Cetus) bare-metal pure-RAM chainload agent (Route A Stage 1b/2).
 *
 * Runs at 0xFE020000 in Cetus eSRAM after being staged by Mira over PL022 SPI0.
 * Strictly read-only on Cetus OSPI-NOR (ZERO flash writes) and contains ZERO
 * hardcoded Sony keys or firmware bytes:
 *   - Serves SPI0 slave logging (OP 0x11/0x21/0x33) so Mira can print progress
 *     on Multi-port PL011 UART0 (115200 8N1).
 *   - OP 0x51 (PREPARE_NOR): invokes Cetus's own mapped silicon BootROM
 *     OSPI-NOR loader/SPAcc decryptor (0xFFFF18F4/1F94/45DC/3F64/4620) to
 *     decrypt EXBL + DGU + LdrBkup + loader_nor.bin into 0xFE040000..0xFE062000,
 *     patches read_spi_boot_mode (0xFE053B94) -> 0 so Common Table 1 (SPI 1st
 *     + ospi_load_cp_app_b) runs, and hooks ospi_load_cp_app_b (0xFE058934)
 *     for Stage 2 in-RAM cpapp-b.bin patching.
 *   - OP 0x52 (GO_NOR): replies OK over SPI0, disables SPI0 slave, clears Cetus
 *     error pin (0xF1388F18 = 1), invalidates I-cache, and jumps to 0xFE049000.
 */
#include <stdint.h>

#define CP_BIT(n)               (1u << (n))

#define CP_UART0_BASE           0xF1000000ull
#define CP_UART_DR              (CP_UART0_BASE + 0x00u)
#define CP_UART_ECR             (CP_UART0_BASE + 0x04u)
#define CP_UART_FR              (CP_UART0_BASE + 0x18u)
#define CP_UART_IBRD            (CP_UART0_BASE + 0x24u)
#define CP_UART_FBRD            (CP_UART0_BASE + 0x28u)
#define CP_UART_LCRH            (CP_UART0_BASE + 0x2Cu)
#define CP_UART_CR              (CP_UART0_BASE + 0x30u)
#define CP_UART_IMSC            (CP_UART0_BASE + 0x38u)
#define CP_UART_ICR             (CP_UART0_BASE + 0x44u)

#define CP_GPIO3_BASE           0xF1020000ull
#define CP_GPIO3_INEN           (CP_GPIO3_BASE + 0x20u)
#define CP_GPIO3_INEN_SET       (CP_GPIO3_BASE + 0x24u)
#define CP_GPIO3_INEN_CLR       (CP_GPIO3_BASE + 0x28u)
#define CP_GPIO3_FUNC           (CP_GPIO3_BASE + 0x30u)
#define CP_GPIO3_FUNC_SET       (CP_GPIO3_BASE + 0x34u)
#define CP_GPIO3_FUNC_CLR       (CP_GPIO3_BASE + 0x38u)

#define CP_SPI0_BASE            0xF1017000ull
#define CP_SPI_CR1              (CP_SPI0_BASE + 0x04u)
#define CP_SPI_DR               (CP_SPI0_BASE + 0x08u)
#define CP_SPI_SR               (CP_SPI0_BASE + 0x0Cu)

#define CP_SCU_BASE             0xF1388000ull
#define CP_SCU_ERR_OUT          (CP_SCU_BASE + 0xF18u)
#define CP_SCU_NOR_EN           (CP_SCU_BASE + 0xF20u)

#define CP_SR_TFE               CP_BIT(0)
#define CP_SR_TNF               CP_BIT(1)
#define CP_SR_RFF               CP_BIT(3)
#define CP_SR_BSY               CP_BIT(4)

#define CP_FRAME_LEN            16u
#define CP_POLL_MAX             24000u

#define CP_RDY_BYTE             0xC3u
#define CP_RDY_TAG              0x10u
#define CP_ACK_BYTE             0x3Au
#define CP_ACK_TAG              0x20u
#define CP_RES_TAG              0x30u
#define CP_RES_OK               0x81u
#define CP_RES_ERR              0x00u

#define CP_OP_STATUS            0x11u
#define CP_OP_DOWNLOAD          0x21u
#define CP_OP_UART_TX           0x33u
#define CP_OP_CHAINLOAD_PREP    0x51u
#define CP_OP_CHAINLOAD_GO      0x52u

/* Verified CXD90058 Cetus silicon BootROM OSPI-NOR boot helpers */
#define CP_BROM_TIMER_INIT      0xFFFF18F4ull
#define CP_BROM_UDELAY          0xFFFF57E8ull
#define CP_BROM_CRYPTO_INIT     0xFFFF1F94ull
#define CP_BROM_OSPI_INIT       0xFFFF45DCull
#define CP_BROM_LOAD_NOR        0xFFFF3F64ull
#define CP_BROM_HANDOFF_MBOX    0xFFFF4620ull

/* Verified NOR Loader Ver.00.68 RAM hook/patch sites (strict pre-image check) */
#define LNOR_ENTRY_VA           0xFE049000ull
#define LNOR_READ_BOOTMODE_VA   0xFE053B94ull
#define LNOR_READ_BOOTMODE_W0   0x5291E208u /* mov  w8, #0x8f10 */
#define LNOR_READ_BOOTMODE_W1   0x72BE2708u /* movk w8, #0xf138, lsl #16 */

#define LNOR_CPAPP_BL_VA        0xFE058934ull
#define LNOR_CPAPP_BL_ORIG      0x940000D4u /* bl   #0xfe058c84 */
#define LNOR_CPAPP_ORIG_FN      0xFE058C84ull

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
static int g_nor_prepared;
static uint32_t g_lnor_entry;
static uint32_t g_saved_gpio3_inen;
static uint32_t g_saved_gpio3_func;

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
    g_saved_gpio3_inen = cp_r32(CP_GPIO3_INEN);
    g_saved_gpio3_func = cp_r32(CP_GPIO3_FUNC);
    cp_w32(CP_GPIO3_INEN_SET, 0x01u);
    cp_w32(CP_GPIO3_FUNC_CLR, 0x03u);
    cp_dsb();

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

static void cp_uart_drain(void)
{
    for (uint32_t i = 0; i < 200000u; i++) {
        if (!(cp_r32(CP_UART_FR) & CP_BIT(3))) {
            break;
        }
    }
}

static void cp_uart_teardown(void)
{
    cp_uart_drain();
    cp_w32(CP_UART_CR, 0u);
    cp_w32(CP_UART_IMSC, 0u);
    cp_w32(CP_UART_ICR, 0xFFFu);
    if ((g_saved_gpio3_inen & 0x01u) == 0u) {
        cp_w32(CP_GPIO3_INEN_CLR, 0x01u);
    }
    if ((g_saved_gpio3_func & 0x03u) != 0u) {
        cp_w32(CP_GPIO3_FUNC_SET, g_saved_gpio3_func & 0x03u);
    }
    cp_dsb();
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

static void cmd_download(const uint8_t *cmd)
{
    uint32_t width = (cmd[1] <= 2u) ? (1u << cmd[1]) : 0u;
    uint32_t addr = le32_read(cmd + 8);
    uint32_t count = le32_read(cmd + 12);
    if (width == 0u || count == 0u || (addr & (width - 1u)) != 0u) {
        spi_reply_hdr_ext(CP_RES_ERR, 0u, 0u);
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
    spi_reply_hdr_ext(CP_RES_OK, count * width, 0u);
}

static void cmd_uart_tx(const uint8_t *cmd)
{
    uint32_t addr = le32_read(cmd + 8);
    uint32_t len = le32_read(cmd + 12);
    if (len > 1024u) {
        len = 1024u;
    }
    const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)addr;
    for (uint32_t i = 0; i < len; i++) {
        char c = (char)p[i];
        if (c == '\n') {
            cp_uart_tx_char('\r');
        }
        cp_uart_tx_char(c);
    }
    spi_reply_hdr_ext(CP_RES_OK, len, 0u);
}

/*
 * Invoked by Cetus loader_nor.bin at 0xFE058934 (ospi_load_cp_app_b) with MMU ON.
 * Calls original OSPI load function (0xFE058C84) so cpapp-b.bin is fully resident
 * in Cetus DRAM (0x00108000..0x011D4C20), ready for Stage 2 in-RAM patching.
 */
static int r5_cetus_cpapp_hook(uint32_t dst_addr, uint32_t nor_off, uint32_t len)
{
    typedef int (*orig_load_fn)(uint32_t, uint32_t, uint32_t);
    int rc = ((orig_load_fn)(uintptr_t)LNOR_CPAPP_ORIG_FN)(dst_addr, nor_off, len);
    if (rc != 0) {
        return rc;
    }
    cp_dsb();
    return 0;
}

static uint32_t encode_bl(uint64_t from_va, uint64_t to_va)
{
    int64_t diff = (int64_t)to_va - (int64_t)from_va;
    return 0x94000000u | (((uint32_t)(diff >> 2)) & 0x03FFFFFFu);
}

static int prepare_loader_nor(uint32_t *err_stage)
{
    typedef void (*void_fn)(void);
    typedef int (*int_fn)(void);
    typedef int (*ospi_init_fn)(uint32_t);

    /* Enable Cetus internal OSPI-NOR mux (matches BootROM 0xFFFF1670..0xFFFF167C) */
    cp_w32(CP_SCU_NOR_EN, 1u);
    cp_dsb();

    ((void_fn)(uintptr_t)CP_BROM_TIMER_INIT)();
    ((void (*)(uint32_t))(uintptr_t)CP_BROM_UDELAY)(0x12Cu);

    int rc = ((int_fn)(uintptr_t)CP_BROM_CRYPTO_INIT)();
    if (rc != 0) {
        *err_stage = 1u;
        return rc;
    }
    rc = ((ospi_init_fn)(uintptr_t)CP_BROM_OSPI_INIT)(0u);
    if (rc != 0) {
        *err_stage = 2u;
        return rc;
    }
    rc = ((int_fn)(uintptr_t)CP_BROM_LOAD_NOR)();
    if (rc != 0) {
        *err_stage = 3u;
        return rc;
    }
    ((void_fn)(uintptr_t)CP_BROM_HANDOFF_MBOX)();
    cp_dsb();

    /* Sanity-check decrypted NOR Loader Ver.00.68 entry prologue */
    uint32_t entry = cp_r32(0xFE00500Cull);
    if (entry != (uint32_t)LNOR_ENTRY_VA ||
        cp_r32(LNOR_ENTRY_VA + 4u) != 0xD518C001u) {
        *err_stage = 4u;
        return -4;
    }

    /*
     * Force read_spi_boot_mode (0xFE053B94) -> 0 so loader_nor.bin takes
     * Common Table 1 (SPI 1st + ospi_load_cp_app_b) regardless of SPI-COM boot.
     */
    if (cp_r32(LNOR_READ_BOOTMODE_VA) != LNOR_READ_BOOTMODE_W0 ||
        cp_r32(LNOR_READ_BOOTMODE_VA + 4u) != LNOR_READ_BOOTMODE_W1) {
        *err_stage = 5u;
        return -5;
    }
    cp_w32(LNOR_READ_BOOTMODE_VA, 0x52800000u);      /* mov w0, #0 */
    cp_w32(LNOR_READ_BOOTMODE_VA + 4u, 0xD65F03C0u); /* ret */

    /* Install AAPCS64 hook at ospi_load_cp_app_b (0xFE058934) */
    if (cp_r32(LNOR_CPAPP_BL_VA) != LNOR_CPAPP_BL_ORIG) {
        *err_stage = 6u;
        return -6;
    }
    cp_w32(LNOR_CPAPP_BL_VA,
           encode_bl(LNOR_CPAPP_BL_VA, (uint64_t)(uintptr_t)&r5_cetus_cpapp_hook));
    cp_dsb();

    g_lnor_entry = entry;
    g_nor_prepared = 1;
    *err_stage = 0u;
    return 0;
}

static void jump_to_loader_nor(uint32_t entry_addr) __attribute__((noreturn));
static void jump_to_loader_nor(uint32_t entry_addr)
{
    /* Wait for final SPI0 ACK bytes to shift out, then quiesce SPI0 slave */
    (void)spi_wait(CP_SR_TFE, 1);
    (void)spi_wait(CP_SR_BSY, 0);
    cp_w32(CP_SPI_CR1, 0u);

    /* Restore UART0 & GPIO3 back to cold-reset defaults before loader_nor */
    cp_uart_teardown();

    /* Clear SPI-COM BootROM markers so eSRAM matches native OSPI-NOR boot */
    cp_w32(0xFE010000ull, 0u);
    cp_w32(0xFE01081Cull, 0u);

    /* Clear Cetus error request pin (matches BootROM 0xFFFF1608 -> 0xFFFF18AC(0)) */
    cp_w32(CP_SCU_ERR_OUT, 1u);
    cp_dsb();

    /* Match Cetus BootROM 0xFFFF61BC..0xFFFF61C8 */
    __asm__ volatile(
        "msr daifset, #0xf\n\t"
        "dsb sy\n\t"
        "ic iallu\n\t"
        "dsb sy\n\t"
        "isb\n\t"
        "mov x0, %0\n\t"
        "br x0\n\t"
        :
        : "r"((uint64_t)entry_addr)
        : "x0", "memory"
    );
    for (;;) {
        __asm__ volatile("wfe");
    }
}

void cetus_agent_main(void)
{
    cp_uart_setup();
    cp_uart_tx_str("[cetus] chainload agent up\n");

    g_cetus_mbox.magic = 0x5235434Cu; /* "R5CL" */
    g_cetus_mbox.status = 1u;
    g_cetus_mbox.last_cmd = 0u;
    g_cetus_mbox.cmd_count = 0u;
    cp_dsb();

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
        cp_dsb();

        switch (cmd[0]) {
        case CP_OP_STATUS:
            spi_reply_hdr_ext(CP_RES_OK, 0u, 0u);
            break;
        case CP_OP_DOWNLOAD:
            cmd_download(cmd);
            break;
        case CP_OP_UART_TX:
            cmd_uart_tx(cmd);
            break;
        case CP_OP_CHAINLOAD_PREP: {
            uint32_t stage = 0u;
            int rc = prepare_loader_nor(&stage);
            if (rc == 0) {
                cp_uart_tx_str("[cetus] loader_nor decrypted + hooked\n");
                spi_reply_hdr_ext(CP_RES_OK, g_lnor_entry, 0u);
            } else {
                cp_uart_tx_str("[cetus] loader_nor prep failed\n");
                spi_reply_hdr_ext(CP_RES_ERR, stage, (uint32_t)(-rc));
            }
            break;
        }
        case CP_OP_CHAINLOAD_GO:
            if (!g_nor_prepared) {
                spi_reply_hdr_ext(CP_RES_ERR, 1u, 0u);
                break;
            }
            cp_uart_tx_str("[cetus] jumping 0xfe049000\n");
            cp_uart_drain();
            spi_reply_hdr_ext(CP_RES_OK, g_lnor_entry, 0u);
            jump_to_loader_nor(g_lnor_entry);
            break;
        default:
            spi_reply_hdr_ext(CP_RES_ERR, 0u, 0u);
            break;
        }

        if (g_tx_err) {
            spi_flush_rx();
        }
    }
}
