/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * CXD90057 SIO0 transport to Darwin system-power MCU (Virtual WDT inspection).
 * Read-only query of Darwin RAM addresses 0x200026FC (4 VWDT counters) and
 * 0x2000003C (3 reload configuration bytes) with CRC-16/CCITT-FALSE framing.
 */
#include "r5_payload.h"

#define DARWIN_FRAME_LEN        0x80u
#define DARWIN_HDR_LEN          6u
#define DARWIN_MAX_READ         0x78u
#define DARWIN_CMD_MEM          0x16u
#define DARWIN_VWDT_COUNTERS    0x200026FCu
#define DARWIN_VWDT_RELOADS     0x2000003Cu

#define SIO0_CTRL               (R5_SIO0_BASE + 0x00u)
#define SIO0_CTRL2              (R5_SIO0_BASE + 0x04u)
#define SIO0_REG08              (R5_SIO0_BASE + 0x08u)
#define SIO0_LEN                (R5_SIO0_BASE + 0x0Cu)
#define SIO0_CFG                (R5_SIO0_BASE + 0x10u)
#define SIO0_RATE_LO            (R5_SIO0_BASE + 0x14u)
#define SIO0_RATE_HI            (R5_SIO0_BASE + 0x18u)
#define SIO0_BUF                (R5_SIO0_BASE + 0x100u)

#define DARWIN_XCS_PORT         4u
#define DARWIN_XCS_MASK         R5_BIT(2)
#define DARWIN_SIO_PINS         (R5_BIT(0) | R5_BIT(1) | R5_BIT(3))

static uint16_t crc16_ccitt_false(const uint8_t *buf, uint32_t len)
{
    uint32_t crc = 0xFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint32_t)buf[i] << 8;
        for (uint32_t b = 0; b < 8u; b++) {
            crc = (crc & 0x8000u) ? ((crc << 1) ^ 0x1021u) : (crc << 1);
        }
        crc &= 0xFFFFu;
    }
    return (uint16_t)crc;
}

static int sio0_exchange(const uint8_t tx[DARWIN_FRAME_LEN],
                         uint8_t rx[DARWIN_FRAME_LEN])
{
    mmio_w32(SIO0_CFG, 0x01000000u);
    mmio_w32(SIO0_RATE_LO, 0x03000000u);
    mmio_w32(SIO0_RATE_HI, 0x00000000u);
    mmio_w32(SIO0_CTRL, 0xD8000000u);
    mmio_w32(SIO0_CTRL2, 0x30000000u);

    mmio_w32(R5_GPIO_WDATA_CLR(DARWIN_XCS_PORT), DARWIN_XCS_MASK);
    r5_udelay(150u);

    mmio_w32(SIO0_REG08, 0u);
    mmio_w32(SIO0_LEN, (DARWIN_FRAME_LEN - 1u) << 24);
    for (uint32_t i = 0; i < DARWIN_FRAME_LEN; i += 4u) {
        uint32_t w = (uint32_t)tx[i] |
                     ((uint32_t)tx[i + 1u] << 8) |
                     ((uint32_t)tx[i + 2u] << 16) |
                     ((uint32_t)tx[i + 3u] << 24);
        mmio_w32(SIO0_BUF + i, w);
    }

    mmio_set32(SIO0_CTRL, R5_BIT(29));
    uint32_t t0 = r5_timer_now();
    while (mmio_r32(SIO0_CTRL) & R5_BIT(29)) {
        if ((uint32_t)(r5_timer_now() - t0) > (R5_TIMER0_HZ / 50u)) {
            mmio_w32(R5_GPIO_WDATA_SET(DARWIN_XCS_PORT), DARWIN_XCS_MASK);
            mmio_w32(SIO0_CTRL, 0xC0000000u);
            mmio_w32(SIO0_CFG, 0u);
            return -1;
        }
    }

    for (uint32_t i = 0; i < DARWIN_FRAME_LEN; i += 4u) {
        uint32_t w = mmio_r32(SIO0_BUF + i);
        rx[i] = (uint8_t)w;
        rx[i + 1u] = (uint8_t)(w >> 8);
        rx[i + 2u] = (uint8_t)(w >> 16);
        rx[i + 3u] = (uint8_t)(w >> 24);
    }

    mmio_w32(R5_GPIO_WDATA_SET(DARWIN_XCS_PORT), DARWIN_XCS_MASK);
    r5_udelay(1200u);

    mmio_w32(SIO0_CTRL, 0xC0000000u);
    mmio_clr32(SIO0_CTRL, R5_BIT(29));
    mmio_w32(SIO0_CFG, 0u);
    return 0;
}

static int darwin_mem_read(uint32_t addr, uint8_t *out, uint32_t len)
{
    uint8_t tx[DARWIN_FRAME_LEN];
    uint8_t rx[DARWIN_FRAME_LEN];

    if (len == 0u || len > DARWIN_MAX_READ) {
        return -1;
    }
    for (uint32_t i = 0; i < DARWIN_FRAME_LEN; i++) {
        tx[i] = 0u;
    }
    tx[0] = DARWIN_CMD_MEM;
    tx[1] = (uint8_t)(addr & 0xFFu);
    tx[2] = (uint8_t)((addr >> 8) & 0xFFu);
    tx[3] = (uint8_t)((addr >> 16) & 0xFFu);
    tx[4] = (uint8_t)((addr >> 24) & 0xFFu);
    tx[5] = (uint8_t)len;

    uint16_t crc = crc16_ccitt_false(tx, DARWIN_FRAME_LEN - 2u);
    tx[DARWIN_FRAME_LEN - 2u] = (uint8_t)(crc & 0xFFu);
    tx[DARWIN_FRAME_LEN - 1u] = (uint8_t)(crc >> 8);

    for (uint32_t tries = 0; tries < 8u; tries++) {
        if (sio0_exchange(tx, rx) != 0) {
            continue;
        }
        uint16_t expect = crc16_ccitt_false(rx, DARWIN_FRAME_LEN - 2u);
        uint16_t got = (uint16_t)((uint16_t)rx[DARWIN_FRAME_LEN - 2u] |
                                  ((uint16_t)rx[DARWIN_FRAME_LEN - 1u] << 8));
        if (expect != got) {
            continue;
        }
        int match = 1;
        for (uint32_t k = 0; k < DARWIN_HDR_LEN; k++) {
            if (rx[k] != tx[k]) {
                match = 0;
                break;
            }
        }
        if (match) {
            for (uint32_t k = 0; k < len; k++) {
                out[k] = rx[DARWIN_HDR_LEN + k];
            }
            return 0;
        }
    }
    return -1;
}

void r5_darwin_init(void)
{
    mmio_w32(R5_GPIO_WDATA_SET(DARWIN_XCS_PORT), DARWIN_XCS_MASK);
    mmio_w32(R5_GPIO_DIR_SET(DARWIN_XCS_PORT), DARWIN_XCS_MASK);
    mmio_w32(R5_GPIO_FUNC_SET(DARWIN_XCS_PORT), DARWIN_XCS_MASK);
    mmio_w32(R5_GPIO_FUNC_CLR(DARWIN_XCS_PORT), DARWIN_SIO_PINS);
    r5_dsb();
}

int r5_darwin_read_vwdt(uint8_t counters[4], uint8_t reloads[3])
{
    if (counters != NULL && darwin_mem_read(DARWIN_VWDT_COUNTERS, counters, 4u) != 0) {
        return -1;
    }
    if (reloads != NULL && darwin_mem_read(DARWIN_VWDT_RELOADS, reloads, 3u) != 0) {
        return -1;
    }
    return 0;
}
