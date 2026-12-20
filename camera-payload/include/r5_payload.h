/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Internal interfaces for the CXD90057 (Mira) bare-metal Fastboot payload.
 */
#ifndef R5_PAYLOAD_H
#define R5_PAYLOAD_H

#include "r5_config.h"
#include "r5_hw.h"

/* Bare-metal C entry point jumped to by src/entry.S (0xFE020000) */
void     r5_main(void);

/* Linker-embedded binary blobs */
extern const uint8_t r5_cetus_agent_start[];
extern const uint8_t r5_cetus_agent_end[];
extern const uint8_t r5_og_patch_start[];
extern const uint8_t r5_og_patch_end[];

/* soc_basic.c */
void     r5_timer_init(void);
uint32_t r5_timer_now(void);
void     r5_udelay(uint32_t us);
void     r5_mdelay(uint32_t ms);
void     r5_led_init(void);
void     r5_led_set(int on);
void     r5_led_pulse(uint32_t on_ms);
void     r5_led_blink_activity(void);
void     r5_led_tick_activity(void);
void     r5_system_reboot(void) __attribute__((noreturn));

/* cetus_link.c */
int      r5_cetus_bringup(void);
void     r5_cetus_release_nor_boot(void);
int      r5_cetus_chainload_prepare(uint32_t *out_p1, uint32_t *out_p2);
int      r5_cetus_chainload_go(void);
int      r5_cetus_status(void);
int      r5_cetus_is_ready(void);
int      r5_cetus_last_error(void);
int      r5_cetus_read(uint32_t addr, uint8_t *dst, uint32_t len, uint8_t unit);
int      r5_cetus_nor_id(uint32_t *jedec_out, uint32_t *size_out);
int      r5_cetus_nor_read(uint32_t offset, uint8_t *dst, uint32_t len);
void     r5_cetus_log(const char *msg);
void     r5_cetus_log_hex(const char *prefix, uint32_t val);

/* darwin_sio.c */
void     r5_darwin_init(void);
int      r5_darwin_read_vwdt(uint8_t counters[4], uint8_t reloads[3]);

/* emmc_sdhci.c */
int      r5_mmc_init(void);
int      r5_mmc_is_ready(void);
uint32_t r5_mmc_boot_sectors(void);
int      r5_mmc_select_part(uint32_t part_access);
int      r5_mmc_read_sectors(uint32_t lba, void *dst, uint32_t count);

/* crypto_spacc.c (runtime dynamic key derivation; zero hardcoded keys) */
void     r5_spacc_load_key(const uint8_t key[64]);
int      r5_spacc_xts_sector(void *dst, const void *src, uint32_t lba, int encrypt);
int      r5_crypto_ensure_user_key(void);
int      r5_crypto_get_user_key(uint8_t out_key[64]);
void     r5_crypto_reset_cache(void);

/* usb_dwc3.c */
int      r5_usb_init_and_connect(void);
void     r5_usb_disconnect(void);
void     r5_usb_poll_loop(void) __attribute__((noreturn));
int      r5_usb_bulk_send(const void *buf, uint32_t len);
int      r5_usb_bulk_recv(void *buf, uint32_t max_len, uint32_t *out_len);
void     r5_usb_bulk_stall_in(void);

/* fastboot_srv.c */
void     r5_fastboot_on_command(const uint8_t *cmd, uint32_t len);
void     r5_fastboot_on_reset(void);

#endif /* R5_PAYLOAD_H */
