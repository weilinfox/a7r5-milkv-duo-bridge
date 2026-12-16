/*
 * SPDX-License-Identifier: MIT
 *
 * rtos_mailbox.h - Milk-V Duo Linux <-> C906 Small Core Mailbox interface.
 *
 * Dispatches microsecond-accurate reset pulse, 48000 baud carrier generation,
 * and BootROM blob transmission to the CV1800B / SG2002 C906 @ 700 MHz real-time
 * core via `/dev/cvi-rtos-cmdqu` (DUO_MBOX_IOCTL_SEND_WAIT ioctl).
 *
 * Gracefully reports unavailable when `/dev/cvi-rtos-cmdqu` is not loaded so
 * callers can fall back cleanly to the Linux termios2 + sysfs GPIO backend.
 */

#ifndef DUO_RTOS_MAILBOX_H
#define DUO_RTOS_MAILBOX_H

#include "../protocol.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int      fd;
    bool     available;
    uint16_t default_timeout_ms;
    char     dev_path[128];
} duo_rtos_mbox_t;

/*
 * Open `/dev/cvi-rtos-cmdqu` (or custom dev_path_opt) and ping the C906 worker.
 * Returns 0 if the C906 real-time serialboot worker is online and responsive.
 * Returns -1 (with m->available = false) if device is absent or unsupported.
 */
int  duo_rtos_mbox_open(duo_rtos_mbox_t *m, const char *dev_path_opt);
void duo_rtos_mbox_close(duo_rtos_mbox_t *m);
bool duo_rtos_mbox_is_available(const duo_rtos_mbox_t *m);

/* Low-level blocking mailbox transaction (DUO_MBOX_IOCTL_SEND_WAIT). */
int  duo_rtos_mbox_send_wait(duo_rtos_mbox_t *m,
                             uint8_t cmd_id,
                             uint32_t param_in,
                             uint16_t timeout_ms,
                             uint32_t *param_out);

/* High-level serialboot commands delegated to C906 real-time core. */
int  duo_rtos_mbox_ping(duo_rtos_mbox_t *m);
int  duo_rtos_mbox_reset_pulse(duo_rtos_mbox_t *m, uint32_t pulse_ms);
int  duo_rtos_mbox_set_carrier(duo_rtos_mbox_t *m, bool enable, uint32_t baud);
int  duo_rtos_mbox_set_baud(duo_rtos_mbox_t *m, uint32_t baud);
int  duo_rtos_mbox_tx_blob(duo_rtos_mbox_t *m, const uint8_t *data, size_t len);
int  duo_rtos_mbox_get_status(duo_rtos_mbox_t *m, uint32_t *status_out);

#endif /* DUO_RTOS_MAILBOX_H */
