/*
 * SPDX-License-Identifier: MIT
 *
 * Optional libusb-1.0 backend for Linux systems that ship libusb-1.0.
 * Implements the exact same usb_transport.h interface as usb_usbfs.c.
 */
#define _POSIX_C_SOURCE 200809L

#include "usb_transport.h"

#include <errno.h>
#include <libusb-1.0/libusb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LIBUSB_POLL_STEP_MS 100U

typedef struct {
    libusb_context       *usb_ctx;
    libusb_device_handle *handle;
    int                   interface_num;
    int                   claimed;
    int                   kernel_detached;
} libusb_ctx_t;

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sleep_ms(unsigned int ms) {
    struct timespec req;
    req.tv_sec = (time_t)(ms / 1000U);
    req.tv_nsec = (long)((ms % 1000U) * 1000000UL);
    while (nanosleep(&req, &req) == -1 && errno == EINTR) {
    }
}

static int lu_bulk_write(usb_transport_t *t, const uint8_t *buf, size_t len,
                         unsigned int timeout_ms, size_t *transferred) {
    libusb_ctx_t *ctx = (libusb_ctx_t *)t->ctx;
    size_t done = 0;

    while (done < len) {
        int chunk = (len - done) > 65536U ? 65536 : (int)(len - done);
        int actual = 0;
        int rc = libusb_bulk_transfer(ctx->handle, t->ep_out,
                                      (unsigned char *)(buf + done),
                                      chunk, &actual, timeout_ms);
        if (rc == LIBUSB_ERROR_TIMEOUT) {
            if (transferred != NULL) {
                *transferred = done + (size_t)(actual > 0 ? actual : 0);
            }
            return USB_ERR_TIMEOUT;
        }
        if (rc != 0 || actual <= 0) {
            if (rc == LIBUSB_ERROR_PIPE) {
                (void)libusb_clear_halt(ctx->handle, t->ep_out);
            }
            if (transferred != NULL) {
                *transferred = done + (size_t)(actual > 0 ? actual : 0);
            }
            fprintf(stderr, "libusb_bulk_transfer write failed: %s\n", libusb_error_name(rc));
            return USB_ERR_IO;
        }
        done += (size_t)actual;
    }

    if (transferred != NULL) {
        *transferred = done;
    }
    return USB_OK;
}

static int lu_bulk_read(usb_transport_t *t, uint8_t *buf, size_t len,
                        unsigned int timeout_ms, size_t *transferred) {
    libusb_ctx_t *ctx = (libusb_ctx_t *)t->ctx;
    int req = len > 65536U ? 65536 : (int)len;
    int actual = 0;
    int rc = libusb_bulk_transfer(ctx->handle, t->ep_in, buf, req, &actual, timeout_ms);
    if (rc == LIBUSB_ERROR_TIMEOUT) {
        if (transferred != NULL) {
            *transferred = (size_t)(actual > 0 ? actual : 0);
        }
        return USB_ERR_TIMEOUT;
    }
    if (rc != 0) {
        if (rc == LIBUSB_ERROR_PIPE) {
            (void)libusb_clear_halt(ctx->handle, t->ep_in);
        }
        if (transferred != NULL) {
            *transferred = 0U;
        }
        fprintf(stderr, "libusb_bulk_transfer read failed: %s\n", libusb_error_name(rc));
        return USB_ERR_IO;
    }
    if (transferred != NULL) {
        *transferred = (size_t)(actual > 0 ? actual : 0);
    }
    return USB_OK;
}

static void lu_close(usb_transport_t *t) {
    if (t == NULL || t->ctx == NULL) {
        return;
    }
    libusb_ctx_t *ctx = (libusb_ctx_t *)t->ctx;
    if (ctx->handle != NULL) {
        if (ctx->claimed) {
            (void)libusb_release_interface(ctx->handle, ctx->interface_num);
        }
        if (ctx->kernel_detached) {
            (void)libusb_attach_kernel_driver(ctx->handle, ctx->interface_num);
        }
        libusb_close(ctx->handle);
    }
    if (ctx->usb_ctx != NULL) {
        libusb_exit(ctx->usb_ctx);
    }
    free(ctx);
    t->ctx = NULL;
    t->ops = NULL;
}

