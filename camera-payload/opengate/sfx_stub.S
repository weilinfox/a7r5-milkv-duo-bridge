/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Minimal AArch64 EL3 LZMA1 self-extracting stub for Mira (CXD90057) eSRAM.
 * Loaded at 0xFE020000 by BootROM UART serial-boot; sets up stack at 0xFE110000
 * (USBDMA, clear of 0xFE100000 probs and 0xFE028000 unpacked payload), calls
 * r5_sfx_lzma_unpack(), cleans D-cache PoU + invalidates I-cache, and jumps to
 * 0xFE028000. Uses integer registers only (zero FP/SIMD).
 */

    .arch armv8-a
    .section .text.entry, "ax"
    .global _start

_start:
    msr     daifset, #0xf
    movz    x9, #0xfe11, lsl #16        /* sp = 0xFE110000 (USBDMA stack) */
    mov     sp, x9
    adr     x0, r5_og_lzma_hdr
    movz    x1, #0x8000
    movk    x1, #0xfe02, lsl #16        /* x1 = 0xFE028000 (dst_base) */
    mov     x19, x1
    bl      r5_sfx_lzma_unpack          /* returns x0 = dst_end */
    mov     x9, x19
.Lcache_clean:
    dc      cvau, x9
    add     x9, x9, #64
    cmp     x9, x0
    b.lo    .Lcache_clean
    dsb     sy
    ic      iallu
    dsb     sy
    isb
    br      x19
