/*
 * SPDX-License-Identifier: MIT
 *
 * Zero-dependency Linux usbdevfs backend for Milk-V Duo (CV1800B / Duo 256M).
 *
 * Scans /sys/bus/usb/devices/ for VID=0x18d1 PID=0x4ee0, opens
 * /dev/bus/usb/<bus>/<dev>, configures bConfigurationValue=1, locates the
 * vendor Fastboot interface (class=255, subclass=66, protocol=3) and its
 * Bulk IN/OUT endpoints from raw USB descriptors, claims the interface, and
 * transfers data via USBDEVFS_BULK ioctls.
 *
 * Compiles statically against musl libc with zero external libraries.
 */
#define _POSIX_C_SOURCE 200809L

#ifndef __linux__
#error "usb_usbfs.c requires Linux (<linux/usbdevice_fs.h>)"
#endif

#include "usb_transport.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usb/ch9.h>
#include <linux/usbdevice_fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* Linux kernel drivers/usb/core/devio.c MAX_USBFS_BUFFER_SIZE limit */
#define USBFS_MAX_BULK_LEN 16384U
#define USBFS_POLL_STEP_MS 100U

typedef struct {
    int     fd;
    uint8_t interface_num;
    int     claimed;
} usbfs_ctx_t;

typedef struct {
    unsigned int busnum;
    unsigned int devnum;
    int          config_val;
    char         sysfs_name[256];
} usbfs_candidate_t;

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

static int read_sysfs_line(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    ssize_t n = read(fd, buf, cap - 1U);
    close(fd);
    if (n <= 0) {
        return -1;
    }
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    return 0;
}

static int read_sysfs_uint(const char *dir, const char *file, int base, unsigned int *out) {
    char path[512];
    char buf[64];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, file);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        return -1;
    }
    if (read_sysfs_line(path, buf, sizeof(buf)) != 0 || buf[0] == '\0') {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(buf, &end, base);
    if (errno != 0 || end == buf || *end != '\0') {
        return -1;
    }
    *out = (unsigned int)v;
    return 0;
}

static int find_single_device(usbfs_candidate_t *found) {
    DIR *dir = opendir("/sys/bus/usb/devices");
    if (dir == NULL) {
        return USB_ERR_OPEN;
    }

    int matches = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.' || strchr(ent->d_name, ':') != NULL) {
            continue;
        }
        char devdir[512];
        int n = snprintf(devdir, sizeof(devdir), "/sys/bus/usb/devices/%s", ent->d_name);
        if (n < 0 || (size_t)n >= sizeof(devdir)) {
            continue;
        }

        unsigned int vid = 0, pid = 0;
        if (read_sysfs_uint(devdir, "idVendor", 16, &vid) != 0 ||
            read_sysfs_uint(devdir, "idProduct", 16, &pid) != 0) {
            continue;
        }
        if (vid != R5_USB_VID || pid != R5_USB_PID) {
            continue;
        }

        unsigned int busnum = 0, devnum = 0;
        if (read_sysfs_uint(devdir, "busnum", 10, &busnum) != 0 ||
            read_sysfs_uint(devdir, "devnum", 10, &devnum) != 0) {
            continue;
        }

        matches++;
        if (matches > 1) {
            closedir(dir);
            fprintf(stderr, "Multiple targets %04x:%04x detected\n", R5_USB_VID, R5_USB_PID);
            return USB_ERR_MULTIPLE;
        }

        unsigned int cfg = 0;
        if (read_sysfs_uint(devdir, "bConfigurationValue", 10, &cfg) != 0) {
            cfg = 0;
        }

        found->busnum = busnum;
        found->devnum = devnum;
        found->config_val = (int)cfg;
        snprintf(found->sysfs_name, sizeof(found->sysfs_name), "%s", ent->d_name);
    }

    closedir(dir);
    return matches == 1 ? USB_OK : USB_ERR_NOT_FOUND;
}

