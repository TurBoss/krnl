/* MIPS32 KSEG0 kernel linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_start)

SECTIONS {
    . = KRNL_BASE;
    _kernel_start = .;

    .text : {
        *(.text.boot)
        *(.text*)
    }

    .rodata : ALIGN(16) {
        *(.rodata*)
    }

    .data : ALIGN(16) {
        *(.data*)
    }

    .bss : ALIGN(16) {
        _bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(16);
        _bss_end = .;
    }

    . = ALIGN(4096);
    _boot_stack_bottom = .;
    . += 32768;
    _boot_stack_top = .;

    . = ALIGN(4096);
    _trap_stack_bottom = .;
    . += 32768;
    _trap_stack_top = .;

    . = ALIGN(4096);
    _kernel_end = .;

    /DISCARD/ : {
        *(.MIPS.abiflags)
        *(.MIPS.options)
        *(.reginfo)
        *(.pdr)
        *(.comment)
        *(.eh_frame*)
        *(.note*)
    }
}
