/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Linker map for Mira (CXD90057) LZMA1 self-extracting wrapper at 0xFE020000.
 * Fits well within 32 KiB (0xFE020000..0xFE027FFF) and unpacks payload to 0xFE028000.
 */

ENTRY(_start)

MEMORY
{
    ESRAM (rwx) : ORIGIN = 0xFE020000, LENGTH = 32K
}

SECTIONS
{
    .text : {
        KEEP(*(.text.entry))
        *(.text .text.*)
    } > ESRAM

    .rodata : ALIGN(4) {
        *(.rodata .rodata.*)
    } > ESRAM

    /DISCARD/ : {
        *(.comment)
        *(.note.*)
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.ARM.attributes)
    }
}