static int parse_fastboot_descriptors(int fd, uint8_t *iface_num,
                                      uint8_t *ep_in, uint16_t *mps_in,
                                      uint8_t *ep_out, uint16_t *mps_out) {
    uint8_t buf[4096];
    if (lseek(fd, 0, SEEK_SET) == (off_t)-1) {
        return USB_ERR_ENDPOINTS;
    }
    ssize_t total = read(fd, buf, sizeof(buf));
    if (total <= 0) {
        return USB_ERR_ENDPOINTS;
    }

    int in_config = 0;
    int in_fastboot_if = 0;
    int matched_if_count = 0;
    uint8_t found_if = 0;
    uint8_t found_in = 0, found_out = 0;
    uint16_t found_mps_in = 0, found_mps_out = 0;

    size_t pos = 0;
    size_t len = (size_t)total;
    while (pos + 2U <= len) {
        uint8_t dlen = buf[pos];
        uint8_t dtype = buf[pos + 1U];
        if (dlen < 2U || pos + dlen > len) {
            break;
        }

        if (dtype == USB_DT_CONFIG && dlen >= USB_DT_CONFIG_SIZE) {
            uint8_t cfg_val = buf[pos + 5U];
            in_config = (cfg_val == R5_USB_CONFIG_VALUE);
            in_fastboot_if = 0;
        } else if (dtype == USB_DT_INTERFACE && dlen >= USB_DT_INTERFACE_SIZE && in_config) {
            uint8_t if_no    = buf[pos + 2U];
            uint8_t alt      = buf[pos + 3U];
            uint8_t if_cls   = buf[pos + 5U];
            uint8_t if_sub   = buf[pos + 6U];
            uint8_t if_proto = buf[pos + 7U];
            if (alt == 0U &&
                if_cls == R5_USB_IF_CLASS &&
                if_sub == R5_USB_IF_SUBCLASS &&
                if_proto == R5_USB_IF_PROTOCOL) {
                matched_if_count++;
                if (matched_if_count > 1) {
                    fprintf(stderr, "Multiple matching fastboot interfaces on device\n");
                    return USB_ERR_MULTIPLE;
                }
                in_fastboot_if = 1;
                found_if = if_no;
                found_in = 0;
                found_out = 0;
                found_mps_in = 0;
                found_mps_out = 0;
            } else {
                in_fastboot_if = 0;
            }
        } else if (dtype == USB_DT_ENDPOINT && dlen >= USB_DT_ENDPOINT_SIZE && in_fastboot_if) {
            uint8_t addr = buf[pos + 2U];
            uint8_t attr = buf[pos + 3U];
            uint16_t mps = (uint16_t)((uint16_t)buf[pos + 4U] | ((uint16_t)buf[pos + 5U] << 8));
            if ((attr & USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_BULK) {
                if ((addr & USB_ENDPOINT_DIR_MASK) == USB_DIR_IN) {
                    found_in = addr;
                    found_mps_in = (uint16_t)(mps & 0x07ffU);
                } else {
                    found_out = addr;
                    found_mps_out = (uint16_t)(mps & 0x07ffU);
                }
            }
        }
        pos += dlen;
    }

    if (matched_if_count != 1 || found_in == 0U || found_out == 0U) {
        return USB_ERR_ENDPOINTS;
    }

    *iface_num = found_if;
    *ep_in = found_in;
    *mps_in = found_mps_in;
    *ep_out = found_out;
    *mps_out = found_mps_out;
    return USB_OK;
}

static int usbfs_bulk_write(usb_transport_t *t, const uint8_t *buf, size_t len,
                            unsigned int timeout_ms, size_t *transferred) {
    usbfs_ctx_t *ctx = (usbfs_ctx_t *)t->ctx;
    size_t done = 0;

    while (done < len) {
        size_t chunk = len - done;
        if (chunk > USBFS_MAX_BULK_LEN) {
            chunk = USBFS_MAX_BULK_LEN;
        }
        struct usbdevfs_bulktransfer xfer;
        memset(&xfer, 0, sizeof(xfer));
        xfer.ep = t->ep_out;
        xfer.len = (unsigned int)chunk;
        xfer.timeout = timeout_ms;
        xfer.data = (void *)(buf + done);

        /* Do not loop on EINTR so SIGINT/SIGTERM wakes immediately and cleans up .part files. */
        int r = ioctl(ctx->fd, USBDEVFS_BULK, &xfer);

        if (r < 0) {
            int err = errno;
            if (transferred != NULL) {
                *transferred = done;
            }
            if (err == EPIPE) {
                unsigned int ep = t->ep_out;
                (void)ioctl(ctx->fd, USBDEVFS_CLEAR_HALT, &ep);
            }
            if (err == ETIMEDOUT || err == EAGAIN) {
                return USB_ERR_TIMEOUT;
            }
            fprintf(stderr, "USBDEVFS_BULK write failed: %s\n", strerror(err));
            return USB_ERR_IO;
        }
        if (r == 0) {
            if (transferred != NULL) {
                *transferred = done;
            }
            return USB_ERR_IO;
        }
        done += (size_t)r;
    }

    if (transferred != NULL) {
        *transferred = done;
    }
    return USB_OK;
}

static int usbfs_bulk_read(usb_transport_t *t, uint8_t *buf, size_t len,
                           unsigned int timeout_ms, size_t *transferred) {
    usbfs_ctx_t *ctx = (usbfs_ctx_t *)t->ctx;
    if (len == 0U) {
        if (transferred != NULL) {
            *transferred = 0U;
        }
        return USB_OK;
    }

    size_t req = len > USBFS_MAX_BULK_LEN ? USBFS_MAX_BULK_LEN : len;
    struct usbdevfs_bulktransfer xfer;
    memset(&xfer, 0, sizeof(xfer));
    xfer.ep = t->ep_in;
    xfer.len = (unsigned int)req;
    xfer.timeout = timeout_ms;
    xfer.data = buf;

    /* Do not loop on EINTR so SIGINT/SIGTERM wakes immediately and cleans up .part files. */
    int r = ioctl(ctx->fd, USBDEVFS_BULK, &xfer);

    if (r < 0) {
        int err = errno;
        if (transferred != NULL) {
            *transferred = 0U;
        }
        if (err == EPIPE) {
            unsigned int ep = t->ep_in;
            (void)ioctl(ctx->fd, USBDEVFS_CLEAR_HALT, &ep);
        }
        if (err == ETIMEDOUT || err == EAGAIN) {
            return USB_ERR_TIMEOUT;
        }
        fprintf(stderr, "USBDEVFS_BULK read failed: %s\n", strerror(err));
        return USB_ERR_IO;
    }

    if (transferred != NULL) {
        *transferred = (size_t)r;
    }
    return USB_OK;
}

static void usbfs_close(usb_transport_t *t) {
    if (t == NULL || t->ctx == NULL) {
        return;
    }
    usbfs_ctx_t *ctx = (usbfs_ctx_t *)t->ctx;
    if (ctx->fd >= 0) {
        if (ctx->claimed) {
            unsigned int iface = ctx->interface_num;
            (void)ioctl(ctx->fd, USBDEVFS_RELEASEINTERFACE, &iface);
        }
        close(ctx->fd);
    }
    free(ctx);
    t->ctx = NULL;
    t->ops = NULL;
}

static const usb_transport_ops_t USBFS_OPS = {
    .bulk_write = usbfs_bulk_write,
    .bulk_read  = usbfs_bulk_read,
    .close      = usbfs_close,
};

static int claim_interface_usbfs(int fd, uint8_t iface_num) {
#ifdef USBDEVFS_DISCONNECT_CLAIM
    struct usbdevfs_disconnect_claim dc;
    memset(&dc, 0, sizeof(dc));
    dc.interface = iface_num;
    dc.flags = 0;
    if (ioctl(fd, USBDEVFS_DISCONNECT_CLAIM, &dc) == 0) {
        return USB_OK;
    }
    if (errno != ENOTTY && errno != EINVAL) {
        fprintf(stderr, "USBDEVFS_DISCONNECT_CLAIM(if=%u) failed: %s\n",
                iface_num, strerror(errno));
        return USB_ERR_CLAIM;
    }
#endif
    /* Fallback for older kernels: detach kernel driver via USBDEVFS_DISCONNECT, then claim */
    struct usbdevfs_ioctl cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.ifno = iface_num;
    cmd.ioctl_code = USBDEVFS_DISCONNECT;
    cmd.data = NULL;
    (void)ioctl(fd, USBDEVFS_IOCTL, &cmd);

    unsigned int iface = iface_num;
    if (ioctl(fd, USBDEVFS_CLAIMINTERFACE, &iface) != 0) {
        fprintf(stderr, "USBDEVFS_CLAIMINTERFACE(if=%u) failed: %s\n",
                iface_num, strerror(errno));
        return USB_ERR_CLAIM;
    }
    return USB_OK;
}

int usb_transport_open(usb_transport_t *out, int configure_only, unsigned int wait_timeout_ms) {
    if (out == NULL) {
        return USB_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));

    usbfs_candidate_t cand;
    memset(&cand, 0, sizeof(cand));

    uint64_t deadline = monotonic_ms() + (uint64_t)wait_timeout_ms;
    int find_rc;
    for (;;) {
        find_rc = find_single_device(&cand);
        if (find_rc == USB_OK || find_rc == USB_ERR_MULTIPLE) {
            break;
        }
        if (wait_timeout_ms == 0U || monotonic_ms() >= deadline) {
            break;
        }
        sleep_ms(USBFS_POLL_STEP_MS);
    }
    if (find_rc != USB_OK) {
        return find_rc;
    }

    char devpath[64];
    snprintf(devpath, sizeof(devpath), "/dev/bus/usb/%03u/%03u", cand.busnum, cand.devnum);
    int fd = open(devpath, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "open(%s) failed: %s\n", devpath, strerror(errno));
        return USB_ERR_OPEN;
    }

    printf("fastboot USB %04x:%04x bus=%u dev=%u configuration=%d\n",
           R5_USB_VID, R5_USB_PID, cand.busnum, cand.devnum, cand.config_val);

    if (cand.config_val != (int)R5_USB_CONFIG_VALUE) {
        unsigned int cfg = R5_USB_CONFIG_VALUE;
        if (ioctl(fd, USBDEVFS_SETCONFIGURATION, &cfg) != 0) {
            fprintf(stderr, "USBDEVFS_SETCONFIGURATION(1) failed: %s\n", strerror(errno));
            close(fd);
            return USB_ERR_CONFIG;
        }
        printf("SetConfiguration(%u)=0\n", cfg);
    }

    if (configure_only) {
        close(fd);
        out->bus_num = (uint8_t)cand.busnum;
        out->dev_addr = (uint8_t)cand.devnum;
        return USB_OK;
    }

    uint8_t iface_num = 0, ep_in = 0, ep_out = 0;
    uint16_t mps_in = 0, mps_out = 0;
    int prc = parse_fastboot_descriptors(fd, &iface_num, &ep_in, &mps_in, &ep_out, &mps_out);
    if (prc != USB_OK) {
        fprintf(stderr, "No configured fastboot interface (class=255 sub=66 proto=3)\n");
        close(fd);
        return prc;
    }

    int crc = claim_interface_usbfs(fd, iface_num);
    if (crc != USB_OK) {
        close(fd);
        return crc;
    }

    usbfs_ctx_t *ctx = (usbfs_ctx_t *)calloc(1U, sizeof(*ctx));
    if (ctx == NULL) {
        unsigned int iface = iface_num;
        (void)ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
        close(fd);
        return USB_ERR_OPEN;
    }
    ctx->fd = fd;
    ctx->interface_num = iface_num;
    ctx->claimed = 1;

    out->ops = &USBFS_OPS;
    out->ctx = ctx;
    out->bus_num = (uint8_t)cand.busnum;
    out->dev_addr = (uint8_t)cand.devnum;
    out->interface_num = iface_num;
    out->ep_in = ep_in;
    out->ep_out = ep_out;
    out->max_packet_in = mps_in;
    out->max_packet_out = mps_out;

    printf("PIPE IN  endpoint=0x%02x type=bulk packet=%u\n", ep_in, mps_in);
    printf("PIPE OUT endpoint=0x%02x type=bulk packet=%u\n", ep_out, mps_out);
    return USB_OK;
}
