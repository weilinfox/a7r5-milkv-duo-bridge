/*
 * SPDX-License-Identifier: MIT
 *
 * uart_termios2.c - Linux TCGETS2/TCSETS2 (BOTHER) non-standard baud driver
 *                   for Milk-V Duo UART2/UART4 (GP4/GP5).
 *
 * NOTE: On Linux, <asm/termbits.h> and <termios.h> define conflicting structs
 * (`struct termios` vs `struct termios2`). We keep <asm/termbits.h> isolated
 * to this translation unit when __linux__ is defined.
 */

#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "uart_termios2.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static bool is_protected_console_tty(const char *dev_path)
{
    if (!dev_path || dev_path[0] == '\0') {
        return true;
    }
    const char *candidates[2] = { dev_path, NULL };
    char resolved[PATH_MAX];
    if (realpath(dev_path, resolved) != NULL) {
        candidates[1] = resolved;
    }
    for (int i = 0; i < 2; i++) {
        const char *p = candidates[i];
        if (!p) {
            continue;
        }
        const char *base = strrchr(p, '/');
        base = base ? (base + 1) : p;
        if (strcmp(base, "ttyS0") == 0 || strcmp(base, "console") == 0) {
            return true;
        }
    }
    return false;
}

#ifdef __linux__
#include <asm/ioctls.h>
#include <asm/termbits.h>
#ifndef BOTHER
#define BOTHER 0010000
#endif
#else
#include <termios.h>
#ifdef __APPLE__
#include <IOKit/serial/ioss.h>
#endif
#endif

static int configure_raw_and_baud(int fd, uint32_t baud, bool odd_parity)
{
#ifdef __linux__
    struct termios2 tio;
    memset(&tio, 0, sizeof(tio));
    if (ioctl(fd, TCGETS2, &tio) < 0) {
        return -1;
    }

    /* Raw 8-bit, 1 stop bit, optional odd parity (8O1 for BootROM, 8N1 for console) */
    tio.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP |
                               INLCR | IGNCR | ICRNL | IXON | IXOFF | IXANY);
    tio.c_oflag &= (tcflag_t)~(OPOST | ONLCR | OCRNL);
    tio.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    tio.c_cflag &= (tcflag_t)~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS);
    tio.c_cflag |= (tcflag_t)(CS8 | CREAD | CLOCAL);
    if (odd_parity) {
        tio.c_cflag |= (tcflag_t)(PARENB | PARODD);
    }

    /* Non-standard arbitrary baud via BOTHER */
    tio.c_cflag &= (tcflag_t)~CBAUD;
    tio.c_cflag |= (tcflag_t)BOTHER;
    tio.c_ispeed = baud;
    tio.c_ospeed = baud;

    tio.c_cc[VMIN]  = 0;
    tio.c_cc[VTIME] = 0;

    if (ioctl(fd, TCSETSW2, &tio) < 0) {
        if (ioctl(fd, TCSETS2, &tio) < 0) {
            return -1;
        }
    }
    return 0;
#else
    struct termios tio;
    memset(&tio, 0, sizeof(tio));
    if (tcgetattr(fd, &tio) < 0) {
        return -1;
    }

    cfmakeraw(&tio);
    tio.c_cflag &= (tcflag_t)~(PARENB | PARODD | CSTOPB | CRTSCTS);
    tio.c_cflag |= (tcflag_t)(CS8 | CREAD | CLOCAL);
    if (odd_parity) {
        tio.c_cflag |= (tcflag_t)(PARENB | PARODD);
    }
    tio.c_cc[VMIN]  = 0;
    tio.c_cc[VTIME] = 0;

    speed_t std_baud = B115200;
    int use_custom = 0;
    switch (baud) {
    case 9600:   std_baud = B9600;   break;
    case 19200:  std_baud = B19200;  break;
    case 38400:  std_baud = B38400;  break;
    case 57600:  std_baud = B57600;  break;
    case 115200: std_baud = B115200; break;
    default:
        use_custom = 1;
        break;
    }

    if (!use_custom) {
        cfsetispeed(&tio, std_baud);
        cfsetospeed(&tio, std_baud);
    }
    if (tcsetattr(fd, TCSADRAIN, &tio) < 0) {
        return -1;
    }

