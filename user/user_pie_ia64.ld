/* Position-independent (PIE) IA-64 user-space ELF linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_ia64_start)

SECTIONS
{
    . = SIZEOF_HEADERS;

    .text : ALIGN(4096) {
        KEEP(*(.text.ia64_crt0))
        *(.text.user_entry)
        *(.text .text.* .gnu.linkonce.t.*)
    }

    . = ALIGN(4096);
    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.* .lrodata .lrodata.*)
    }
    .rela.dyn : { *(.rela.dyn .rela.got .rela.IA_64.pltoff) }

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

    .data : ALIGN(16) {
        *(.data .data.* .ldata .ldata.*)
        . = ALIGN(16);
        *(.opd)
    }

    .got : ALIGN(16) {
        *(.got .got.* .IA_64.pltoff .IA_64.pltoff.*)
    }

    .sdata : ALIGN(16) {
        *(.sdata .sdata.*)
    }

    .bss : ALIGN(16) {
        *(.sbss .sbss.*)
        *(.bss .bss.* .lbss .lbss.* COMMON)
    }
    PROVIDE(__user_image_end = .);

    /DISCARD/ : {
        *(.IA_64.unwind*)
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
