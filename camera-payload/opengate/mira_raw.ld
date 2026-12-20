/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Linker map for unpacked Route A Open Gate payload in Mira (CXD90057) eSRAM.
 * Decompressed from 0xFE020000 SFX wrapper into 0xFE028000..0xFE03FFFF
 * (strictly disjoint from SFX wrapper 0xFE020000..0xFE027FFF and EXBL 0xFE040000).
 */

ENTRY(_start)

MEMORY
{
    ESRAM  (rwx) : ORIGIN = 0xFE028000, LENGTH = 96K
    USBDMA (rw)  : ORIGIN = 0xFE100000, LENGTH = 1M
}

R5_STACK_BYTES = 8K;

SECTIONS
{
    .text : {
        KEEP(*(.text.entry))
        *(.text .text.*)
    } > ESRAM

    .rodata : ALIGN(8) {
        *(.rodata .rodata.*)
    } > ESRAM

    .data : ALIGN(8) {
        *(.data .data.*)
    } > ESRAM

    .bss (NOLOAD) : ALIGN(16) {
        __r5_bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        __r5_bss_end = .;
    } > ESRAM

    .stack (NOLOAD) : ALIGN(16) {
        . += R5_STACK_BYTES;
        __r5_stack_top = .;
    } > ESRAM

    .dma_arena (NOLOAD) : ALIGN(64) {
        __r5_dma_start = .;
        *(.dma_arena .dma_arena.*)
        . = ALIGN(64);
        __r5_dma_end = .;
    } > USBDMA

    /DISCARD/ : {
        *(.comment)
        *(.note.*)
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.ARM.attributes)
    }
}
