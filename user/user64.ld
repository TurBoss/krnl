ENTRY(_start)

SECTIONS
{
    . = 0x0000001000000000;

    .text : ALIGN(4096) {
        *(.text.user_entry)
        *(.text .text.*)
    }

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.* .lrodata .lrodata.*)
    }

    . = ALIGN(4096);
    .data : ALIGN(4096) {
        *(.got .got.*)
        *(.data .data.* .sdata .sdata.* .ldata .ldata.*)
    }

    .bss : ALIGN(4096) {
        *(.bss .bss.* .sbss .sbss.* .lbss .lbss.* COMMON)
    }

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
        *(.MIPS.abiflags)
        *(.MIPS.options)
        *(.reginfo)
        *(.pdr)
    }
}
