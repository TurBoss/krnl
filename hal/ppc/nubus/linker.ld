/* NuBus Power Macintosh (PDM 601 / Performa 603 / M2 603e) kernel linker script */
/* Loaded at physical 0x00200000 (above 0x00100000 PDM on-board VRAM), runs at 0xC0200000 */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

OUTPUT_ARCH(powerpc:common)
ENTRY(_start_phys)

PHDRS
{
    kernel PT_LOAD FLAGS(7); /* R | W | X */
}

SECTIONS
{
    . = 0xC0200000;
    _kernel_start = .;
    _start_phys = _start - 0xC0000000;

    .text : AT(0x00200000) {
        *(.text.boot)
        *(.text .text.*)
    } :kernel

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .sdata2 .sdata2.*)
    } :kernel

    .data : ALIGN(4096) {
        *(.data .data.* .sdata .sdata.*)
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

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
