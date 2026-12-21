/* 64-bit IA-64 static user-space ELF linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_ia64_start)

SECTIONS
{
    . = 0x0000001000000000;

    .text : ALIGN(4096) {
        KEEP(*(.text.ia64_crt0))
        *(.text.user_entry)
        *(.text .text.* .gnu.linkonce.t.*)
    }

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.* .lrodata .lrodata.* .gnu.linkonce.r.*)
        . = ALIGN(8);
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
        KEEP(*(.init_array .ctors))
        PROVIDE_HIDDEN(__init_array_end = .);
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*)))
        KEEP(*(.fini_array .dtors))
        PROVIDE_HIDDEN(__fini_array_end = .);
    }

    . = ALIGN(4096);
    .data : ALIGN(4096) {
        *(.data .data.* .ldata .ldata.* .gnu.linkonce.d.*)
        . = ALIGN(16);
        *(.opd)
    }

    .got : ALIGN(16) {
        *(.got .got.* .IA_64.pltoff .IA_64.pltoff.*)
    }

    .sdata : ALIGN(16) {
        *(.sdata .sdata.* .gnu.linkonce.s.*)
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

    .bss : ALIGN(4096) {
        *(.sbss .sbss.* .gnu.linkonce.sb.*)
        *(.bss .bss.* .lbss .lbss.* .gnu.linkonce.b.* COMMON)
    }
    PROVIDE(__user_image_end = .);

    .krnl.modinfo : ALIGN(1) {
        KEEP(*(.krnl.modinfo))
    }

    /DISCARD/ : {
        *(.IA_64.unwind*)
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
