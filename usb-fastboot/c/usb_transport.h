/* SPDX-License-Identifier: MIT */
#ifndef R5_USB_TRANSPORT_H
#define R5_USB_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

/* Sony A7R V RAM-booted Fastboot USB identity */
#define R5_USB_VID                0x18d1U
#define R5_USB_PID                0x4ee0U
#define R5_USB_IF_CLASS           255U /* Vendor-specific */
#define R5_USB_IF_SUBCLASS        66U  /* Fastboot / ADB */
#define R5_USB_IF_PROTOCOL        3U   /* Fastboot */
#define R5_USB_CONFIG_VALUE       1U
#define R5_USB_DEFAULT_TIMEOUT_MS 5000U

/* Transport status codes */
#define USB_OK             0
#define USB_ERR_NOT_FOUND -1
#define USB_ERR_MULTIPLE  -2
#define USB_ERR_OPEN      -3
#define USB_ERR_CONFIG    -4
#define USB_ERR_CLAIM     -5
#define USB_ERR_ENDPOINTS -6
#define USB_ERR_IO        -7
#define USB_ERR_TIMEOUT   -8
#define USB_ERR_INVALID   -9

typedef struct usb_transport usb_transport_t;

typedef struct {
    int (*bulk_write)(usb_transport_t *t, const uint8_t *buf, size_t len,
                      unsigned int timeout_ms, size_t *transferred);
    int (*bulk_read)(usb_transport_t *t, uint8_t *buf, size_t len,
                     unsigned int timeout_ms, size_t *transferred);
    void (*close)(usb_transport_t *t);
} usb_transport_ops_t;

struct usb_transport {
    const usb_transport_ops_t *ops;
    void    *ctx;
    uint8_t  bus_num;
    uint8_t  dev_addr;
    uint8_t  interface_num;
    uint8_t  ep_in;
    uint8_t  ep_out;
    uint16_t max_packet_in;
    uint16_t max_packet_out;
};

/*
 * Discover and open the unique 18d1:4ee0 Fastboot USB interface.
 *
 * If configure_only is non-zero, sets USB configuration 1 (if needed) and closes
 * the handle immediately without claiming an interface.
 * If wait_timeout_ms > 0, polls until the device enumerates or timeout expires.
 */
int usb_transport_open(usb_transport_t *out, int configure_only, unsigned int wait_timeout_ms);

void usb_transport_close(usb_transport_t *t);

int usb_transport_bulk_write(usb_transport_t *t, const uint8_t *buf, size_t len,
                             unsigned int timeout_ms, size_t *transferred);

int usb_transport_bulk_read(usb_transport_t *t, uint8_t *buf, size_t len,
                            unsigned int timeout_ms, size_t *transferred);

const char *usb_transport_strerror(int err);

#endif /* R5_USB_TRANSPORT_H */
