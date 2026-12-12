/* AArch64 QEMU virt kernel linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

OUTPUT_ARCH(aarch64)
ENTRY(_start)

SECTIONS
{
    /* Supervisor kernel + HAL + embedded boot modules [0x40200000, 0x40600000) */
    . = 0x40200000;
    _kernel_start = .;

    .text : ALIGN(4096) {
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
    . += 32768; /* 32 KiB EL1 boot stack */
    _stack_top = .;

    . = ALIGN(16);
    _secondary_stack_bottom = .;
    . += 16384; /* 16 KiB EL1 secondary CPU stack */
    _secondary_stack_top = .;

    . = ALIGN(4096);
    _kernel_end = .;
    ASSERT(_kernel_end <= 0x40A00000, "Kernel image exceeds 8 MiB reserved region")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
