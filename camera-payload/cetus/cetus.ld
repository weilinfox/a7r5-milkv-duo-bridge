/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Linker map for CXD90058 (Cetus) co-processor SPI/UART monitor agent.
 * Staged at 0xFE020000 in Cetus eSRAM over inter-chip PL022 SPI0.
 */

ENTRY(_start)

MEMORY
{
    SRAM (rwx) : ORIGIN = 0xFE020000, LENGTH = 64K
    MBOX (rw)  : ORIGIN = 0xFE030000, LENGTH = 4K
}

CETUS_STACK_BYTES = 4K;

SECTIONS
{
    .text : {
        KEEP(*(.text.entry))
        *(.text .text.*)
    } > SRAM

    .rodata : ALIGN(8) {
        *(.rodata .rodata.*)
    } > SRAM

    .data : ALIGN(8) {
        *(.data .data.*)
    } > SRAM

    .bss (NOLOAD) : ALIGN(16) {
        __cetus_bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        __cetus_bss_end = .;
    } > SRAM

    .stack (NOLOAD) : ALIGN(16) {
        . += CETUS_STACK_BYTES;
        __cetus_stack_top = .;
    } > SRAM

    .cetus_mbox (NOLOAD) : ALIGN(64) {
        KEEP(*(.cetus_mbox))
    } > MBOX

    /DISCARD/ : {
        *(.comment)
        *(.note.*)
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.ARM.attributes)
    }
}
