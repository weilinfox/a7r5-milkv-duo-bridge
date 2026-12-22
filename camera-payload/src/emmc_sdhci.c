/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Arasan SDHCI eMMC PIO driver for CXD90057 (Mira) at 0xF10D6000.
 * Performs standard JEDEC eMMC identification (CMD0/1/2/3/7/6), EXT_CSD[179]
 * hardware partition selection, and 512-byte PIO block reads (CMD17/CMD18).
 */
#include "r5_payload.h"

#define SDHCI_CMD_INHIBIT       R5_BIT(0)
#define SDHCI_DAT_INHIBIT       R5_BIT(1)
#define SDHCI_INT_CMD_DONE      R5_BIT(0)
#define SDHCI_INT_XFER_DONE     R5_BIT(1)
#define SDHCI_INT_BUF_RD_RDY    R5_BIT(5)
#define SDHCI_INT_ERR           R5_BIT(15)

#define SDHCI_TRNS_BLKCNT_EN    R5_BIT(1)
#define SDHCI_TRNS_AUTOCMD12    R5_BIT(2)
#define SDHCI_TRNS_READ         R5_BIT(4)
#define SDHCI_TRNS_MULTI        R5_BIT(5)

#define CMD_RESP_NONE           0x00u
#define CMD_RESP_R2             0x01u
#define CMD_RESP_R1             0x02u
#define CMD_RESP_R1B            0x03u
#define CMD_CRC_CHK             R5_BIT(3)
#define CMD_IDX_CHK             R5_BIT(4)
#define CMD_HAS_DATA            R5_BIT(5)

#define TMO_CMD                 (R5_TIMER0_HZ / 2u)
#define TMO_BUSY                (R5_TIMER0_HZ)

static int g_mmc_ready;
static uint32_t g_boot_sectors;

static void sdhci_sw_reset(uint8_t bits)
{
    uint32_t t0 = r5_timer_now();
    mmio_w8(R5_SDHCI_SWRESET, bits);
    while (mmio_r8(R5_SDHCI_SWRESET) & bits) {
        if ((uint32_t)(r5_timer_now() - t0) > TMO_CMD) {
            break;
        }
    }
}

static __attribute__((noinline)) void sdhci_clear_fault(void)
{
    sdhci_sw_reset(R5_BIT(1) | R5_BIT(2));
    mmio_w16(R5_SDHCI_INT_STS, mmio_r16(R5_SDHCI_INT_STS));
    mmio_w16(R5_SDHCI_ERR_STS, mmio_r16(R5_SDHCI_ERR_STS));
}

static int sdhci_wait_pstate(uint32_t mask)
{
    uint32_t t0 = r5_timer_now();
    while (mmio_r32(R5_SDHCI_PSTATE) & mask) {
        if ((uint32_t)(r5_timer_now() - t0) > TMO_CMD) {
            return -1;
        }
    }
    return 0;
}

static int sdhci_wait_irq(uint16_t mask, uint32_t timeout)
{
    uint32_t t0 = r5_timer_now();
    for (;;) {
        uint16_t st = mmio_r16(R5_SDHCI_INT_STS);
        if (st & SDHCI_INT_ERR) {
            mmio_w16(R5_SDHCI_ERR_STS, mmio_r16(R5_SDHCI_ERR_STS));
            mmio_w16(R5_SDHCI_INT_STS, st);
            sdhci_clear_fault();
            return -2;
        }
        if (st & mask) {
            mmio_w16(R5_SDHCI_INT_STS, mask);
            return 0;
        }
        if ((uint32_t)(r5_timer_now() - t0) > timeout) {
            sdhci_clear_fault();
            return -3;
        }
    }
}

static int sdhci_issue_cmd(uint8_t idx, uint32_t arg, uint16_t flags, int with_data)
{
    uint32_t inh = (with_data || ((flags & 3u) == CMD_RESP_R1B))
                 ? (SDHCI_CMD_INHIBIT | SDHCI_DAT_INHIBIT)
                 : SDHCI_CMD_INHIBIT;
    if (sdhci_wait_pstate(inh) != 0) {
        sdhci_clear_fault();
        if (sdhci_wait_pstate(SDHCI_CMD_INHIBIT) != 0) {
            return -1;
        }
    }

    mmio_w16(R5_SDHCI_INT_STS, mmio_r16(R5_SDHCI_INT_STS));
    mmio_w16(R5_SDHCI_ERR_STS, mmio_r16(R5_SDHCI_ERR_STS));
    mmio_w32(R5_SDHCI_ARG, arg);
    r5_dsb();
    mmio_w16(R5_SDHCI_CMD, (uint16_t)(((uint16_t)idx << 8) | flags));
    r5_dsb();

    return sdhci_wait_irq(SDHCI_INT_CMD_DONE, TMO_CMD);
}

static int mmc_cmd(uint8_t idx, uint32_t arg, uint16_t flags, uint32_t *resp_out)
{
    int rc = sdhci_issue_cmd(idx, arg, flags, 0);
    if (resp_out != NULL) {
        *resp_out = mmio_r32(R5_SDHCI_RESP0);
    }
    if (rc == 0 && (flags & 3u) == CMD_RESP_R1B) {
        rc = sdhci_wait_irq(SDHCI_INT_XFER_DONE, TMO_BUSY);
    }
    return rc;
}

