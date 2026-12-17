/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * CXD90057 USB 2.0 High-Speed PHY + TCA + Synopsys DWC3 device gadget.
 * Exposes standard Fastboot USB identity (18d1:4ee0, class 0xFF/0x42/0x03)
 * with Bulk OUT (0x01) and Bulk IN (0x81) endpoints in polling mode.
 */
#include "r5_payload.h"

#define EP0_OUT_PHYS        0u
#define EP0_IN_PHYS         1u
#define EP_BULK_OUT_PHYS    2u
#define EP_BULK_IN_PHYS     3u

#define EP0_MPS             64u
#define BULK_MPS            512u
#define EVT_RING_BYTES      4096u

/* DWC3 command codes & flags */
#define DEPCMD_SETEPCONFIG      0x01u
#define DEPCMD_SETXFERRSC       0x02u
#define DEPCMD_SETSTALL         0x04u
#define DEPCMD_CLEARSTALL       0x05u
#define DEPCMD_STARTXFER        0x06u
#define DEPCMD_ENDXFER          0x08u
#define DEPCMD_STARTCFG         0x09u

#define TRB_HWO                 R5_BIT(0)
#define TRB_LST                 R5_BIT(1)
#define TRB_ISP_IMI             R5_BIT(10)
#define TRB_IOC                 R5_BIT(11)
#define TRB_CTL(v)              (((v) & 0x3Fu) << 4)
#define TRB_NORMAL              TRB_CTL(1u)
#define TRB_CTRL_SETUP          TRB_CTL(2u)
#define TRB_CTRL_STATUS2        TRB_CTL(3u)
#define TRB_CTRL_STATUS3        TRB_CTL(4u)
#define TRB_CTRL_DATA           TRB_CTL(5u)

struct r5_trb {
    uint32_t bpl;
    uint32_t bph;
    uint32_t size;
    uint32_t ctrl;
};

struct r5_setup_pkt {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} __attribute__((packed));

/* DMA-accessible buffers placed in .dma_arena (0xFE100000+) */
static uint8_t g_evt_ring[EVT_RING_BYTES] R5_DMA_BUF;
static volatile struct r5_trb g_ep0_trb   R5_DMA_BUF;
static volatile struct r5_trb g_bulk_trb[2] R5_DMA_BUF;
static uint8_t g_setup_buf[64]            R5_DMA_BUF;
static uint8_t g_ep0_buf[512]             R5_DMA_BUF;
static uint8_t g_cmd_rx_buf[BULK_MPS]     R5_DMA_BUF;

/* USB 2.0 Fastboot descriptors (18d1:4ee0, 0xFF / 0x42 / 0x03) */
static const uint8_t g_dev_desc[18] = {
    18, 0x01,
    0x00, 0x02,         /* USB 2.00 */
    0xFF, 0xFF, 0xFF,
    EP0_MPS,
    0xD1, 0x18,         /* VID 0x18D1 */
    0xE0, 0x4E,         /* PID 0x4EE0 */
    0x00, 0x01,         /* bcdDevice 1.00 */
    1, 2, 3,            /* strings */
    1                   /* 1 configuration */
};

static uint8_t g_cfg_desc[32] = {
    9, 0x02, 32, 0, 1, 1, 0, 0x80, 0xFA,
    9, 0x04, 0, 0, 2, 0xFF, 0x42, 0x03, 0,
    7, 0x05, 0x01, 0x02, (BULK_MPS & 0xFF), (BULK_MPS >> 8), 0,
    7, 0x05, 0x81, 0x02, (BULK_MPS & 0xFF), (BULK_MPS >> 8), 0
};

static const uint8_t g_qual_desc[10] = {
    10, 0x06, 0x00, 0x02, 0xFF, 0xFF, 0xFF, EP0_MPS, 1, 0
};

static const uint8_t g_str0[] = { 4, 0x03, 0x09, 0x04 };
static const uint8_t g_str1[] = {
    18, 0x03, 'A',0,'7',0,'R',0,'5',0,'-',0,'D',0,'u',0,'o',0
};
static const uint8_t g_str2[] = {
    26, 0x03, 'C',0,'X',0,'D',0,'9',0,'0',0,'0',0,'5',0,'7',0,'-',0,'F',0,'B',0
};
static const uint8_t g_str3[] = {
    18, 0x03, 'R',0,'5',0,'R',0,'A',0,'M',0,'0',0,'0',0,'1',0
};

/* Controller & EP0 state */
static uint32_t g_evt_pos;
static int g_is_usb31;
#if R5_USB_PORT_TYPEC && R5_USB_DPDM_FLIP_EN
static uint32_t g_typec_cc = (R5_USB_TYPEC_CC_INIT != 0u) ? 1u : 0u;
#if R5_USB_TYPEC_AUTO_FLIP
static int g_usb_host_seen;
static uint32_t g_typec_wait_t0;
#endif
#endif
static int g_configured;
static int g_enable_bulk_pending;
static int g_bulk_ready;
static uint32_t g_bulk_mps = BULK_MPS;
static int g_bulk_out_armed;
static int g_bulk_out_done;
static uint32_t g_bulk_out_req;
static uint32_t g_bulk_out_got;
static uint32_t g_bulk_out_rsc;
static int g_bulk_in_busy;
static int g_bulk_in_done;
static uint32_t g_bulk_in_rsc;
static int g_ep0_out_active;
static uint32_t g_ep0_out_rsc;
static int g_ep0_in_active;
static uint32_t g_ep0_in_rsc;

