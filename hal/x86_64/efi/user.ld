OUTPUT_ARCH(i386:x86-64)
ENTRY(user_main)

SECTIONS
{
    /* Isolated user virtual address space (PML4[1] = 512 GiB) */
    . = 0x0000008000000000;

    .text : {
        *(.text.user_entry)
        *(.text .text.*)
    }

    .rodata : ALIGN(16) {
        *(.rodata .rodata.* .lrodata .lrodata.*)
    }

    .data : ALIGN(16) {
        *(.data .data.* .ldata .ldata.*)
    }

    .bss : ALIGN(16) {
        *(.bss .bss.* .lbss .lbss.* COMMON)
    }

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
