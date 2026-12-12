/* RISC-V 64-bit QEMU virt kernel linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

OUTPUT_ARCH(riscv)
ENTRY(_start)

SECTIONS
{
    /* Supervisor kernel + HAL + embedded boot modules [0x80200000, 0x80600000) */
    . = 0x80200000;
    _kernel_start = .;

    .text : ALIGN(4096) {
        *(.text.boot)
        *(.text .text.*)
    }

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.*)
    }

    .data : ALIGN(4096) {
        *(.data .data.* .sdata .sdata.*)
    }

    .bss : ALIGN(4096) {
        _bss_start = .;
        *(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(16);
        _bss_end = .;
    }

    . = ALIGN(16);
    _stack_bottom = .;
    . += 32768; /* 32 KiB kernel boot stack */
    _stack_top = .;

    . = ALIGN(16);
    _trap_stack_bottom = .;
    . += 16384; /* 16 KiB kernel trap stack */
    _trap_stack_top = .;

    . = ALIGN(16);
    _secondary_stack_bottom = .;
    . += 16384; /* 16 KiB secondary hart stack */
    _secondary_stack_top = .;

    . = ALIGN(16);
    _secondary_trap_stack_bottom = .;
    . += 16384; /* 16 KiB secondary hart U-mode trap stack */
    _secondary_trap_stack_top = .;

    . = ALIGN(4096);
    _kernel_end = .;
    ASSERT(_kernel_end <= 0x80A00000, "Kernel image exceeds 8 MiB reserved region")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