enum ep0_state {
    EP0_ST_SETUP = 0,
    EP0_ST_DATA_IN,
    EP0_ST_DATA_OUT,
    EP0_ST_STATUS
};

static enum ep0_state g_ep0_state;
static struct r5_setup_pkt g_ctrl;
static const uint8_t *g_ep0_tx_ptr;
static uint32_t g_ep0_tx_len;
static int g_ep0_three_stage;

static int depcmd(uint32_t ep, uint32_t cmd, uint32_t p0, uint32_t p1, uint32_t p2)
{
    uint64_t b = R5_DWC3_DEP_BASE(ep);
    mmio_w32(b + 0x08u, p0);
    mmio_w32(b + 0x04u, p1);
    mmio_w32(b + 0x00u, p2);
    r5_dmb_st();
    mmio_w32(b + 0x0Cu, cmd | R5_BIT(10));

    uint32_t t0 = r5_timer_now();
    for (uint32_t i = 0; i < 4000000u; i++) {
        uint32_t v = mmio_r32(b + 0x0Cu);
        if (!(v & R5_BIT(10))) {
            return (int)((v >> 12) & 0xFu);
        }
        r5_led_tick_activity();
        if ((uint32_t)(r5_timer_now() - t0) > (R5_TIMER0_HZ / 5u)) {
            return -1;
        }
    }
    return -1;
}

static int ep_configure(uint32_t ep, uint32_t type, uint32_t mps, int modify)
{
    uint32_t p0 = ((type & 3u) << 1) | ((mps & 0x7FFu) << 3) |
                  (modify ? (2u << 30) : (0u << 30));
    if (ep & 1u) {
        p0 |= ((ep >> 1) & 0x1Fu) << 17;
    }
    uint32_t p1 = ((ep & 0x1Fu) << 25) | R5_BIT(8);
    if (type == 0u) {
        p1 |= R5_BIT(10); /* XferNotReady for EP0 */
    } else {
        p1 |= R5_BIT(9);  /* XferInProgress for Bulk */
    }
    int rc = depcmd(ep, DEPCMD_SETEPCONFIG, p0, p1, 0u);
    if (rc != 0 || modify) {
        return rc;
    }
    return depcmd(ep, DEPCMD_SETXFERRSC, 1u, 0u, 0u);
}

static int ep_start_trb(uint32_t ep, const volatile struct r5_trb *trb, uint32_t *rsc_out)
{
    uint64_t pa = (uint64_t)(uintptr_t)trb;
    r5_dmb_st();
    int rc = depcmd(ep, DEPCMD_STARTXFER, (uint32_t)(pa >> 32), (uint32_t)pa, 0u);
    if (rc != 0) {
        return rc;
    }
    if (rsc_out != NULL) {
        *rsc_out = (mmio_r32(R5_DWC3_DEP_BASE(ep) + 0x0Cu) >> 16) & 0x7Fu;
    }
    return 0;
}

static void ep_end_xfer(uint32_t ep, uint32_t rsc)
{
    uint32_t cmd = DEPCMD_ENDXFER | R5_BIT(11) | R5_BIT(8) | ((rsc & 0x7Fu) << 16);
    (void)depcmd(ep, cmd, 0u, 0u, 0u);
    r5_dsb();
    r5_udelay(100u);
}

static void bulk_abort_transfers(void)
{
    if (g_bulk_out_armed) {
        ep_end_xfer(EP_BULK_OUT_PHYS, g_bulk_out_rsc);
        g_bulk_out_armed = 0;
        g_bulk_out_done = 0;
    }
    if (g_bulk_in_busy) {
        ep_end_xfer(EP_BULK_IN_PHYS, g_bulk_in_rsc);
        g_bulk_in_busy = 0;
        g_bulk_in_done = 0;
    }
}

static void ep0_abort_transfers(void)
{
    /* Avoid ENDXFER on an idle EP0 SETUP TRB during USBRst (can stall DEPCMD) */
    if (g_ep0_out_active && g_ep0_state != EP0_ST_SETUP) {
        ep_end_xfer(EP0_OUT_PHYS, g_ep0_out_rsc);
    }
    g_ep0_out_active = 0;
    if (g_ep0_in_active) {
        ep_end_xfer(EP0_IN_PHYS, g_ep0_in_rsc);
        g_ep0_in_active = 0;
    }
}

static void ep0_arm_setup(void)
{
    uint64_t pa = (uint64_t)(uintptr_t)g_setup_buf;
    g_ep0_trb.bpl = (uint32_t)pa;
    g_ep0_trb.bph = (uint32_t)(pa >> 32);
    g_ep0_trb.size = 8u;
    g_ep0_trb.ctrl = TRB_CTRL_SETUP | TRB_HWO | TRB_LST | TRB_IOC | TRB_ISP_IMI;
    g_ep0_state = EP0_ST_SETUP;
    g_ep0_out_active = (ep_start_trb(EP0_OUT_PHYS, &g_ep0_trb, &g_ep0_out_rsc) == 0);
}

static int ep0_init(void)
{
    ep0_abort_transfers();
    if (depcmd(EP0_OUT_PHYS, DEPCMD_STARTCFG, 0u, 0u, 0u) != 0 ||
        ep_configure(EP0_OUT_PHYS, 0u, EP0_MPS, 0) != 0 ||
        ep_configure(EP0_IN_PHYS, 0u, EP0_MPS, 0) != 0) {
        return -1;
    }
    mmio_w32(R5_DWC3_DALEPENA, R5_BIT(EP0_OUT_PHYS) | R5_BIT(EP0_IN_PHYS));
    ep0_arm_setup();
    return 0;
}