static void sdhci_set_div(uint32_t div)
{
    uint16_t clk = mmio_r16(R5_SDHCI_CLKCTL);
    mmio_w16(R5_SDHCI_CLKCTL, (uint16_t)(clk & ~R5_BIT(2)));

    clk = (uint16_t)(((div & 0xFFu) << 8) | (((div >> 8) & 0x3u) << 6) | R5_BIT(0));
    mmio_w16(R5_SDHCI_CLKCTL, clk);

    uint32_t t0 = r5_timer_now();
    while (!(mmio_r16(R5_SDHCI_CLKCTL) & R5_BIT(1))) {
        if ((uint32_t)(r5_timer_now() - t0) > TMO_CMD) {
            break;
        }
    }
    mmio_w16(R5_SDHCI_CLKCTL, (uint16_t)(clk | R5_BIT(2)));
    r5_udelay(100u);
}

static int mmc_ext_csd_write(uint8_t index, uint8_t value)
{
    uint32_t arg = (3u << 24) | ((uint32_t)index << 16) | ((uint32_t)value << 8);
    return mmc_cmd(6u, arg, CMD_RESP_R1B | CMD_CRC_CHK | CMD_IDX_CHK, NULL);
}

static uint32_t mmc_read_ext_csd_boot_sectors(void)
{
    uint32_t words[128];
    if (sdhci_wait_pstate(SDHCI_CMD_INHIBIT | SDHCI_DAT_INHIBIT) != 0) {
        return 0u;
    }
    mmio_w16(R5_SDHCI_BLKSIZE, 512u);
    mmio_w16(R5_SDHCI_BLKCNT, 1u);
    mmio_w16(R5_SDHCI_XFERMODE, SDHCI_TRNS_READ);
    r5_dsb();
    uint16_t cflags = CMD_RESP_R1 | CMD_CRC_CHK | CMD_IDX_CHK | CMD_HAS_DATA;
    if (sdhci_issue_cmd(8u, 0u, cflags, 1) != 0) {
        sdhci_sw_reset(R5_BIT(1) | R5_BIT(2));
        return 0u;
    }
    if (sdhci_wait_irq(SDHCI_INT_BUF_RD_RDY, TMO_CMD) != 0) {
        sdhci_sw_reset(R5_BIT(1) | R5_BIT(2));
        return 0u;
    }
    for (uint32_t w = 0; w < 128u; w++) {
        words[w] = mmio_r32(R5_SDHCI_DATA);
    }
    if (sdhci_wait_irq(SDHCI_INT_XFER_DONE, TMO_BUSY) != 0) {
        sdhci_sw_reset(R5_BIT(1) | R5_BIT(2));
        return 0u;
    }
    /* EXT_CSD[226] = BOOT_SIZE_MULT in 128 KiB (256-sector) units */
    uint32_t boot_mult = (words[226u / 4u] >> ((226u % 4u) * 8u)) & 0xFFu;
    return boot_mult * 256u;
}

int r5_mmc_init(void)
{
    uint16_t saved_clk = mmio_r16(R5_SDHCI_CLKCTL);
    uint8_t saved_host = mmio_r8(R5_SDHCI_HOSTCTL);
    uint16_t r1 = CMD_RESP_R1 | CMD_CRC_CHK | CMD_IDX_CHK;
    uint32_t resp = 0u;
    int rc;

    g_mmc_ready = 0;

    uint32_t base_khz = ((mmio_r32(R5_SDHCI_CAPS) >> 8) & 0xFFu) * 1000u;
    if (base_khz == 0u) {
        base_khz = 48000u;
    }
    uint32_t div = base_khz / 800u;
    if (div == 0u) {
        div = 1u;
    }

    sdhci_sw_reset(R5_BIT(1) | R5_BIT(2));
    mmio_w8(R5_SDHCI_HOSTCTL, (uint8_t)(saved_host & ~0x22u));
    sdhci_set_div(div);

    /* CMD0 GO_IDLE_STATE */
    rc = sdhci_issue_cmd(0u, 0u, CMD_RESP_NONE, 0);
    if (rc != 0) {
        goto restore_err;
    }
    r5_mdelay(2u);

    /* CMD1 SEND_OP_COND (sector addressing) */
    uint32_t t0 = r5_timer_now();
    for (;;) {
        rc = mmc_cmd(1u, 0x40FF8080u, CMD_RESP_R1, &resp);
        if (rc != 0) {
            goto restore_err;
        }
        if (resp & 0x80000000u) {
            break;
        }
        if ((uint32_t)(r5_timer_now() - t0) > TMO_BUSY) {
            rc = -4;
            goto restore_err;
        }
        r5_mdelay(5u);
    }

    /* CMD2 ALL_SEND_CID, CMD3 SET_RELATIVE_ADDR(1), CMD7 SELECT_CARD(1) */
    if ((rc = mmc_cmd(2u, 0u, CMD_RESP_R2 | CMD_CRC_CHK, NULL)) != 0 ||
        (rc = mmc_cmd(3u, 1u << 16, r1, NULL)) != 0 ||
        (rc = mmc_cmd(7u, 1u << 16, CMD_RESP_R1B | CMD_CRC_CHK | CMD_IDX_CHK, NULL)) != 0) {
        goto restore_err;
    }

    /* Switch eMMC card to 8-bit HS mode to match controller state */
    if ((rc = mmc_ext_csd_write(183u, 2u)) != 0 ||
        (rc = mmc_ext_csd_write(185u, 1u)) != 0) {
        goto restore_err;
    }

    mmio_w16(R5_SDHCI_INT_EN,
             (uint16_t)(mmio_r16(R5_SDHCI_INT_EN) | R5_BIT(4) | R5_BIT(5)));
    mmio_w16(R5_SDHCI_ERR_EN, 0x03FFu);

    mmio_w8(R5_SDHCI_HOSTCTL, saved_host);
    mmio_w16(R5_SDHCI_CLKCTL, saved_clk);
    r5_udelay(100u);
    g_mmc_ready = 1;
    return 0;

restore_err:
    mmio_w8(R5_SDHCI_HOSTCTL, saved_host);
    mmio_w16(R5_SDHCI_CLKCTL, saved_clk);
    r5_udelay(100u);
    return rc;
}

