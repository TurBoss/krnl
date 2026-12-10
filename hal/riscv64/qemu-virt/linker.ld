OUTPUT_ARCH(riscv)
ENTRY(_start)

SECTIONS
{
    /* Supervisor kernel + HAL in 2 MiB region [0x80200000, 0x80400000) (U=0) */
    . = 0x80200000;
    _kernel_start = .;

    .text : ALIGN(4096) {
        *(.text.boot)
        *hal/*.o(.text .text.*)
        *libukernel.a:*(.text .text.*)
    }

    .rodata : ALIGN(4096) {
        *hal/*.o(.rodata .rodata.* .srodata .srodata.*)
        *libukernel.a:*(.rodata .rodata.* .srodata .srodata.*)
    }

    .data : ALIGN(4096) {
        *hal/*.o(.data .data.* .sdata .sdata.*)
        *libukernel.a:*(.data .data.* .sdata .sdata.*)
    }

    .bss : ALIGN(4096) {
        _bss_start = .;
        *hal/*.o(.sbss .sbss.* .bss .bss.* COMMON)
        *libukernel.a:*(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(16);
        _bss_end = .;
    }

    . = ALIGN(16);
    _stack_bottom = .;
    . += 32768; /* 32 KiB kernel boot stack */
    _stack_top = .;

    . = ALIGN(16);
    _trap_stack_bottom = .;
    . += 16384; /* 16 KiB kernel trap stack for U-mode traps */
    _trap_stack_top = .;

    . = ALIGN(16);
    _secondary_stack_bottom = .;
    . += 16384; /* 16 KiB secondary hart kernel stack */
    _secondary_stack_top = .;

    _kernel_end = .;
    ASSERT(_kernel_end <= 0x80400000, "Kernel image exceeds 2 MiB region")

    /* Isolated initial user process in 2 MiB region [0x80400000, 0x80600000) (U=1) */
    . = 0x80400000;
    _user_start = .;

    .user.text : ALIGN(4096) {
        *user/*.o(.text.user_entry)
        *user/*.o(.text .text.*)
    }

    .user.rodata : ALIGN(4096) {
        *user/*.o(.rodata .rodata.* .srodata .srodata.*)
    }

    .user.data : ALIGN(4096) {
        *user/*.o(.data .data.* .sdata .sdata.*)
    }

    .user.bss : ALIGN(4096) {
        _user_bss_start = .;
        *user/*.o(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(16);
        _user_bss_end = .;
    }

    . = ALIGN(16);
    _user_stack_bottom = .;
    . += 16384; /* 16 KiB user stack */
    _user_stack_top = .;

    _user_region_end = 0x80600000;
    ASSERT(_user_stack_top <= _user_region_end, "User image exceeds 2 MiB region")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
