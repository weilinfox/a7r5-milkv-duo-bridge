/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Build-time configuration for the CXD90057 (Mira) bare-metal Fastboot payload.
 *
 * Any option below can be edited directly in this header OR overridden from
 * the command line / Makefile, e.g.:
 *   make build-fastboot                 # default: Camera side USB Type-C (auto CC1/CC2)
 *   make build-fastboot USB_PORT=multi  # optional: Multi 15-pin front-row USB 2.0
 */
#ifndef R5_CONFIG_H
#define R5_CONFIG_H

/*
 * USB 2.0 High-Speed (480 Mbps) physical port selection for Fastboot 18d1:4ee0:
 *   1 = Camera side USB Type-C port (switches D+/D- mux + CC1/CC2 polarity mux) [default]
 *   0 = Multi 15-pin front-row USB 2.0 (A1=5V, A2=D-, A3=D+, A5=GND)
 */
#ifndef R5_USB_PORT_TYPEC
#define R5_USB_PORT_TYPEC           1
#endif

/*
 * Sony A7R V (ILCE-7RM5 / CXD90057) USB 2.0 D+/D- port selector GPIO:
 *   0 = Multi (UM) front-row USB 2.0 (cold-reset default)
 *   1 = Camera side USB Type-C port
 * Verified from CXD90057 GPL kernel (usb_otgcore) & A7R V port monitor config:
 *   GPIO port 17 (0xF102E000, GPIO_PORT_INT), bit 16.
 */
#ifndef R5_USB_MUX_GPIO_PORT
#define R5_USB_MUX_GPIO_PORT        17u
#endif
#ifndef R5_USB_MUX_GPIO_BIT
#define R5_USB_MUX_GPIO_BIT         16u
#endif

/*
 * Sony A7R V USB Type-C D+/D- CC1/CC2 polarity flip mux GPIO:
 *   0 = CC1 (normal plug orientation)
 *   1 = CC2 (flipped plug orientation)
 * Verified on A7R V: GPIO port 13 (0xF102A000), bit 1.
 */
#ifndef R5_USB_DPDM_FLIP_EN
#define R5_USB_DPDM_FLIP_EN         1
#endif
#ifndef R5_USB_DPDM_FLIP_GPIO_PORT
#define R5_USB_DPDM_FLIP_GPIO_PORT  13u
#endif
#ifndef R5_USB_DPDM_FLIP_GPIO_BIT
#define R5_USB_DPDM_FLIP_GPIO_BIT   1u
#endif

/* Initial Type-C D+/D- orientation: 0 = CC1, 1 = CC2 */
#ifndef R5_USB_TYPEC_CC_INIT
#define R5_USB_TYPEC_CC_INIT        0u
#endif

/*
 * When 1 (default), if no USB host reset/connect is observed within
 * R5_USB_TYPEC_FLIP_MS, toggle CC1 <-> CC2 and reconnect DCTL.RUN_STOP so a
 * Type-C cable works in BOTH plug orientations without reading the PD chip.
 */
#ifndef R5_USB_TYPEC_AUTO_FLIP
#define R5_USB_TYPEC_AUTO_FLIP      1
#endif
#ifndef R5_USB_TYPEC_FLIP_MS
#define R5_USB_TYPEC_FLIP_MS        1500u
#endif

#endif /* R5_CONFIG_H */
