/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Compact single-segment AArch64 Linux static ELF linker script for og_patch.
 * Keeps total ELF size <= 2048 bytes (p_offset = 0, p_vaddr = 0x400000 so
 * p_offset % 4096 == p_vaddr % 4096 for Linux binfmt_elf).
 */

ENTRY(_start)

PHDRS
{
    all PT_LOAD FILEHDR PHDRS FLAGS(7); /* PF_R | PF_W | PF_X */
}

SECTIONS
{
    . = 0x400000 + SIZEOF_HEADERS;

    .text : ALIGN(4) {
        KEEP(*(.text.entry))
        *(.text .text.*)
    } :all

    .rodata : ALIGN(4) {
        *(.rodata .rodata.*)
    } :all

    .data : ALIGN(4) {
        *(.data .data.*)
    } :all

    .bss : ALIGN(8) {
        *(.bss .bss.*)
        *(COMMON)
    } :all

    /DISCARD/ : {
        *(.comment)
        *(.note.*)
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.ARM.attributes)
    }
}
