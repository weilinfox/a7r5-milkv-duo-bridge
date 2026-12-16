/*
 * SPDX-License-Identifier: MIT
 *
 * rtos_mailbox.c - Milk-V Duo `/dev/cvi-rtos-cmdqu` client for C906 real-time core.
 */

#include "rtos_mailbox.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/ioctl.h>
#endif

int duo_rtos_mbox_open(duo_rtos_mbox_t *m, const char *dev_path_opt)
{
    if (!m) {
        errno = EINVAL;
        return -1;
    }
    memset(m, 0, sizeof(*m));
    m->fd = -1;
    m->available = false;
    m->default_timeout_ms = 500U;
    snprintf(m->dev_path, sizeof(m->dev_path), "%s",
             (dev_path_opt && dev_path_opt[0]) ? dev_path_opt : DUO_MBOX_DEV_PATH);

#ifndef __linux__
    /* Mailbox driver exists only on Milk-V Duo Linux */
    errno = ENOSYS;
    return -1;
#else
    int fd = open(m->dev_path, O_RDWR);
    if (fd < 0) {
        /* Graceful fallback when cvi-rtos-cmdqu driver is not loaded */
        return -1;
    }
    m->fd = fd;
    m->available = true;

    if (duo_rtos_mbox_ping(m) < 0) {
        close(m->fd);
        m->fd = -1;
        m->available = false;
        return -1;
    }
    return 0;
#endif
}

void duo_rtos_mbox_close(duo_rtos_mbox_t *m)
{
    if (!m) {
        return;
    }
    if (m->fd >= 0) {
        close(m->fd);
        m->fd = -1;
    }
    m->available = false;
}

bool duo_rtos_mbox_is_available(const duo_rtos_mbox_t *m)
{
    return (m != NULL && m->available && m->fd >= 0);
}

int duo_rtos_mbox_send_wait(duo_rtos_mbox_t *m,
                            uint8_t cmd_id,
                            uint32_t param_in,
                            uint16_t timeout_ms,
                            uint32_t *param_out)
{
    if (!duo_rtos_mbox_is_available(m)) {
        errno = ENODEV;
        return -1;
    }

#ifndef __linux__
    (void)cmd_id;
    (void)param_in;
    (void)timeout_ms;
    (void)param_out;
    errno = ENOSYS;
    return -1;
#else
    duo_mbox_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.channel = DUO_SB_MAILBOX_CHANNEL;
    msg.cmd_and_flags = (uint8_t)((cmd_id & DUO_MBOX_CMD_MASK) | DUO_MBOX_FLAG_BLOCK);
    msg.timeout_ms = (timeout_ms > 0) ? timeout_ms : m->default_timeout_ms;
    msg.param = param_in;

    if (ioctl(m->fd, DUO_MBOX_IOCTL_SEND_WAIT, &msg) < 0) {
        return -1;
    }
    if (param_out) {
        *param_out = msg.param;
    }
    return 0;
#endif
}

int duo_rtos_mbox_ping(duo_rtos_mbox_t *m)
{
    uint32_t reply = 0;
    if (duo_rtos_mbox_send_wait(m, DUO_SB_CMD_PING, 0U, 200U, &reply) < 0) {
        return -1;
    }
    if (reply != DUO_SB_MAGIC_ACK) {
        errno = EPROTO;
        return -1;
    }
    return 0;
}

int duo_rtos_mbox_reset_pulse(duo_rtos_mbox_t *m, uint32_t pulse_ms)
{
    if (pulse_ms == 0) {
        pulse_ms = BROM_DEFAULT_RESET_MS;
    }
    uint16_t wait_ms = (uint16_t)((pulse_ms + 300U > 60000U) ? 60000U : (pulse_ms + 300U));
    return duo_rtos_mbox_send_wait(m, DUO_SB_CMD_RESET_PULSE, pulse_ms, wait_ms, NULL);
}

int duo_rtos_mbox_set_carrier(duo_rtos_mbox_t *m, bool enable, uint32_t baud)
{
    uint32_t baud_div100 = (baud / 100U) & 0xFFFFU;
    uint32_t param = (enable ? 1U : 0U) | (baud_div100 << 16);
    return duo_rtos_mbox_send_wait(m, DUO_SB_CMD_CARRIER_SET, param, 300U, NULL);
}

int duo_rtos_mbox_set_baud(duo_rtos_mbox_t *m, uint32_t baud)
{
    return duo_rtos_mbox_send_wait(m, DUO_SB_CMD_SET_BAUD, baud, 300U, NULL);
}

int duo_rtos_mbox_tx_blob(duo_rtos_mbox_t *m, const uint8_t *data, size_t len)
{
    if (!duo_rtos_mbox_is_available(m)) {
        errno = ENODEV;
        return -1;
    }
    if ((!data && len > 0) || len == 0 || len > BROM_MAX_RECORD_SIZE) {
        errno = EINVAL;
        return -1;
    }

    /*
     * Stage the complete BootROM record in C906 SRAM via RECORD_BEGIN/DATA/COMMIT
     * so C906 emits the 30-cycle 2 kHz preamble and full 48000-baud 8O1 record
     * back-to-back with zero Linux mailbox jitter or carrier interleaving.
     */
    uint32_t reply = 0U;
    if (duo_rtos_mbox_send_wait(m, DUO_SB_CMD_RECORD_BEGIN, (uint32_t)len, 300U, &reply) < 0 ||
        reply != 0U) {
        errno = (reply != 0U) ? EPROTO : errno;
        return -1;
    }

    size_t offset = 0;
    while (offset < len) {
        size_t rem = len - offset;
        uint8_t n = (rem >= 3U) ? 3U : (uint8_t)rem;
        uint32_t packed = duo_sb_pack_inline3(data + offset, n);
        reply = 0U;
        if (duo_rtos_mbox_send_wait(m, DUO_SB_CMD_RECORD_DATA, packed, 500U, &reply) < 0 ||
            reply != 0U) {
            errno = (reply != 0U) ? EPROTO : errno;
            return -1;
        }
        offset += n;
    }

    /* Commit: preamble (~15 ms) + up to 4100 bytes @ 48000 8O1 (~940 ms) */
    reply = 0U;
    if (duo_rtos_mbox_send_wait(m, DUO_SB_CMD_RECORD_COMMIT, 0U, 2000U, &reply) < 0 ||
        reply != 0U) {
        errno = (reply != 0U) ? EPROTO : errno;
        return -1;
    }
    return 0;
}

int duo_rtos_mbox_get_status(duo_rtos_mbox_t *m, uint32_t *status_out)
{
    return duo_rtos_mbox_send_wait(m, DUO_SB_CMD_GET_STATUS, 0U, 200U, status_out);
}
