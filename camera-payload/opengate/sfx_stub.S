/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Minimal AArch64 EL3 LZSS self-extracting stub for Mira (CXD90057) eSRAM.
 * Loaded at 0xFE020000 by BootROM UART serial-boot; unpacks embedded LZSS
 * stream (4-byte LE raw_len + 8-flag-bit LZSS blocks, 12-bit off / 4-bit len)
 * into 0xFE028000, cleans D-cache PoU + invalidates I-cache, and jumps to
 * 0xFE028000. Uses integer registers only (zero stack, zero BSS, zero FP/SIMD).
 */

    .arch armv8-a
    .section .text.entry, "ax"
    .global _start

_start:
    msr     daifset, #0xf
    adr     x0, r5_og_lzss_hdr
    ldr     w3, [x0], #4                /* w3 = exact unpacked length */
    movz    x1, #0x8000
    movk    x1, #0xfe02, lsl #16        /* x1 = 0xFE028000 (dst_base) */
    mov     x2, x1                      /* x2 = dst cursor */
    add     x4, x1, w3, uxtw            /* x4 = dst_end */

.Louter:
    cmp     x2, x4
    b.hs    .Ldone
    ldrb    w5, [x0], #1                /* w5 = 8-bit flag byte */
    mov     w6, #8

.Lbit_loop:
    cmp     x2, x4
    b.hs    .Ldone
    tbz     w5, #0, .Lliteral

    /* Match token: 16-bit LE ((off - 1) << 4) | (len - 3) */
    ldrb    w7, [x0], #1
    ldrb    w8, [x0], #1
    orr     w7, w7, w8, lsl #8
    and     w8, w7, #0xf
    add     w8, w8, #3                  /* len = 3..18 */
    lsr     w7, w7, #4
    add     w7, w7, #1                  /* off = 1..4096 */
    sub     x9, x2, w7, uxtw            /* match src = dst - off */
.Lcopy:
    ldrb    w10, [x9], #1
    strb    w10, [x2], #1
    subs    w8, w8, #1
    b.ne    .Lcopy
    b       .Lnext

.Lliteral:
    ldrb    w7, [x0], #1
    strb    w7, [x2], #1

.Lnext:
    lsr     w5, w5, #1
    subs    w6, w6, #1
    b.ne    .Lbit_loop
    b       .Louter

.Ldone:
    /* Clean unpacked code to PoU (harmless if D-cache off) and sync I-cache */
    mov     x9, x1
.Lcache_clean:
    dc      cvau, x9
    add     x9, x9, #64
    cmp     x9, x4
    b.lo    .Lcache_clean
    dsb     sy
    ic      iallu
    dsb     sy
    isb
    br      x1
