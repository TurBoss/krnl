/* 32-bit static user-space ELF linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_start)

SECTIONS
{
    . = 0x10000000;

    .text : ALIGN(4096) {
        *(.text.user_entry)
        *(.text .text.*)
    }

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.*)
    }

    .data : ALIGN(4096) {
        *(.data .data.* .sdata .sdata.*)
    }

    .bss : ALIGN(4096) {
        *(.bss .bss.* .sbss .sbss.* COMMON)
    }
    PROVIDE(__user_image_end = .);

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
