/* PowerPC 64-bit Book-E (e5500 / e6500, ppce500) kernel linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

OUTPUT_ARCH(powerpc:common64)
ENTRY(_start)

PHDRS
{
    kernel PT_LOAD FLAGS(7); /* R | W | X */
}

SECTIONS
{
    /* Load at 1 MiB, well inside QEMU ppce500 / U-Boot 64 MiB Initial Mapped Area. */
    . = 0x00100000;
    _kernel_start = .;

    .text : {
        *(.text.boot)
        . = ALIGN(65536);
        *(.text.vectors)
        *(.text .text.*)
    } :kernel

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .sdata2 .sdata2.*)
    } :kernel

    .data : ALIGN(4096) {
        *(.data .data.* .sdata .sdata.* .toc .toc.* .got .got.*)
    } :kernel

    .bss : ALIGN(4096) {
        _bss_start = .;
        *(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(16);
        _bss_end = .;
    } :kernel

    . = ALIGN(16);
    _stack_bottom = .;
    . += 32768; /* 32 KiB kernel boot stack */
    _stack_top = .;

    . = ALIGN(16);
    _trap_stack_bottom = .;
    . += 16384; /* 16 KiB kernel trap stack */
    _trap_stack_top = .;

    . = ALIGN(4096);
    _kernel_end = .;
    ASSERT(_kernel_end <= 0x04000000, "Kernel image exceeds 64 MiB IMA")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
