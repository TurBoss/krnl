/* 64-bit static user-space ELF linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_start)

SECTIONS
{
    . = 0x0000001000000000;

    .text : ALIGN(4096) {
        *(.text.user_entry)
        *(.text .text.*)
    }

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.* .lrodata .lrodata.*)
    }

    . = ALIGN(4096);
    .data : ALIGN(4096) {
        *(.got .got.*)
        *(.data .data.* .sdata .sdata.* .ldata .ldata.*)
    }

    .bss : ALIGN(4096) {
        *(.bss .bss.* .sbss .sbss.* .lbss .lbss.* COMMON)
    }
    PROVIDE(__user_image_end = .);

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
        *(.MIPS.abiflags)
        *(.MIPS.options)
        *(.reginfo)
        *(.pdr)
    }
}