static void ep0_arm_data(uint32_t ep, const void *src, uint32_t len)
{
    if (len > sizeof(g_ep0_buf)) {
        len = sizeof(g_ep0_buf);
    }
    if (ep == EP0_IN_PHYS && src != NULL && src != g_ep0_buf) {
        const uint8_t *s = (const uint8_t *)src;
        for (uint32_t i = 0; i < len; i++) {
            g_ep0_buf[i] = s[i];
        }
    }
    uint64_t pa = (uint64_t)(uintptr_t)g_ep0_buf;
    g_ep0_trb.bpl = (uint32_t)pa;
    g_ep0_trb.bph = (uint32_t)(pa >> 32);
    g_ep0_trb.size = len & 0x00FFFFFFu;
    g_ep0_trb.ctrl = TRB_CTRL_DATA | TRB_HWO | TRB_LST | TRB_IOC | TRB_ISP_IMI;
    g_ep0_state = (ep == EP0_IN_PHYS) ? EP0_ST_DATA_IN : EP0_ST_DATA_OUT;
    if (ep == EP0_IN_PHYS) {
        g_ep0_in_active = (ep_start_trb(ep, &g_ep0_trb, &g_ep0_in_rsc) == 0);
    } else {
        g_ep0_out_active = (ep_start_trb(ep, &g_ep0_trb, &g_ep0_out_rsc) == 0);
    }
}

static void ep0_arm_status(uint32_t ep, int three_stage)
{
    uint64_t pa = (uint64_t)(uintptr_t)g_ep0_buf;
    g_ep0_trb.bpl = (uint32_t)pa;
    g_ep0_trb.bph = (uint32_t)(pa >> 32);
    g_ep0_trb.size = 0u;
    g_ep0_trb.ctrl = (three_stage ? TRB_CTRL_STATUS3 : TRB_CTRL_STATUS2) |
                     TRB_HWO | TRB_LST | TRB_IOC | TRB_ISP_IMI;
    g_ep0_state = EP0_ST_STATUS;
    if (ep == EP0_IN_PHYS) {
        g_ep0_in_active = (ep_start_trb(ep, &g_ep0_trb, &g_ep0_in_rsc) == 0);
    } else {
        g_ep0_out_active = (ep_start_trb(ep, &g_ep0_trb, &g_ep0_out_rsc) == 0);
    }
}

static void ep0_stall_and_rearm(void)
{
    (void)depcmd(EP0_OUT_PHYS, DEPCMD_SETSTALL, 0u, 0u, 0u);
    ep0_arm_setup();
}

static void bulk_arm_rx(void *buf, uint32_t len)
{
    uint64_t pa = (uint64_t)(uintptr_t)buf;
    g_bulk_trb[0].bpl = (uint32_t)pa;
    g_bulk_trb[0].bph = (uint32_t)(pa >> 32);
    g_bulk_trb[0].size = len & 0x00FFFFFFu;
    g_bulk_trb[0].ctrl = TRB_NORMAL | TRB_HWO | TRB_LST | TRB_IOC | TRB_ISP_IMI;
    g_bulk_out_done = 0;
    g_bulk_out_req = len;
    g_bulk_out_got = 0u;
    g_bulk_out_armed = (ep_start_trb(EP_BULK_OUT_PHYS, &g_bulk_trb[0], &g_bulk_out_rsc) == 0);
}

static void bulk_enable_now(void)
{
    bulk_abort_transfers();
    /* Reset non-EP0 transfer resource allocator to index 2 and reset DATA0 toggles */
    if (depcmd(EP0_OUT_PHYS, DEPCMD_STARTCFG | (2u << 16), 0u, 0u, 0u) != 0) {
        return;
    }
    if (ep_configure(EP_BULK_OUT_PHYS, 2u, g_bulk_mps, 0) != 0) {
        return;
    }
    if (ep_configure(EP_BULK_IN_PHYS, 2u, g_bulk_mps, 0) != 0) {
        return;
    }
    (void)depcmd(EP_BULK_OUT_PHYS, DEPCMD_CLEARSTALL, 0u, 0u, 0u);
    (void)depcmd(EP_BULK_IN_PHYS, DEPCMD_CLEARSTALL, 0u, 0u, 0u);
    mmio_set32(R5_DWC3_DALEPENA, R5_BIT(EP_BULK_OUT_PHYS) | R5_BIT(EP_BULK_IN_PHYS));
    g_bulk_ready = 1;
    bulk_arm_rx(g_cmd_rx_buf, g_bulk_mps);
}

