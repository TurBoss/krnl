/* MIPS64 SGI Octane (IP30) XKPHYS kernel linker script (phys RAM starts at 0x20000000) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

ENTRY(_start)

SECTIONS {
    /* SGI Octane (IP30) XKPHYS cached load address (phys 0x20100000, above ARCS SPB). */
    . = 0xa800000020100000;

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
