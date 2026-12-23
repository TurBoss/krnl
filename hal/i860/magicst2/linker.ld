/* Samsung MAGIC Station II (i860) kernel linker script: DRAM is identity mapped below 4 GiB */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

OUTPUT_FORMAT("elf32-i860-little")
OUTPUT_ARCH(i860)
ENTRY(_start)

SECTIONS
{
    . = KRNL_BASE;
    _kernel_start = .;

    .text : {
        KEEP(*(.text.start))
        *(.text .text.*)
    }

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.*)
    }

    .data : ALIGN(4096) {
        *(.data .data.*)
        *(.got .got.*)
    }
    _image_end = .;

    .bss : ALIGN(4096) {
        /* the data cache flush fills the cache with this page, nothing else may use it */
        i860_flush_area = .;
        . += 4096;
        _bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        _bss_end = .;

        . = ALIGN(4096);
        _stack_bottom = .;
        . += 65536;
        _stack_top = .;

        . = ALIGN(4096);
        _trap_stack_bottom = .;
        . += 65536;
        _trap_stack_top = .;
    }

    . = ALIGN(4096);
    _kernel_end = .;

    /DISCARD/ : {
        *(.comment)
        *(.note.*)
        *(.eh_frame*)
    }
}
