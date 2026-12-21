/* 32-bit 8 KiB-aligned static user-space ELF linker script (SPARC64/compat) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_start)

SECTIONS
{
    . = 0x10000000;

    .text : ALIGN(8192) {
        *(.text.user_entry)
        *(.text .text.*)
    }

    .rodata : ALIGN(8192) {
        *(.rodata .rodata.* .srodata .srodata.*)
        . = ALIGN(4);
        PROVIDE(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE(__init_array_end = .);
        PROVIDE(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE(__fini_array_end = .);
    }

    .data : ALIGN(8192) {
        *(.data .data.* .sdata .sdata.*)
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
        *(.bss .bss.* .sbss .sbss.* COMMON)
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