static const usb_transport_ops_t LIBUSB_OPS = {
    .bulk_write = lu_bulk_write,
    .bulk_read  = lu_bulk_read,
    .close      = lu_close,
};

static int find_single_libusb_device(libusb_context *usb_ctx, libusb_device **out_dev) {
    libusb_device **list = NULL;
    ssize_t count = libusb_get_device_list(usb_ctx, &list);
    if (count < 0) {
        return USB_ERR_OPEN;
    }

    libusb_device *match = NULL;
    int matches = 0;
    for (ssize_t i = 0; i < count; i++) {
        struct libusb_device_descriptor desc;
        if (libusb_get_device_descriptor(list[i], &desc) != 0) {
            continue;
        }
        if (desc.idVendor == R5_USB_VID && desc.idProduct == R5_USB_PID) {
            matches++;
            if (matches == 1) {
                match = libusb_ref_device(list[i]);
            }
        }
    }
    libusb_free_device_list(list, 1);

    if (matches > 1) {
        if (match != NULL) {
            libusb_unref_device(match);
        }
        fprintf(stderr, "Multiple targets %04x:%04x detected\n", R5_USB_VID, R5_USB_PID);
        return USB_ERR_MULTIPLE;
    }
    if (matches == 0) {
        return USB_ERR_NOT_FOUND;
    }
    *out_dev = match;
    return USB_OK;
}