static int parse_std_setup(void)
{
    g_ep0_tx_ptr = NULL;
    g_ep0_tx_len = 0u;
    if ((g_ctrl.bmRequestType & 0x60u) != 0u) {
        return -1;
    }
    switch (g_ctrl.bRequest) {
    case 0x06u: { /* GET_DESCRIPTOR */
        uint8_t dt = (uint8_t)(g_ctrl.wValue >> 8);
        uint8_t idx = (uint8_t)(g_ctrl.wValue & 0xFFu);
        if (dt == 1u) {
            g_ep0_tx_ptr = g_dev_desc; g_ep0_tx_len = sizeof(g_dev_desc);
        } else if (dt == 2u) {
            g_ep0_tx_ptr = g_cfg_desc; g_ep0_tx_len = sizeof(g_cfg_desc);
        } else if (dt == 6u) {
            g_ep0_tx_ptr = g_qual_desc; g_ep0_tx_len = sizeof(g_qual_desc);
        } else if (dt == 3u) {
            if (idx == 0u)      { g_ep0_tx_ptr = g_str0; g_ep0_tx_len = sizeof(g_str0); }
            else if (idx == 1u) { g_ep0_tx_ptr = g_str1; g_ep0_tx_len = sizeof(g_str1); }
            else if (idx == 2u) { g_ep0_tx_ptr = g_str2; g_ep0_tx_len = sizeof(g_str2); }
            else if (idx == 3u) { g_ep0_tx_ptr = g_str3; g_ep0_tx_len = sizeof(g_str3); }
            else return -1;
        } else {
            return -1;
        }
        if (g_ep0_tx_len > g_ctrl.wLength) {
            g_ep0_tx_len = g_ctrl.wLength;
        }
        return 0;
    }
    case 0x05u: /* SET_ADDRESS */
        mmio_rmw32(R5_DWC3_DCFG, 0x7Fu << 3, ((uint32_t)(g_ctrl.wValue & 0x7Fu)) << 3);
        return 0;
    case 0x09u: /* SET_CONFIGURATION */
        if ((g_ctrl.wValue & 0xFFu) == 1u) {
            g_configured = 1;
            /* Always re-init bulk EPs so DATA0 toggles reset per USB 2.0 §9.1.1.5 */
            g_enable_bulk_pending = 1;
            return 0;
        }
        if ((g_ctrl.wValue & 0xFFu) == 0u) {
            bulk_abort_transfers();
            mmio_w32(R5_DWC3_DALEPENA, R5_BIT(EP0_OUT_PHYS) | R5_BIT(EP0_IN_PHYS));
            g_configured = 0;
            g_enable_bulk_pending = 0;
            g_bulk_ready = 0;
            r5_fastboot_on_reset();
            return 0;
        }
        return -1;
    case 0x08u: /* GET_CONFIGURATION */
        g_ep0_buf[0] = (uint8_t)(g_configured ? 1u : 0u);
        g_ep0_tx_ptr = g_ep0_buf;
        g_ep0_tx_len = (g_ctrl.wLength < 1u) ? 0u : 1u;
        return 0;
    case 0x00u: /* GET_STATUS */
        g_ep0_buf[0] = 0x01u;
        g_ep0_buf[1] = 0x00u;
        g_ep0_tx_ptr = g_ep0_buf;
        g_ep0_tx_len = (g_ctrl.wLength < 2u) ? g_ctrl.wLength : 2u;
        return 0;
    case 0x01u: /* CLEAR_FEATURE */
        if (g_ctrl.wValue == 0u && (g_ctrl.bmRequestType & 0x1Fu) == 2u) {
            uint8_t ep_addr = (uint8_t)(g_ctrl.wIndex & 0xFFu);
            if (ep_addr == 0x01u) (void)depcmd(EP_BULK_OUT_PHYS, DEPCMD_CLEARSTALL, 0u, 0u, 0u);
            if (ep_addr == 0x81u) (void)depcmd(EP_BULK_IN_PHYS, DEPCMD_CLEARSTALL, 0u, 0u, 0u);
        }
        return 0;
    case 0x0Au: /* GET_INTERFACE */
        g_ep0_buf[0] = 0u;
        g_ep0_tx_ptr = g_ep0_buf;
        g_ep0_tx_len = (g_ctrl.wLength < 1u) ? 0u : 1u;
        return 0;
    case 0x0Bu: /* SET_INTERFACE */
        if (!g_configured || g_ctrl.wIndex != 0u || g_ctrl.wValue != 0u) {
            return -1;
        }
        g_enable_bulk_pending = 1;
        return 0;
    default:
        return -1;
    }
}

static uint32_t poll_dwc3_event(void)
{
    uint32_t cnt = mmio_r32(R5_DWC3_GEVNTCOUNT0) & 0xFFFCu;
    if (cnt < 4u) {
        return 0u;
    }
    r5_dsb();
    uint32_t evt = *(volatile uint32_t *)(uintptr_t)&g_evt_ring[g_evt_pos];
    g_evt_pos = (g_evt_pos + 4u) % EVT_RING_BYTES;
    mmio_w32(R5_DWC3_GEVNTCOUNT0, 4u);
    return evt;
}

static void handle_disconnect(void)
{
    bulk_abort_transfers();
    mmio_w32(R5_DWC3_DALEPENA, R5_BIT(EP0_OUT_PHYS) | R5_BIT(EP0_IN_PHYS));
    g_configured = 0;
    g_enable_bulk_pending = 0;
    g_bulk_ready = 0;
    g_ep0_tx_ptr = NULL;
    g_ep0_tx_len = 0u;
#if R5_USB_PORT_TYPEC && R5_USB_DPDM_FLIP_EN && R5_USB_TYPEC_AUTO_FLIP
    g_usb_host_seen = 0;
    g_typec_wait_t0 = r5_timer_now();
#endif
    r5_fastboot_on_reset();
}

