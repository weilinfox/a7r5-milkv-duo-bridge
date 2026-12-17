/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Linker map for Sony A7R V / CXD90057 (Mira) bare-metal RAM fastboot payload.
 * Loaded at 0xFE020000 by BootROM serial-boot; USB DMA buffers reside in eSRAM
 * starting at 0xFE100000 (clear of BootROM scratch and eMMC loader regions).
 */

ENTRY(_start)

MEMORY
{
    ESRAM  (rwx) : ORIGIN = 0xFE020000, LENGTH = 64K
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
