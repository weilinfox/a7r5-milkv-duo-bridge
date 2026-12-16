/*
 * SPDX-License-Identifier: MIT
 *
 * uart_termios2.h - Non-standard baud rate UART driver for Milk-V Duo Linux.
 *
 * Uses Linux TCGETS2/TCSETS2 (BOTHER) ioctl to configure exact 48000 baud 8O1
 * (odd parity) for Sony CXD90057 BootROM serial boot and 115200 baud 8N1 for
 * fastboot console, with a portable POSIX/IOSSIOSPEED fallback for host builds.
 */

#ifndef DUO_UART_TERMIOS2_H
#define DUO_UART_TERMIOS2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef struct {
    int      fd;
    uint32_t current_baud;
    bool     odd_parity;
    char     dev_path[256];
} duo_uart_t;

/* Open UART device in raw non-blocking mode and set initial baud rate (8N1). */
int duo_uart_open(duo_uart_t *u, const char *dev_path, uint32_t initial_baud);

/* Close UART device safely. */
void duo_uart_close(duo_uart_t *u);

/* Set arbitrary baud rate and framing (odd_parity=true -> 8O1, false -> 8N1). */
int duo_uart_set_config(duo_uart_t *u, uint32_t baud, bool odd_parity);

/* Convenience wrapper for 8N1 baud switch (baud=0 keeps fd idle). */
int duo_uart_set_baud(duo_uart_t *u, uint32_t baud);

/* Write full buffer to UART (call duo_uart_drain() to wait for physical shift-out). Returns 0 on success, -1 on error. */
int duo_uart_write_all(duo_uart_t *u, const uint8_t *buf, size_t len);

/* Read up to cap bytes with timeout_ms (>=0). Returns >=0 bytes read, or -1 on error. */
ssize_t duo_uart_read(duo_uart_t *u, uint8_t *buf, size_t cap, int timeout_ms);

/* Flush RX/TX hardware FIFOs. */
int duo_uart_flush(duo_uart_t *u);

/* Wait until all queued TX bytes have physically left the UART shift register. */
int duo_uart_drain(duo_uart_t *u);

#endif /* DUO_UART_TERMIOS2_H */
