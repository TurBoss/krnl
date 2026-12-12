/* SPARC64 Sun4u kernel linker script */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

OUTPUT_ARCH(sparc:v9)
ENTRY(_start)

PHDRS
{
    kernel PT_LOAD FLAGS(7); /* R | W | X */
}

SECTIONS
{
    /* QEMU sun4u OpenBIOS loads ELF64 kernels at physical 0x00400000 (4 MiB). */
    . = 0x00400000;
    _kernel_start = .;

    .text : {
        *(.text.boot)
        . = ALIGN(32768);
        *(.text.traptable)
        *(.text .text.*)
    } :kernel

    .rodata : ALIGN(8192) {
        *(.rodata .rodata.*)
    } :kernel

    .data : ALIGN(8192) {
        *(.data .data.*)
    } :kernel

    .bss : ALIGN(8192) {
        _bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(16);
        _bss_end = .;
    } :kernel

    . = ALIGN(16);
    _stack_bottom = .;
    . += 32768; /* 32 KiB kernel boot stack */
    _stack_top = .;

    . = ALIGN(16);
    _trap_stack_bottom = .;
    . += 32768; /* 32 KiB kernel trap stack */
    _trap_stack_top = .;

    . = ALIGN(8192);
    _kernel_end = .;
    ASSERT(_kernel_end <= 0x02000000, "Kernel image exceeds 32 MiB region")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