int usb_transport_open(usb_transport_t *out, int configure_only, unsigned int wait_timeout_ms) {
    if (out == NULL) {
        return USB_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));

    libusb_context *usb_ctx = NULL;
    if (libusb_init(&usb_ctx) != 0) {
        return USB_ERR_OPEN;
    }

    libusb_device *dev = NULL;
    uint64_t deadline = monotonic_ms() + (uint64_t)wait_timeout_ms;
    int find_rc;
    for (;;) {
        find_rc = find_single_libusb_device(usb_ctx, &dev);
        if (find_rc == USB_OK || find_rc == USB_ERR_MULTIPLE) {
            break;
        }
        if (wait_timeout_ms == 0U || monotonic_ms() >= deadline) {
            break;
        }
        sleep_ms(LIBUSB_POLL_STEP_MS);
    }
    if (find_rc != USB_OK) {
        libusb_exit(usb_ctx);
        return find_rc;
    }

    libusb_device_handle *handle = NULL;
    int rc = libusb_open(dev, &handle);
    if (rc != 0) {
        fprintf(stderr, "libusb_open failed: %s\n", libusb_error_name(rc));
        libusb_unref_device(dev);
        libusb_exit(usb_ctx);
        return USB_ERR_OPEN;
    }

    int current_cfg = 0;
    (void)libusb_get_configuration(handle, &current_cfg);
    uint8_t bus_num = libusb_get_bus_number(dev);
    uint8_t dev_addr = libusb_get_device_address(dev);
    printf("fastboot USB %04x:%04x bus=%u dev=%u configuration=%d\n",
           R5_USB_VID, R5_USB_PID, bus_num, dev_addr, current_cfg);

    if (current_cfg != (int)R5_USB_CONFIG_VALUE) {
        rc = libusb_set_configuration(handle, (int)R5_USB_CONFIG_VALUE);
        if (rc != 0) {
            fprintf(stderr, "libusb_set_configuration(1) failed: %s\n", libusb_error_name(rc));
            libusb_close(handle);
            libusb_unref_device(dev);
            libusb_exit(usb_ctx);
            return USB_ERR_CONFIG;
        }
        printf("SetConfiguration(%u)=0\n", R5_USB_CONFIG_VALUE);
    }

    if (configure_only) {
        libusb_close(handle);
        libusb_unref_device(dev);
        libusb_exit(usb_ctx);
        out->bus_num = bus_num;
        out->dev_addr = dev_addr;
        return USB_OK;
    }

    struct libusb_config_descriptor *cfg_desc = NULL;
    rc = libusb_get_active_config_descriptor(dev, &cfg_desc);
    libusb_unref_device(dev);
    if (rc != 0 || cfg_desc == NULL) {
        libusb_close(handle);
        libusb_exit(usb_ctx);
        return USB_ERR_ENDPOINTS;
    }

    int matched_if_count = 0;
    uint8_t iface_num = 0, ep_in = 0, ep_out = 0;
    uint16_t mps_in = 0, mps_out = 0;

    for (uint8_t i = 0; i < cfg_desc->bNumInterfaces; i++) {
        const struct libusb_interface *iface = &cfg_desc->interface[i];
        for (int a = 0; a < iface->num_altsetting; a++) {
            const struct libusb_interface_descriptor *alt = &iface->altsetting[a];
            if (alt->bAlternateSetting == 0U &&
                alt->bInterfaceClass == R5_USB_IF_CLASS &&
                alt->bInterfaceSubClass == R5_USB_IF_SUBCLASS &&
                alt->bInterfaceProtocol == R5_USB_IF_PROTOCOL) {
                matched_if_count++;
                if (matched_if_count > 1) {
                    libusb_free_config_descriptor(cfg_desc);
                    libusb_close(handle);
                    libusb_exit(usb_ctx);
                    return USB_ERR_MULTIPLE;
                }
                iface_num = alt->bInterfaceNumber;
                ep_in = 0;
                ep_out = 0;
                for (uint8_t e = 0; e < alt->bNumEndpoints; e++) {
                    const struct libusb_endpoint_descriptor *ep = &alt->endpoint[e];
                    if ((ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) == LIBUSB_TRANSFER_TYPE_BULK) {
                        if ((ep->bEndpointAddress & LIBUSB_ENDPOINT_DIR_MASK) == LIBUSB_ENDPOINT_IN) {
                            ep_in = ep->bEndpointAddress;
                            mps_in = (uint16_t)(ep->wMaxPacketSize & 0x07ffU);
                        } else {
                            ep_out = ep->bEndpointAddress;
                            mps_out = (uint16_t)(ep->wMaxPacketSize & 0x07ffU);
                        }
                    }
                }
            }
        }
    }
    libusb_free_config_descriptor(cfg_desc);

    if (matched_if_count != 1 || ep_in == 0U || ep_out == 0U) {
        libusb_close(handle);
        libusb_exit(usb_ctx);
        return USB_ERR_ENDPOINTS;
    }

    int detached = 0;
    if (libusb_kernel_driver_active(handle, iface_num) == 1) {
        if (libusb_detach_kernel_driver(handle, iface_num) == 0) {
            detached = 1;
        }
    }

    rc = libusb_claim_interface(handle, iface_num);
    if (rc != 0) {
        fprintf(stderr, "libusb_claim_interface(%u) failed: %s\n",
                iface_num, libusb_error_name(rc));
        if (detached) {
            (void)libusb_attach_kernel_driver(handle, iface_num);
        }
        libusb_close(handle);
        libusb_exit(usb_ctx);
        return USB_ERR_CLAIM;
    }

    libusb_ctx_t *ctx = (libusb_ctx_t *)calloc(1U, sizeof(*ctx));
    if (ctx == NULL) {
        (void)libusb_release_interface(handle, iface_num);
        if (detached) {
            (void)libusb_attach_kernel_driver(handle, iface_num);
        }
        libusb_close(handle);
        libusb_exit(usb_ctx);
        return USB_ERR_OPEN;
    }
    ctx->usb_ctx = usb_ctx;
    ctx->handle = handle;
    ctx->interface_num = iface_num;
    ctx->claimed = 1;
    ctx->kernel_detached = detached;

    out->ops = &LIBUSB_OPS;
    out->ctx = ctx;
    out->bus_num = bus_num;
    out->dev_addr = dev_addr;
    out->interface_num = iface_num;
    out->ep_in = ep_in;
    out->ep_out = ep_out;
    out->max_packet_in = mps_in;
    out->max_packet_out = mps_out;

    printf("PIPE IN  endpoint=0x%02x type=bulk packet=%u\n", ep_in, mps_in);
    printf("PIPE OUT endpoint=0x%02x type=bulk packet=%u\n", ep_out, mps_out);
    return USB_OK;
}
