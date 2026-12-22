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

/*
 * opengate/sfx_stub.S & opengate/sfx_lzma.c (ARM64 BCJ + LZMA1 SFX Stage-0 decompressor):
 *   - r5_sfx_lzma_unpack(const uint8_t *hdr, uint8_t *dst):
 *       ARM64 B/BL BCJ + LZMA1 (lc=0, lp=2, pb=2, dict_size=16384) self-extractor
 *       invoked by sfx_stub.S (_start @ 0xFE020000) with SP=0xFE110000 (USBDMA stack)
 *       and 4246-prob (8492 B) probability table in USBDMA (0xFE100000..0xFE10214F),
 *       unpacking r5_og_lzma_hdr -> 0xFE028000 (disjoint from SFX & state), followed
 *       by inline AArch64 B/BL reverse BCJ + dc cvau + dsb sy + ic iallu + dsb sy +
 *       isb and br 0xFE028000.
 */
uint8_t *r5_sfx_lzma_unpack(const uint8_t *hdr, uint8_t *dst);

/*
 * chainload/main.c (Route A Stage 2 extension ABI):
 *   - r5_mira_pre_krne_hook(void *ctx):
 *       Hooked at loader_emmc.bin 0xFE04F474 (PATCH_PREKRNE_BL_VA) right before
 *       MIRA_SEND_KRNE_VA(ctx). Maps Cetus DRAM (0x8_00108000 / 0x00108000) via
 *       Mira's PCIe outbound iATU, polls cp_va load-completion sentinels
 *       (0x858B5C == 0x6842BDF0u, 0x15E5DC == 0xF5B16801u, CP_CAVE_PRE_OFF ==
 *       CP_CAVE_PRE_MAGIC, 0x00B1DF24 == 0x0FEDA740u, and 0x00CAB6DC == 0x00005000u)
 *       BEFORE applying any writes, checks cave zero regions and verifies all
 *       pre-image block-run words via 32-bit FNV-1a (run_patch_table), flushes
 *       modified lines via dc cvac + dsb sy + readback, and hands off to
 *       MIRA_SEND_KRNE_VA(ctx).
 *   - r5_mira_pre_kernel_hook(void) / post-Cetus handoff:
 *       Hooked at loader_emmc.bin 0xFE04EB00 (PATCH_PREKERN_BL_VA) after Cetus
 *       KRNE + Ld Config MEM. Patches av-cam.bin (0x401000000) and initrd.img
 *       (0x408000000) in Mira DRAM with strict FNV-1a / pre-image verification,
 *       issues dsb sy, and calls MIRA_CACHE_CLEAN_ALL_VA() (dc cisw).
 *       (Note: r5_mira_post_cetus_hook alias in Milestone specs refers to this
 *       post-Cetus / pre-Kernel DRAM patching stage before Linux boot.)
 *   - Cache maintenance contract for external hook modules:
 *       1. Mira eSRAM/code patches: dc cvau + dsb sy + ic iallu + dsb sy + isb.
 *       2. Cetus DRAM over PCIe outbound window: dc cvac per modified 64B line
 *          + dsb sy + MMIO readback of the last modified word.
 */
static inline void r5_dcache_clean_poc(uint64_t va)
{
    __asm__ volatile("dc cvac, %0" :: "r"(va) : "memory");
}

#endif /* R5_PAYLOAD_H */
