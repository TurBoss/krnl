/* DEC Alpha 64-bit static user-space ELF linker script (8 KiB pages) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_start)

SECTIONS
{
    . = 0x0000001000000000;

    .text : ALIGN(8192) {
        *(.text.user_entry)
        *(.text .text.* .ltext .ltext.*)
    }

    .rodata : ALIGN(8192) {
        *(.rodata .rodata.* .srodata .srodata.* .lrodata .lrodata.*)
    }

    . = ALIGN(8192);
    .data : ALIGN(8192) {
        . = ALIGN(8);
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
        KEEP(*(.init_array .ctors))
        PROVIDE_HIDDEN(__init_array_end = .);
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*)))
        KEEP(*(.fini_array .dtors))
        PROVIDE_HIDDEN(__fini_array_end = .);
        *(.data .data.* .ldata .ldata.*)
    }

    .got : ALIGN(16) {
        PROVIDE(__gp = . + 0x8000);
        *(.got .got.*)
    }
    .sdata : ALIGN(16) {
        *(.sdata .sdata.*)
    }

    /* libc relies on both parts being aligned to 64 bytes */
    .tdata : ALIGN(64) {
        PROVIDE_HIDDEN(__tdata_start = .);
        *(.tdata .tdata.*)
        PROVIDE_HIDDEN(__tdata_end = .);
    }
    .tbss : ALIGN(64) {
        *(.tbss .tbss.* .tcommon)
        PROVIDE_HIDDEN(__tbss_end = .);
    }
    ASSERT(MAX(ALIGNOF(.tdata), ALIGNOF(.tbss)) <= 64, "thread-local variables are aligned to at most 64 bytes")

    .bss : ALIGN(8192) {
        *(.sbss .sbss.*)
        *(.bss .bss.* .lbss .lbss.* COMMON)
    }
    PROVIDE(__user_image_end = .);

    .krnl.modinfo : ALIGN(1) {
        KEEP(*(.krnl.modinfo))
    }

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
