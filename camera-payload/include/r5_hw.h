/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * CXD90057 (Mira) bare-metal MMIO register definitions and memory barriers.
 * Addresses follow the public CXD900xx Linux kernel device tree and drivers
 * (cxd90057.dtsi, usb_ss.dtsi, dwc3-of-cxd, cxd-phy, elpspacc, arasan sdhci).
 */
#ifndef R5_CAMERA_HW_H
#define R5_CAMERA_HW_H

#include <stddef.h>
#include <stdint.h>

#define R5_BIT(n)               (1u << (n))
#define R5_DMA_BUF              __attribute__((section(".dma_arena"), aligned(64)))

static inline void r5_dsb(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline void r5_dmb_st(void)
{
    __asm__ volatile("dmb st" ::: "memory");
}

static inline void r5_memzero_explicit(void *p, uint32_t n)
{
    volatile uint8_t *vp = (volatile uint8_t *)p;
    for (uint32_t i = 0; i < n; i++) {
        vp[i] = 0u;
    }
    __asm__ volatile("" ::: "memory");
}

static inline uint8_t mmio_r8(uint64_t addr)
{
    return *(volatile uint8_t *)(uintptr_t)addr;
}

static inline void mmio_w8(uint64_t addr, uint8_t val)
{
    *(volatile uint8_t *)(uintptr_t)addr = val;
}

static inline uint16_t mmio_r16(uint64_t addr)
{
    return *(volatile uint16_t *)(uintptr_t)addr;
}

static inline void mmio_w16(uint64_t addr, uint16_t val)
{
    *(volatile uint16_t *)(uintptr_t)addr = val;
}

static inline uint32_t mmio_r32(uint64_t addr)
{
    return *(volatile uint32_t *)(uintptr_t)addr;
}

static inline void mmio_w32(uint64_t addr, uint32_t val)
{
    *(volatile uint32_t *)(uintptr_t)addr = val;
}

static inline void mmio_set32(uint64_t addr, uint32_t bits)
{
    mmio_w32(addr, mmio_r32(addr) | bits);
}

static inline void mmio_clr32(uint64_t addr, uint32_t bits)
{
    mmio_w32(addr, mmio_r32(addr) & ~bits);
}

static inline void mmio_rmw32(uint64_t addr, uint32_t clr, uint32_t set)
{
    mmio_w32(addr, (mmio_r32(addr) & ~clr) | set);
}

/* ---- SoC Timer0 (4 MHz free-running counter) ---------------------------- */
#define R5_TIMER0_BASE          0xF1042000ull
#define R5_TIMER0_CTRL          (R5_TIMER0_BASE + 0x00u)
#define R5_TIMER0_RELOAD        (R5_TIMER0_BASE + 0x04u)
#define R5_TIMER0_COUNT         (R5_TIMER0_BASE + 0x0Cu)
#define R5_TIMER0_HZ            4000000u
#define R5_TIMER0_TICKS_US      4u

/* ---- GPIO / LED / System Reset ------------------------------------------ */
#define R5_GPIO_BASE(port)      (0xF101D000ull + (uint64_t)(port) * 0x1000ull)
#define R5_GPIO_DIR_SET(p)      (R5_GPIO_BASE(p) + 0x04u)
#define R5_GPIO_INEN_SET(p)     (R5_GPIO_BASE(p) + 0x24u)
#define R5_GPIO_FUNC_SET(p)     (R5_GPIO_BASE(p) + 0x34u)
#define R5_GPIO_FUNC_CLR(p)     (R5_GPIO_BASE(p) + 0x38u)
#define R5_GPIO_WDATA_SET(p)    (R5_GPIO_BASE(p) + 0x44u)
#define R5_GPIO_WDATA_CLR(p)    (R5_GPIO_BASE(p) + 0x48u)

#define R5_LED_OFF_REG          0xF102F044ull
#define R5_LED_ON_REG           0xF102F048ull
#define R5_ROM_LED_INIT_ADDR    0xFFFF0784ull

/* ---- System Control Unit (clocks & resets) ------------------------------ */
#define R5_SCU_BASE             0xF1388000ull
#define R5_SCU_CLK0_SET         (R5_SCU_BASE + 0x004u)
#define R5_SCU_CLK_PERI_SET     (R5_SCU_BASE + 0x054u)
#define R5_SCU_CLKSEL_SPI_SET   (R5_SCU_BASE + 0x234u)
#define R5_SCU_CLKSEL_SPI_CLR   (R5_SCU_BASE + 0x238u)
#define R5_SCU_RST0_ASSERT      (R5_SCU_BASE + 0x304u)
#define R5_SCU_RST0_DEASSERT    (R5_SCU_BASE + 0x308u)
#define R5_SCU_RST5_DEASSERT    (R5_SCU_BASE + 0x358u)
#define R5_SCU_CP_RESET         (R5_SCU_BASE + 0xF1Cu)
#define R5_SCU_CP_BOOTMODE      (R5_SCU_BASE + 0xF20u)

#define R5_CLK_USB_ALL          (R5_BIT(12) | R5_BIT(13) | R5_BIT(14) | R5_BIT(15))
#define R5_RST_USB_AXI          R5_BIT(8)
#define R5_RST_USB_APB          R5_BIT(9)
#define R5_RST_USB_U2PHY        R5_BIT(10)
#define R5_RST_USB_U31PHY       R5_BIT(11)
#define R5_RST_USB_ALL          (R5_RST_USB_AXI | R5_RST_USB_APB | R5_RST_USB_U2PHY | R5_RST_USB_U31PHY)

/* ---- USB SS Glue + TCA + Synopsys DWC3 ---------------------------------- */
#define R5_USB_GLUE_BASE        0xF1080000ull
#define R5_U31CTRL_CFGR0        (R5_USB_GLUE_BASE + 0x0010u)
#define R5_U31PHY_CFGR0         (R5_USB_GLUE_BASE + 0x0020u)

#define R5_TCA_BASE             0xF10D0000ull
#define R5_TCA_INTR_EN          (R5_TCA_BASE + 0x04u)
#define R5_TCA_INTR_STS         (R5_TCA_BASE + 0x08u)
#define R5_TCA_TCPC             (R5_TCA_BASE + 0x14u)
#define R5_TCA_SYNC_CFG0        (R5_TCA_BASE + 0x20u)

#define R5_DWC3_BASE            0xF10C0000ull
#define R5_DWC3_GCTL            (R5_DWC3_BASE + 0xC110u)
#define R5_DWC3_GSNPSID         (R5_DWC3_BASE + 0xC120u)
#define R5_DWC3_VER_NUMBER      (R5_DWC3_BASE + 0xC1A0u)
#define R5_DWC3_GUSB2PHYCFG0    (R5_DWC3_BASE + 0xC200u)
#define R5_DWC3_GUSB3PIPECTL0   (R5_DWC3_BASE + 0xC2C0u)
#define R5_DWC3_GEVNTADRLO0     (R5_DWC3_BASE + 0xC400u)
#define R5_DWC3_GEVNTADRHI0     (R5_DWC3_BASE + 0xC404u)
#define R5_DWC3_GEVNTSIZ0       (R5_DWC3_BASE + 0xC408u)
#define R5_DWC3_GEVNTCOUNT0     (R5_DWC3_BASE + 0xC40Cu)
#define R5_DWC3_DCFG            (R5_DWC3_BASE + 0xC700u)
#define R5_DWC3_DCTL            (R5_DWC3_BASE + 0xC704u)
#define R5_DWC3_DEVTEN          (R5_DWC3_BASE + 0xC708u)
#define R5_DWC3_DSTS            (R5_DWC3_BASE + 0xC70Cu)
#define R5_DWC3_DALEPENA        (R5_DWC3_BASE + 0xC720u)
#define R5_DWC3_DEP_BASE(ep)    (R5_DWC3_BASE + 0xC800u + (uint64_t)(ep) * 0x10u)

/* ---- Arasan SDHCI eMMC0 ------------------------------------------------- */
#define R5_SDHCI_BASE           0xF10D6000ull
#define R5_SDHCI_BLKSIZE        (R5_SDHCI_BASE + 0x04u)
#define R5_SDHCI_BLKCNT         (R5_SDHCI_BASE + 0x06u)
#define R5_SDHCI_ARG            (R5_SDHCI_BASE + 0x08u)
#define R5_SDHCI_XFERMODE       (R5_SDHCI_BASE + 0x0Cu)
#define R5_SDHCI_CMD            (R5_SDHCI_BASE + 0x0Eu)
#define R5_SDHCI_RESP0          (R5_SDHCI_BASE + 0x10u)
#define R5_SDHCI_DATA           (R5_SDHCI_BASE + 0x20u)
#define R5_SDHCI_PSTATE         (R5_SDHCI_BASE + 0x24u)
#define R5_SDHCI_HOSTCTL        (R5_SDHCI_BASE + 0x28u)
#define R5_SDHCI_CLKCTL         (R5_SDHCI_BASE + 0x2Cu)
#define R5_SDHCI_SWRESET        (R5_SDHCI_BASE + 0x2Fu)
#define R5_SDHCI_INT_STS        (R5_SDHCI_BASE + 0x30u)
#define R5_SDHCI_ERR_STS        (R5_SDHCI_BASE + 0x32u)
#define R5_SDHCI_INT_EN         (R5_SDHCI_BASE + 0x34u)
#define R5_SDHCI_ERR_EN         (R5_SDHCI_BASE + 0x36u)
#define R5_SDHCI_CAPS           (R5_SDHCI_BASE + 0x40u)

/* ---- Synopsys / Elliptic SPACC Crypto Engine ---------------------------- */
#define R5_SPACC_BASE           0xF7FC0000ull
#define R5_SPACC_IRQ_EN         (R5_SPACC_BASE + 0x000u)
#define R5_SPACC_FIFO_STAT      (R5_SPACC_BASE + 0x00Cu)
#define R5_SPACC_SRC_PTR        (R5_SPACC_BASE + 0x020u)
#define R5_SPACC_DST_PTR        (R5_SPACC_BASE + 0x024u)
#define R5_SPACC_OFFSET         (R5_SPACC_BASE + 0x028u)
#define R5_SPACC_PRE_AAD        (R5_SPACC_BASE + 0x02Cu)
#define R5_SPACC_POST_AAD       (R5_SPACC_BASE + 0x030u)
#define R5_SPACC_PROC_LEN       (R5_SPACC_BASE + 0x034u)
#define R5_SPACC_ICV_LEN        (R5_SPACC_BASE + 0x038u)
#define R5_SPACC_ICV_OFF        (R5_SPACC_BASE + 0x03Cu)
#define R5_SPACC_IV_OFF         (R5_SPACC_BASE + 0x040u)
#define R5_SPACC_SW_CTRL        (R5_SPACC_BASE + 0x044u)
#define R5_SPACC_AUX_INFO       (R5_SPACC_BASE + 0x048u)
#define R5_SPACC_CTRL           (R5_SPACC_BASE + 0x04Cu)
#define R5_SPACC_STAT_POP       (R5_SPACC_BASE + 0x050u)
#define R5_SPACC_STATUS         (R5_SPACC_BASE + 0x054u)
#define R5_SPACC_KEY_SZ         (R5_SPACC_BASE + 0x100u)
#define R5_SPACC_KEY_SZ_CIPHER  R5_BIT(31)
#define R5_SPACC_CTX_KEY_BASE   (R5_SPACC_BASE + 0x4000u)

/* ---- Darwin Power MCU SIO0 & Cetus Inter-Chip PL022 SPI0 ---------------- */
#define R5_SIO0_BASE            0xF1005000ull
#define R5_SPI0_BASE            0xF1017000ull

/* ---- Mira Mask BootROM Mapping (read-only silicon ROM) ------------------ */
#define R5_BOOTROM_BASE         0xFFFF0000ull
#define R5_BOOTROM_SIZE         0xC000u
#define R5_BOOTROM_BOOT0_IDX    0xFFFF6984ull
#define R5_BOOTROM_SCRAMBLE     0xFFFFB800ull

#endif /* R5_CAMERA_HW_H */
