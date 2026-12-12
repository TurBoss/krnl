ENTRY(_start)

SECTIONS
{
    . = 0x10000000;

    .text : ALIGN(8192) {
        *(.text.user_entry)
        *(.text .text.*)
    }

    .rodata : ALIGN(8192) {
        *(.rodata .rodata.* .srodata .srodata.*)
    }

    .data : ALIGN(8192) {
        *(.data .data.* .sdata .sdata.*)
    }

    .bss : ALIGN(8192) {
        *(.bss .bss.* .sbss .sbss.* COMMON)
    }

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