int r5_mmc_is_ready(void)
{
    return g_mmc_ready;
}

uint32_t r5_mmc_boot_sectors(void)
{
    if (!g_mmc_ready && r5_mmc_init() != 0) {
        return 0u;
    }
    if (g_boot_sectors == 0u) {
        g_boot_sectors = mmc_read_ext_csd_boot_sectors();
    }
    return g_boot_sectors;
}

int r5_mmc_select_part(uint32_t part_access)
{
    if (!g_mmc_ready && r5_mmc_init() != 0) {
        return -1;
    }
    uint16_t f = CMD_RESP_R1B | CMD_CRC_CHK | CMD_IDX_CHK;
    uint32_t clr_arg = (2u << 24) | (179u << 16) | (0x07u << 8);
    if (mmc_cmd(6u, clr_arg, f, NULL) != 0) {
        g_mmc_ready = 0;
        return -1;
    }
    part_access &= 0x07u;
    if (part_access == 0u) {
        return 0;
    }
    uint32_t set_arg = (1u << 24) | (179u << 16) | (part_access << 8);
    if (mmc_cmd(6u, set_arg, f, NULL) != 0) {
        g_mmc_ready = 0;
        return -1;
    }
    return 0;
}

static int mmc_read_sectors_chunk(uint32_t lba, uint32_t *words, uint32_t count)
{
    if (sdhci_wait_pstate(SDHCI_CMD_INHIBIT | SDHCI_DAT_INHIBIT) != 0) {
        g_mmc_ready = 0;
        return -1;
    }

    int multi = (count > 1u);
    mmio_w16(R5_SDHCI_BLKSIZE, 512u);
    mmio_w16(R5_SDHCI_BLKCNT, (uint16_t)count);
    uint16_t mode = SDHCI_TRNS_READ;
    if (multi) {
        mode |= SDHCI_TRNS_MULTI | SDHCI_TRNS_BLKCNT_EN | SDHCI_TRNS_AUTOCMD12;
    }
    mmio_w16(R5_SDHCI_XFERMODE, mode);
    r5_dsb();

    uint16_t cflags = CMD_RESP_R1 | CMD_CRC_CHK | CMD_IDX_CHK | CMD_HAS_DATA;
    int rc = sdhci_issue_cmd(multi ? 18u : 17u, lba, cflags, 1);
    if (rc != 0) {
        g_mmc_ready = 0;
        return rc;
    }

    for (uint32_t b = 0; b < count; b++) {
        rc = sdhci_wait_irq(SDHCI_INT_BUF_RD_RDY, TMO_CMD);
        if (rc != 0) {
            g_mmc_ready = 0;
            return rc;
        }
        for (uint32_t w = 0; w < 128u; w++) {
            words[b * 128u + w] = mmio_r32(R5_SDHCI_DATA);
        }
    }

    rc = sdhci_wait_irq(SDHCI_INT_XFER_DONE, TMO_BUSY);
    if (rc != 0) {
        g_mmc_ready = 0;
    }
    return rc;
}

int r5_mmc_read_sectors(uint32_t lba, void *dst, uint32_t count)
{
    uint32_t *words = (uint32_t *)dst;
    if (count == 0u) {
        return 0;
    }
    if (!g_mmc_ready && r5_mmc_init() != 0) {
        return -1;
    }
    uint32_t rem = count;
    while (rem > 0u) {
        uint32_t chunk = (rem > 65535u) ? 65535u : rem;
        int rc = mmc_read_sectors_chunk(lba, words, chunk);
        if (rc != 0) {
            return rc;
        }
        lba += chunk;
        words += chunk * 128u;
        rem -= chunk;
    }
    return 0;
}