static void handle_bus_reset(void)
{
    bulk_abort_transfers();
    mmio_w32(R5_DWC3_DALEPENA, R5_BIT(EP0_OUT_PHYS) | R5_BIT(EP0_IN_PHYS));
    mmio_rmw32(R5_DWC3_DCFG, 0x7Fu << 3, 0u);
    g_configured = 0;
    g_enable_bulk_pending = 0;
    g_bulk_ready = 0;
    g_ep0_tx_ptr = NULL;
    g_ep0_tx_len = 0u;
    r5_fastboot_on_reset();
    /*
     * Per Synopsys DWC3 Databook §8.1.2, EP0 stays configured across USB bus
     * resets: never issue DEPSTARTCFG/DEPCFG(INIT) on top of an active EP0
     * SETUP transfer (which wedges EP0 on subsequent enumerations/replugs).
     * Abort only in-flight DATA/STATUS phases and re-arm SETUP if idle.
     */
    if (g_ep0_in_active) {
        ep_end_xfer(EP0_IN_PHYS, g_ep0_in_rsc);
        g_ep0_in_active = 0;
    }
    if (g_ep0_out_active && g_ep0_state != EP0_ST_SETUP) {
        ep_end_xfer(EP0_OUT_PHYS, g_ep0_out_rsc);
        g_ep0_out_active = 0;
    }
    if (!g_ep0_out_active) {
        ep0_arm_setup();
    }
}

static void dispatch_event(uint32_t evt)
{
    if (evt & 1u) {
        /* DWC3 Non-EP event: bits[7:1]=0 is DEVT; bits[11:8]=event type */
        if (((evt >> 1) & 0x7Fu) != 0u) {
            return;
        }
        uint32_t devt = (evt >> 8) & 0x0Fu;
        if (devt == 0u) {
            handle_disconnect();
        } else if (devt == 1u) {
#if R5_USB_PORT_TYPEC && R5_USB_DPDM_FLIP_EN && R5_USB_TYPEC_AUTO_FLIP
            g_usb_host_seen = 1;
#endif
            handle_bus_reset();
        } else if (devt == 2u) {
#if R5_USB_PORT_TYPEC && R5_USB_DPDM_FLIP_EN && R5_USB_TYPEC_AUTO_FLIP
            g_usb_host_seen = 1;
#endif
            /* CONNECT_DONE: adapt EP0 and Bulk MPS to actual negotiated speed */
            uint32_t spd = mmio_r32(R5_DWC3_DSTS) & 7u;
            uint32_t ep0_mps = (spd == 2u) ? 8u : EP0_MPS;
            g_bulk_mps = (spd == 0u) ? BULK_MPS : 64u;
            g_cfg_desc[22] = (uint8_t)(g_bulk_mps & 0xFFu);
            g_cfg_desc[23] = (uint8_t)(g_bulk_mps >> 8);
            g_cfg_desc[29] = (uint8_t)(g_bulk_mps & 0xFFu);
            g_cfg_desc[30] = (uint8_t)(g_bulk_mps >> 8);
            (void)ep_configure(EP0_OUT_PHYS, 0u, ep0_mps, 1);
            (void)ep_configure(EP0_IN_PHYS, 0u, ep0_mps, 1);
            if (!g_ep0_out_active) {
                ep0_arm_setup();
            }
        }
        return;
    }

    uint32_t ep = (evt >> 1) & 0x1Fu;
    uint32_t type = (evt >> 6) & 0x0Fu;
    uint32_t status = (evt >> 12) & 0x0Fu;

    if (ep == EP0_OUT_PHYS || ep == EP0_IN_PHYS) {
        if (type == 1u) { /* XferComplete */
            if (ep == EP0_OUT_PHYS) {
                g_ep0_out_active = 0;
            } else {
                g_ep0_in_active = 0;
            }
            if (g_ep0_state == EP0_ST_SETUP) {
                r5_dsb();
                const uint8_t *s = g_setup_buf;
                g_ctrl.bmRequestType = s[0];
                g_ctrl.bRequest = s[1];
                g_ctrl.wValue = (uint16_t)(s[2] | ((uint16_t)s[3] << 8));
                g_ctrl.wIndex = (uint16_t)(s[4] | ((uint16_t)s[5] << 8));
                g_ctrl.wLength = (uint16_t)(s[6] | ((uint16_t)s[7] << 8));
                g_ep0_three_stage = (g_ctrl.wLength > 0u);
                if (((g_ctrl.bmRequestType & 0x80u) == 0u && g_ctrl.wLength > 0u) ||
                    parse_std_setup() != 0) {
                    ep0_stall_and_rearm();
                }
            } else if (g_ep0_state == EP0_ST_STATUS) {
                ep0_arm_setup();
            }
        } else if (type == 3u) { /* XferNotReady */
            uint32_t phase = status & 3u;
            if (phase == 1u) { /* CONTROL_DATA */
                if ((g_ctrl.bmRequestType & 0x80u) && ep == EP0_IN_PHYS) {
                    ep0_arm_data(EP0_IN_PHYS, g_ep0_tx_ptr, g_ep0_tx_len);
                } else {
                    ep0_stall_and_rearm();
                }
            } else if (phase == 2u) { /* CONTROL_STATUS */
                ep0_arm_status(ep, g_ep0_three_stage);
            }
        }
        return;
    }

    if (ep == EP_BULK_OUT_PHYS && (type == 1u || type == 2u)) {
        r5_dsb();
        uint32_t rem = g_bulk_trb[0].size & 0x00FFFFFFu;
        uint32_t req = g_bulk_out_req;
        g_bulk_out_armed = 0;
        g_bulk_out_got = (req >= rem) ? (req - rem) : 0u;
        g_bulk_out_done = 1;
        r5_led_blink_activity();
    } else if (ep == EP_BULK_IN_PHYS && (type == 1u || type == 2u)) {
        g_bulk_in_busy = 0;
        g_bulk_in_done = 1;
        r5_led_blink_activity();
    }
}

