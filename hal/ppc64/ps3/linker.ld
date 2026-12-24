/* PlayStation 3 (Cell PPE under LV1) kernel linker script */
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
    /* Linked at real address 0 of the RMA; start.S moves the image there from where kexec put it. */
    . = 0;
    _kernel_start = .;

    .text : AT(0) {
        KEEP(*(.text.boot))
        *(.text .text.*)
    } :kernel

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .sdata2 .sdata2.*)
    } :kernel

    .data : ALIGN(4096) {
        *(.data .data.* .sdata .sdata.* .toc .toc.* .got .got.*)
    } :kernel

    . = ALIGN(8);
    _load_end = .;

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
    /* The kernel runs in real mode and reaches only the RMA (128 MiB on retail units) */
    ASSERT(_kernel_end <= 0x04000000, "Kernel image exceeds 64 MiB")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
