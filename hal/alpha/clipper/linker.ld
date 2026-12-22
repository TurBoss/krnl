/* DEC Alpha Clipper (QEMU -M clipper) kernel linker script (8 KiB pages, KSEG) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_start)

SECTIONS
{
    /* Standard Linux/Alpha KSEG kernel load address for QEMU palcode-clipper. */
    . = 0xFFFFFC0000310000;
    _kernel_start = .;

    .text : ALIGN(8192) {
        KEEP(*(.text.boot))
        *(.text .text.*)
    }

    .rodata : ALIGN(8192) {
        *(.rodata .rodata.* .srodata .srodata.* .lrodata .lrodata.*)
        . = ALIGN(8);
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
        KEEP(*(.init_array .ctors))
        PROVIDE_HIDDEN(__init_array_end = .);
    }

    .data : ALIGN(8192) {
        *(.data .data.* .ldata .ldata.*)
    }

    .got : ALIGN(16) {
        PROVIDE(__gp = . + 0x8000);
        *(.got .got.*)
    }

    .sdata : ALIGN(16) {
        *(.sdata .sdata.*)
    }

    . = ALIGN(8192);
    _bss_start = .;
    .bss (NOLOAD) : {
        *(.sbss .sbss.*)
        *(.bss .bss.* .lbss .lbss.* COMMON)
        . = ALIGN(8192);
        _stack_bottom = .;
        . += 65536;
        _stack_top = .;
    }
    . = ALIGN(8192);
    _bss_end = .;
    _kernel_end = .;

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
