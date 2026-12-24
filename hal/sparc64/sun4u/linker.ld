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
    /* QEMU sun4u loads the ELF at its physical address; OpenBIOS maps it at VA 0x40000000 + 0x4000 too. */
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
    /* start.S locks a 4 MiB ITLB and DTLB entry per 4 MiB of image. Of the 64 entries of each UltraSPARC IIi TLB,
       OpenBIOS keeps up to 8 locked (5 seen) and 16 stay for the 8 KiB working set (kMinUnlocked in hal.cc). */
    ASSERT((ALIGN(_kernel_end, 0x400000) - _kernel_start) / 0x400000 <= 64 - 8 - 16,
           "Kernel image needs more locked 4 MiB TLB entries than the UltraSPARC IIi has")
    /* The image runs at its identity address, below the user window (kUserVirtBase in hal.cc). */
    ASSERT(_kernel_end <= 0x10000000, "Kernel image reaches the user window at 0x10000000")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
