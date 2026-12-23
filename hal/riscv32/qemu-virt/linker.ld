/* RISC-V 32-bit Sv32 higher-half kernel linker script (0xC0000000 + phys - 0x80000000) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

OUTPUT_ARCH(riscv)
ENTRY(_start)

KERNEL_OFF = 0x40000000;

SECTIONS
{
    /* Low physical bootstrap at KRNL_BASE (0x80400000, MMU off) */
    . = KRNL_BASE;
    _kernel_phys_start = .;

    .boot : ALIGN(4096) {
        *(.text.boot)
        . = ALIGN(4096);
        *(.data.boot)
    }

    /* Higher-half kernel + HAL + embedded boot modules at 0xC0000000 + (phys - 0x80000000) */
    . = ALIGN(4096) + KERNEL_OFF;
    _kernel_start = .;
    _kernel_phys_offset = KERNEL_OFF;

    .text : AT(ADDR(.text) - KERNEL_OFF) ALIGN(4096) {
        *(.text .text.*)
    }

    .rodata : AT(ADDR(.rodata) - KERNEL_OFF) ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.*)
    }

    .data : AT(ADDR(.data) - KERNEL_OFF) ALIGN(4096) {
        *(.data .data.* .sdata .sdata.*)
    }

    .bss : AT(ADDR(.bss) - KERNEL_OFF) ALIGN(4096) {
        _bss_start = .;
        *(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(16);
        _bss_end = .;
    }

    . = ALIGN(16);
    _stack_bottom = .;
    . += 32768; /* 32 KiB kernel boot stack */
    _stack_top = .;

    . = ALIGN(4096);
    _kernel_end = .;

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
