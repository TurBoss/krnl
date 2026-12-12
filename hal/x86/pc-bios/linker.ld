/* x86 32-bit PC BIOS Multiboot kernel linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

OUTPUT_ARCH(i386)
ENTRY(_start)

SECTIONS
{
    /* Supervisor kernel + HAL + embedded boot modules [0x00100000, 0x00800000) */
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

    . = ALIGN(16);
    _trap_stack_bottom = .;
    . += 16384; /* 16 KiB Ring-0 trap stack (TSS.esp0) */
    _trap_stack_top = .;

    . = ALIGN(4096);
    _kernel_end = .;
    ASSERT(_kernel_end <= 0x00800000, "Kernel image exceeds 8 MiB reserved region")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
