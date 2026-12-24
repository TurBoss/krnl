/* PowerPC 64-bit Mac99 kernel linker script */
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
    /*
     * QEMU mac99 translates ELF p_paddr via (p_paddr & 0x0fffffff) + 0x01000000.
     * Setting VMA = 0x01000000 and LMA = 0x00000000 lands the kernel at physical 0x01000000.
     */
    . = 0x01000000;
    _kernel_start = .;

    .text : AT(0x00000000) {
        *(.text.boot)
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
    /* Usable RAM starts at _kernel_end; keep at least half of the 128 MiB mac99 for it */
    ASSERT(_kernel_end <= 0x04000000, "Kernel image exceeds 48 MiB region")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
