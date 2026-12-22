/* HP PA-RISC B160L (32-bit PA 1.1) kernel linker script (SeaBIOS-hppa -kernel ELF at 1 MiB) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_start)

SECTIONS
{
    . = 0x00100000;

    .text : ALIGN(4096) {
        *(.text.boot)
        *(.text.iva)
        *(.text .text.*)
    }

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.*)
    }

    .data : ALIGN(4096) {
        PROVIDE($global$ = . + 0x8000);
        *(.data .data.* .sdata .sdata.*)
    }

    .bss : ALIGN(4096) {
        _bss_start = .;
        *(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(64);
        _stack_base = .;
        . += 0x10000; /* 64 KiB kernel boot stack (PA-RISC grows upward) */
        _stack_top = .;
        . = ALIGN(64);
        _trap_stack_base = .;
        . += 0x10000; /* 64 KiB kernel trap stack (PA-RISC grows upward) */
        _trap_stack_top = .;
        _bss_end = .;
    }

    . = ALIGN(4096);
    _kernel_end = .;

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
        *(.PARISC.unwind)
    }
}
