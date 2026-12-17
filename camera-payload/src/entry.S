/* SPDX-License-Identifier: GPL-2.0-only */
/* AArch64 EL3 entry point for CXD90057 (Mira) bare-metal payload at 0xFE020000 */

    .arch armv8-a
    .section .text.entry, "ax"
    .global _start

_start:
    /* Halt secondary cores if any wake unexpectedly */
    mrs     x0, mpidr_el1
    and     x0, x0, #0xff
    cbz     x0, .Lprimary_core
.Lpark_secondary:
    wfe
    b       .Lpark_secondary

.Lprimary_core:
    msr     daifset, #0xf
    mrs     x0, CurrentEL
    lsr     x0, x0, #2
    cmp     x0, #3
    b.ne    .Lfp_el1
    msr     cptr_el3, xzr
.Lfp_el1:
    mov     x0, #(3 << 20)
    msr     cpacr_el1, x0
    isb

    ldr     x0, =__r5_stack_top
    mov     sp, x0

    ldr     x0, =__r5_bss_start
    ldr     x1, =__r5_bss_end
.Lzero_bss:
    cmp     x0, x1
    b.hs    .Lcall_main
    str     xzr, [x0], #8
    b       .Lzero_bss

.Lcall_main:
    bl      r5_main
.Lhalt_loop:
    wfe
    b       .Lhalt_loop

    .ltorg