static void usb_phy_powerup(void)
{
    mmio_w32(R5_SCU_CLK0_SET, R5_CLK_USB_ALL);
    r5_dsb();
    mmio_w32(R5_SCU_RST0_ASSERT, R5_RST_USB_ALL);
    r5_dsb();
    r5_udelay(15u);

    mmio_w32(R5_SCU_RST0_DEASSERT, R5_RST_USB_APB);
    r5_dsb();
    r5_udelay(15u);

    /* External pad ref clock; disable SuperSpeed PIPE (HS-only device) */
    mmio_clr32(R5_U31PHY_CFGR0, R5_BIT(0));
    mmio_set32(R5_U31CTRL_CFGR0, R5_BIT(2));
    r5_dsb();

    mmio_w32(R5_SCU_RST0_DEASSERT, R5_RST_USB_AXI | R5_RST_USB_U2PHY | R5_RST_USB_U31PHY);
    r5_dsb();
    r5_mdelay(100u);
}

static void usb_tca_setup(void)
{
    mmio_set32(R5_TCA_INTR_STS, 0xFFFFFFFFu);
    mmio_set32(R5_TCA_INTR_EN, R5_BIT(0) | R5_BIT(1));
    r5_mdelay(100u);

    uint32_t v = mmio_r32(R5_TCA_TCPC);
    v = (v & ~(0x3u | R5_BIT(2) | R5_BIT(3))) | R5_BIT(0) | R5_BIT(4);
    mmio_w32(R5_TCA_TCPC, v);

    for (uint32_t i = 0; i < 1000u; i++) {
        if (mmio_r32(R5_TCA_INTR_STS) & R5_BIT(0)) {
            mmio_set32(R5_TCA_SYNC_CFG0, R5_BIT(0));
            return;
        }
        r5_udelay(100u);
    }
}

#if R5_USB_PORT_TYPEC
_Static_assert(R5_USB_MUX_GPIO_PORT <= 22u,
               "R5_USB_MUX_GPIO_PORT out of CXD90057 GPIO port range (0..22)");
_Static_assert(R5_USB_MUX_GPIO_BIT < 32u,
               "R5_USB_MUX_GPIO_BIT must be < 32");
#if R5_USB_DPDM_FLIP_EN
_Static_assert(R5_USB_DPDM_FLIP_GPIO_PORT <= 22u,
               "R5_USB_DPDM_FLIP_GPIO_PORT out of CXD90057 GPIO port range (0..22)");
_Static_assert(R5_USB_DPDM_FLIP_GPIO_BIT < 32u,
               "R5_USB_DPDM_FLIP_GPIO_BIT must be < 32");
#if R5_USB_TYPEC_AUTO_FLIP
_Static_assert(R5_USB_TYPEC_FLIP_MS >= 100u && R5_USB_TYPEC_FLIP_MS <= 60000u,
               "R5_USB_TYPEC_FLIP_MS must be in [100, 60000] ms");
#endif
#endif

static void usb_gpio_out_set(uint32_t port, uint32_t bit, uint32_t level)
{
    uint32_t mask = R5_BIT(bit);
    /* Pre-load latch before enabling GPIO output (zero glitch, atomic SET/CLR) */
    mmio_w32(level ? R5_GPIO_WDATA_SET(port) : R5_GPIO_WDATA_CLR(port), mask);
    mmio_w32(R5_GPIO_FUNC_SET(port), mask);
    mmio_w32(R5_GPIO_DIR_SET(port), mask);
    r5_dsb();
}

static void usb_route_typec_init(void)
{
    /* Switch Mira USB 2.0 D+/D- mux from Multi (0) to Side Type-C (1) */
    usb_gpio_out_set(R5_USB_MUX_GPIO_PORT, R5_USB_MUX_GPIO_BIT, 1u);
#if R5_USB_DPDM_FLIP_EN
    usb_gpio_out_set(R5_USB_DPDM_FLIP_GPIO_PORT, R5_USB_DPDM_FLIP_GPIO_BIT, g_typec_cc);
#endif
    r5_mdelay(10u);
}

