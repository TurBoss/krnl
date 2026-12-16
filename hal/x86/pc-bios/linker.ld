/* x86 32-bit PC BIOS Multiboot kernel linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

OUTPUT_ARCH(i386)
ENTRY(_start)

SECTIONS
{
    /* Supervisor kernel + HAL + embedded boot modules from 0x00100000, in the 256 MiB identity window */
    . = 0x00100000;
    _kernel_start = .;

    .text : ALIGN(4096) {
        KEEP(*(.multiboot))
        *(.text.boot)
        *(.text .text.*)
    }

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.*)
    }

    .data : ALIGN(4096) {
        *(.data .data.*)
    }

    .bss : ALIGN(4096) {
        _bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(16);
        _bss_end = .;
    }

    . = ALIGN(16);
    _stack_bottom = .;
    . += 32768; /* 32 KiB kernel boot stack */
    _stack_top = .;

    . = ALIGN(4096);
    _kernel_end = .;
    ASSERT(_kernel_end <= 0x08000000, "Kernel image exceeds half of the 256 MiB identity window")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