#ifdef __APPLE__
    if (use_custom) {
        speed_t custom_speed = (speed_t)baud;
        if (ioctl(fd, IOSSIOSPEED, &custom_speed) < 0) {
            return -1;
        }
    }
#else
    (void)use_custom;
#endif
    return 0;
#endif
}

int duo_uart_open(duo_uart_t *u, const char *dev_path, uint32_t initial_baud)
{
    if (!u || !dev_path || dev_path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    if (is_protected_console_tty(dev_path)) {
        errno = EACCES;
        return -1;
    }
    memset(u, 0, sizeof(*u));
    u->fd = -1;

    int fd = open(dev_path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        return -1;
    }

    if (initial_baud > 0) {
        if (configure_raw_and_baud(fd, initial_baud, false) < 0) {
            int saved = errno;
            close(fd);
            errno = saved;
            return -1;
        }
    }

    u->fd = fd;
    u->current_baud = initial_baud;
    u->odd_parity = false;
    snprintf(u->dev_path, sizeof(u->dev_path), "%s", dev_path);
    return 0;
}

void duo_uart_close(duo_uart_t *u)
{
    if (!u) {
        return;
    }
    if (u->fd >= 0) {
        close(u->fd);
        u->fd = -1;
    }
    u->current_baud = 0;
    u->odd_parity = false;
}

int duo_uart_set_config(duo_uart_t *u, uint32_t baud, bool odd_parity)
{
    if (!u || u->fd < 0) {
        errno = EBADF;
        return -1;
    }
    if (baud == 0) {
        /* 0 means logical idle/disable; keep fd open without reconfiguring baud */
        u->current_baud = 0;
        u->odd_parity = false;
        return 0;
    }
    if (configure_raw_and_baud(u->fd, baud, odd_parity) < 0) {
        return -1;
    }
    u->current_baud = baud;
    u->odd_parity = odd_parity;
    return 0;
}

int duo_uart_set_baud(duo_uart_t *u, uint32_t baud)
{
    return duo_uart_set_config(u, baud, false);
}

int duo_uart_flush(duo_uart_t *u)
{
    if (!u || u->fd < 0) {
        errno = EBADF;
        return -1;
    }
#ifdef __linux__
    return ioctl(u->fd, TCFLSH, 2 /* TCIOFLUSH */);
#else
    return tcflush(u->fd, TCIOFLUSH);
#endif
}

int duo_uart_drain(duo_uart_t *u)
{
    if (!u || u->fd < 0) {
        errno = EBADF;
        return -1;
    }
#ifdef __linux__
    return ioctl(u->fd, TCSBRK, 1);
#else
    return tcdrain(u->fd);
#endif
}

int duo_uart_write_all(duo_uart_t *u, const uint8_t *buf, size_t len)
{
    if (!u || u->fd < 0) {
        errno = EBADF;
        return -1;
    }
    if (!buf && len > 0) {
        errno = EINVAL;
        return -1;
    }

    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(u->fd, buf + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            struct pollfd pfd;
            pfd.fd = u->fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, 2000);
            if (pr < 0 && errno == EINTR) {
                continue;
            }
            if (pr <= 0) {
                errno = ETIMEDOUT;
                return -1;
            }
            continue;
        }
        return -1;
    }
    return 0;
}

ssize_t duo_uart_read(duo_uart_t *u, uint8_t *buf, size_t cap, int timeout_ms)
{
    if (!u || u->fd < 0 || !buf || cap == 0) {
        errno = EINVAL;
        return -1;
    }

    struct pollfd pfd;
    pfd.fd = u->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    int pr = poll(&pfd, 1, timeout_ms);
    if (pr < 0) {
        if (errno == EINTR) {
            return 0;
        }
        return -1;
    }
    if (pr == 0) {
        return 0;
    }

    ssize_t n = read(u->fd, buf, cap);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return 0;
    }
    return n;
}