#if R5_USB_DPDM_FLIP_EN && R5_USB_TYPEC_AUTO_FLIP
static void usb_typec_try_auto_flip(void)
{
    if (g_usb_host_seen || g_configured) {
        return;
    }
    uint32_t wait_ticks = (R5_TIMER0_HZ / 1000u) * (uint32_t)R5_USB_TYPEC_FLIP_MS;
    if ((uint32_t)(r5_timer_now() - g_typec_wait_t0) < wait_ticks) {
        return;
    }

    /* Drain any just-arrived events before tearing down pull-up */
    uint32_t evt;
    while ((evt = poll_dwc3_event()) != 0u) {
        dispatch_event(evt);
    }
    if (g_usb_host_seen || g_configured) {
        return;
    }

    /* Cleanly disconnect pull-up, wait for DSTS.DEVCTRLHLT, flip CC1 <-> CC2 */
    mmio_clr32(R5_DWC3_DCTL, R5_BIT(31));
    r5_dsb();
    for (uint32_t i = 0; i < 250u; i++) {
        if (mmio_r32(R5_DWC3_DSTS) & R5_BIT(22)) {
            break;
        }
        r5_udelay(100u);
    }
    r5_mdelay(25u);

    /* Discard stale pre-flip events so the opposite CC lane starts clean */
    while (poll_dwc3_event() != 0u) {
    }
    g_usb_host_seen = 0;

    g_typec_cc ^= 1u;
    mmio_w32(g_typec_cc ? R5_GPIO_WDATA_SET(R5_USB_DPDM_FLIP_GPIO_PORT)
                        : R5_GPIO_WDATA_CLR(R5_USB_DPDM_FLIP_GPIO_PORT),
             R5_BIT(R5_USB_DPDM_FLIP_GPIO_BIT));
    r5_dsb();
    r5_mdelay(10u);

    /* Log before re-asserting pull-up so SPI/UART never stalls live enumeration */
    r5_cetus_log(g_typec_cc ? "usb typec cc2" : "usb typec cc1");

    uint32_t dctl = mmio_r32(R5_DWC3_DCTL);
    dctl = (dctl & ~R5_BIT(19)) | R5_BIT(31);
    mmio_w32(R5_DWC3_DCTL, dctl);
    r5_dsb();
    for (uint32_t i = 0; i < 250u; i++) {
        if (!(mmio_r32(R5_DWC3_DSTS) & R5_BIT(22))) {
            break;
        }
        r5_udelay(100u);
    }

    g_typec_wait_t0 = r5_timer_now();
}
#endif
#endif /* R5_USB_PORT_TYPEC */

int r5_usb_init_and_connect(void)
{
#if R5_USB_PORT_TYPEC
    usb_route_typec_init();
#endif
    usb_phy_powerup();

    uint32_t id = mmio_r32(R5_DWC3_GSNPSID) & 0xFFFF0000u;
    if (id == 0x55330000u) {
        g_is_usb31 = 0;
    } else if (id == 0x33310000u) {
        g_is_usb31 = 1;
    } else {
        return -1;
    }

    usb_tca_setup();

    /* Device soft reset */
    mmio_set32(R5_DWC3_DCTL, R5_BIT(30));
    uint32_t tries = 1000u;
    while (tries--) {
        if (!(mmio_r32(R5_DWC3_DCTL) & R5_BIT(30))) {
            break;
        }
        r5_udelay(1u);
    }
    if (mmio_r32(R5_DWC3_DCTL) & R5_BIT(30)) {
        return -2;
    }
    if (g_is_usb31) {
        r5_mdelay(50u);
    }

    /* Configure UTMI+ 8-bit HS PHY, disable SUSPHY during bring-up */
    mmio_clr32(R5_DWC3_GUSB3PIPECTL0, R5_BIT(17));
    uint32_t u2 = mmio_r32(R5_DWC3_GUSB2PHYCFG0);
    u2 &= ~(R5_BIT(4) | R5_BIT(3) | R5_BIT(6) | R5_BIT(8) | (0xFu << 10));
    u2 |= (9u << 10);
    mmio_w32(R5_DWC3_GUSB2PHYCFG0, u2);

    /* Global control: PWRDNSCALE=2, Device mode */
    uint32_t gctl = mmio_r32(R5_DWC3_GCTL);
    gctl &= ~((3u << 4) | R5_BIT(3) | R5_BIT(0) | (0x1FFFu << 19) | (3u << 12));
    gctl |= (2u << 19) | (2u << 12);
    mmio_w32(R5_DWC3_GCTL, gctl);

    /* High-speed device at address 0 */
    mmio_rmw32(R5_DWC3_DCFG, 7u | (0x7Fu << 3), 0u);

    /* Event buffer in eSRAM */
    for (uint32_t i = 0; i < EVT_RING_BYTES; i++) {
        g_evt_ring[i] = 0u;
    }
    g_evt_pos = 0u;
    uint64_t epa = (uint64_t)(uintptr_t)g_evt_ring;
    mmio_w32(R5_DWC3_GEVNTADRLO0, (uint32_t)epa);
    mmio_w32(R5_DWC3_GEVNTADRHI0, (uint32_t)(epa >> 32));
    mmio_w32(R5_DWC3_GEVNTSIZ0, EVT_RING_BYTES | R5_BIT(31));
    mmio_w32(R5_DWC3_GEVNTCOUNT0, 0u);
    r5_dmb_st();

    mmio_w32(R5_DWC3_DEVTEN, R5_BIT(0) | R5_BIT(1) | R5_BIT(2));

    /* Configure EP0 OUT & EP0 IN and arm initial SETUP BEFORE pull-up */
    if (ep0_init() != 0) {
        return -3;
    }

    /* Connect pull-up (DCTL.RUN_STOP) */
    r5_dmb_st();
    uint32_t dctl = mmio_r32(R5_DWC3_DCTL);
    dctl = (dctl & ~R5_BIT(19)) | R5_BIT(31);
    mmio_w32(R5_DWC3_DCTL, dctl);

    for (uint32_t i = 0; i < 500u; i++) {
        if (!(mmio_r32(R5_DWC3_DSTS) & R5_BIT(22))) {
#if R5_USB_PORT_TYPEC && R5_USB_DPDM_FLIP_EN && R5_USB_TYPEC_AUTO_FLIP
            g_usb_host_seen = 0;
            g_typec_wait_t0 = r5_timer_now();
#endif
            return 0;
        }
        r5_udelay(100u);
    }
    return -4;
}

