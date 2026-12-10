OUTPUT_ARCH(aarch64)
ENTRY(_start)

SECTIONS
{
    /* Supervisor kernel + HAL in 2 MiB region [0x40200000, 0x40400000) (EL1 only) */
    . = 0x40200000;
    _kernel_start = .;

    .text : ALIGN(4096) {
        *(.text.boot)
        *hal/*.o(.text .text.*)
        *libukernel.a:*(.text .text.*)
    }

    .rodata : ALIGN(4096) {
        *hal/*.o(.rodata .rodata.*)
        *libukernel.a:*(.rodata .rodata.*)
    }

    .data : ALIGN(4096) {
        *hal/*.o(.data .data.*)
        *libukernel.a:*(.data .data.*)
    }

    .bss : ALIGN(4096) {
        _bss_start = .;
        *hal/*.o(.bss .bss.* COMMON)
        *libukernel.a:*(.bss .bss.* COMMON)
        . = ALIGN(16);
        _bss_end = .;
    }

    . = ALIGN(16);
    _stack_bottom = .;
    . += 32768; /* 32 KiB EL1 kernel stack */
    _stack_top = .;

    _kernel_end = .;
    ASSERT(_kernel_end <= 0x40400000, "Kernel image exceeds 2 MiB region")

    /* Isolated initial user process in 2 MiB region [0x40400000, 0x40600000) (EL0) */
    . = 0x40400000;
    _user_start = .;

    .user.text : ALIGN(4096) {
        *user/*.o(.text.user_entry)
        *user/*.o(.text .text.*)
    }

    .user.rodata : ALIGN(4096) {
        *user/*.o(.rodata .rodata.*)
    }

    .user.data : ALIGN(4096) {
        *user/*.o(.data .data.*)
    }

    .user.bss : ALIGN(4096) {
        _user_bss_start = .;
        *user/*.o(.bss .bss.* COMMON)
        . = ALIGN(16);
        _user_bss_end = .;
    }

    . = ALIGN(16);
    _user_stack_bottom = .;
    . += 16384; /* 16 KiB EL0 user stack */
    _user_stack_top = .;

    _user_region_end = 0x40600000;
    ASSERT(_user_stack_top <= _user_region_end, "User image exceeds 2 MiB region")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
