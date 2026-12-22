/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Minimal AArch64 EL3 ARM64-BCJ + LZMA1 self-extracting stub for Mira eSRAM.
 */

    .arch armv8-a
    .section .text.entry, "ax"
    .global _start

_start:
    msr     daifset, #0xf
    movz    x9, #0xfe11, lsl #16        /* sp = 0xFE110000 (USBDMA stack) */
    mov     sp, x9
    adr     x0, r5_og_lzma_hdr
    sub     x19, x9, #0xe8, lsl #12     /* x19 = 0xFE028000 (dst_base) */
    mov     x1, x19
    bl      r5_sfx_lzma_unpack          /* returns x0 = dst_end */
    mov     x9, x19
.Lbcj_and_clean:
    ldr     w10, [x9]
    ubfx    w11, w10, #26, #5
    cmp     w11, #5                     /* B (0x05) or BL (0x25) */
    b.ne    1f
    sub     w11, w9, w19
    sub     w11, w10, w11, lsr #2
    bfxil   w10, w11, #0, #26
    str     w10, [x9]
1:
    dc      cvau, x9
    add     x9, x9, #4
    cmp     x9, x0
    b.lo    .Lbcj_and_clean
    dsb     sy
    ic      iallu
    dsb     sy
    isb
    br      x19