void r5_usb_disconnect(void)
{
    mmio_clr32(R5_DWC3_DCTL, R5_BIT(31));
}

void r5_usb_bulk_stall_in(void)
{
    if (g_bulk_in_busy) {
        ep_end_xfer(EP_BULK_IN_PHYS, g_bulk_in_rsc);
        g_bulk_in_busy = 0;
        g_bulk_in_done = 0;
    }
    (void)depcmd(EP_BULK_IN_PHYS, DEPCMD_SETSTALL, 0u, 0u, 0u);
}

int r5_usb_bulk_send(const void *buf, uint32_t len)
{
    uint64_t pa = (uint64_t)(uintptr_t)buf;
    if (!g_bulk_ready) {
        return -1;
    }
    g_bulk_trb[1].bpl = (uint32_t)pa;
    g_bulk_trb[1].bph = (uint32_t)(pa >> 32);
    g_bulk_trb[1].size = len & 0x00FFFFFFu;
    g_bulk_trb[1].ctrl = TRB_NORMAL | TRB_HWO | TRB_LST | TRB_IOC | TRB_ISP_IMI;
    g_bulk_in_done = 0;
    g_bulk_in_busy = 1;
    if (ep_start_trb(EP_BULK_IN_PHYS, &g_bulk_trb[1], &g_bulk_in_rsc) != 0) {
        g_bulk_in_busy = 0;
        return -1;
    }

    uint32_t t0 = r5_timer_now();
    while (!g_bulk_in_done) {
        uint32_t evt = poll_dwc3_event();
        if (evt != 0u) {
            dispatch_event(evt);
        }
        r5_led_tick_activity();
        if (!g_bulk_ready) {
            return -2;
        }
        if ((uint32_t)(r5_timer_now() - t0) > (R5_TIMER0_HZ * 120u)) {
            ep_end_xfer(EP_BULK_IN_PHYS, g_bulk_in_rsc);
            uint32_t de;
            while ((de = poll_dwc3_event()) != 0u) {
                dispatch_event(de);
            }
            g_bulk_in_busy = 0;
            g_bulk_in_done = 0;
            return -3;
        }
    }
    return 0;
}

int r5_usb_bulk_recv(void *buf, uint32_t max_len, uint32_t *out_len)
{
    uint32_t mps = (g_bulk_mps > 0u) ? g_bulk_mps : BULK_MPS;
    uint32_t aligned = (max_len + mps - 1u) & ~(mps - 1u);
    if (!g_bulk_ready) {
        return -1;
    }
    uint64_t pa = (uint64_t)(uintptr_t)buf;
    g_bulk_trb[0].bpl = (uint32_t)pa;
    g_bulk_trb[0].bph = (uint32_t)(pa >> 32);
    g_bulk_trb[0].size = aligned & 0x00FFFFFFu;
    g_bulk_trb[0].ctrl = TRB_NORMAL | TRB_HWO | TRB_LST | TRB_IOC | TRB_ISP_IMI;
    g_bulk_out_done = 0;
    g_bulk_out_req = aligned;
    g_bulk_out_armed = 1;
    if (ep_start_trb(EP_BULK_OUT_PHYS, &g_bulk_trb[0], &g_bulk_out_rsc) != 0) {
        g_bulk_out_armed = 0;
        return -1;
    }
    uint32_t t0 = r5_timer_now();
    while (!g_bulk_out_done) {
        uint32_t evt = poll_dwc3_event();
        if (evt != 0u) {
            dispatch_event(evt);
        }
        r5_led_tick_activity();
        if (!g_bulk_ready) {
            return -2;
        }
        if ((uint32_t)(r5_timer_now() - t0) > (R5_TIMER0_HZ * 10u)) {
            ep_end_xfer(EP_BULK_OUT_PHYS, g_bulk_out_rsc);
            uint32_t de;
            while ((de = poll_dwc3_event()) != 0u) {
                dispatch_event(de);
            }
            g_bulk_out_armed = 0;
            g_bulk_out_done = 0;
            return -3;
        }
    }
    uint32_t rem = g_bulk_trb[0].size & 0x00FFFFFFu;
    uint32_t got = (aligned >= rem) ? (aligned - rem) : 0u;
    if (got > max_len) {
        got = max_len;
    }
    if (out_len != NULL) {
        *out_len = got;
    }
    return 0;
}

void r5_usb_poll_loop(void)
{
    for (;;) {
        uint32_t evt = poll_dwc3_event();
        if (evt != 0u) {
            dispatch_event(evt);
        }
        if (g_enable_bulk_pending && g_ep0_state == EP0_ST_SETUP) {
            g_enable_bulk_pending = 0;
            bulk_enable_now();
        }
        if (g_bulk_out_done) {
            uint32_t n = g_bulk_out_got;
            g_bulk_out_done = 0;
            if (n > 0u) {
                r5_fastboot_on_command(g_cmd_rx_buf, n);
            }
            if (g_bulk_ready && !g_bulk_out_armed) {
                bulk_arm_rx(g_cmd_rx_buf, g_bulk_mps);
            }
        }
#if R5_USB_PORT_TYPEC && R5_USB_DPDM_FLIP_EN && R5_USB_TYPEC_AUTO_FLIP
        usb_typec_try_auto_flip();
#endif
        r5_led_tick_activity();
    }
}
