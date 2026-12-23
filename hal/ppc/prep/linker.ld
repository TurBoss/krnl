/* PowerPC 32-bit PReP (IBM RS/6000 7020/40p, Motorola PowerStack) linker script */
/* Loaded at physical 0x01000000 (16 MiB), runs at 0x41000000 via IBAT0/DBAT0 */
/* (kPhysMapBase = 0x40000000 avoids PReP PCI I/O at 0x80000000 and PCI MEM at 0xC0000000) */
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
    . = 0x41000000;
    _kernel_start = .;
    _start_phys = _start - 0x40000000;

    .text : AT(0x01000000) {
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
