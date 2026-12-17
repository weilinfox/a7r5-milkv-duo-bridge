/* SPDX-License-Identifier: GPL-2.0-only */
/* AArch64 EL3 entry point for CXD90058 (Cetus) SPI/UART proxy agent at 0xFE020000 */

    .arch armv8-a
    .section .text.entry, "ax"
    .global _start

_start:
    mrs     x0, mpidr_el1
    and     x0, x0, #0xff
    cbz     x0, .Lcetus_primary
.Lcetus_park:
    wfe
    b       .Lcetus_park

.Lcetus_primary:
    msr     daifset, #0xf
    mrs     x0, CurrentEL
    lsr     x0, x0, #2
    cmp     x0, #3
    b.ne    .Lcetus_fp_el1
    msr     cptr_el3, xzr
.Lcetus_fp_el1:
    mov     x0, #(3 << 20)
    msr     cpacr_el1, x0
    isb

    ldr     x0, =__cetus_stack_top
    mov     sp, x0

    ldr     x0, =__cetus_bss_start
    ldr     x1, =__cetus_bss_end
.Lcetus_zero:
    cmp     x0, x1
    b.hs    .Lcetus_run
    str     xzr, [x0], #8
    b       .Lcetus_zero

.Lcetus_run:
    bl      cetus_agent_main
.Lcetus_halt:
    wfe
    b       .Lcetus_halt

    .ltorg
