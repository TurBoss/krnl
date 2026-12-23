/* Position-independent (PIE) i860 user-space ELF linker script: as user_pie.ld, with the headers in the first segment */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_start)

SECTIONS
{
    . = SIZEOF_HEADERS;

    .text : ALIGN(4096) {
        *(.text.user_entry)
        *(.text .text.*)
    }

    . = ALIGN(4096);
    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.*)
    }
    .rela.dyn : { *(.rela.dyn) }
    .rel.dyn  : { *(.rel.dyn) }

    . = ALIGN(4096);
    .dynamic : ALIGN(4096) {
        *(.dynamic)
    }

    .data.rel.ro : {
        *(.data.rel.ro .data.rel.ro.*)
        . = ALIGN(8);
        PROVIDE(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
        KEEP(*(.init_array .ctors))
        PROVIDE(__init_array_end = .);
        PROVIDE(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*)))
        KEEP(*(.fini_array .dtors))
        PROVIDE(__fini_array_end = .);
    }

    .got : {
        *(.got .got.*)
    }

    .data : {
        *(.data .data.* .sdata .sdata.*)
    }

    .bss : {
        *(.bss .bss.* .sbss .sbss.* COMMON)
    }
    PROVIDE(__user_image_end = .);

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
