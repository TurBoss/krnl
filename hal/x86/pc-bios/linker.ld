OUTPUT_ARCH(i386)
ENTRY(_start)

SECTIONS
{
    /* Supervisor kernel + HAL in 4 MiB PSE page 0 [0x00000000, 0x00400000) (Ring 0 only) */
    . = 0x00100000;
    _kernel_start = .;

    .text : ALIGN(4096) {
        KEEP(*(.multiboot))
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
    . += 32768; /* 32 KiB kernel boot stack */
    _stack_top = .;

    . = ALIGN(16);
    _trap_stack_bottom = .;
    . += 16384; /* 16 KiB Ring-0 trap stack (TSS.esp0) */
    _trap_stack_top = .;

    _kernel_end = .;
    ASSERT(_kernel_end <= 0x00400000, "Kernel image exceeds 4 MiB PSE page 0")

    /* Isolated initial user process in 4 MiB PSE page 1 [0x00400000, 0x00800000) (Ring 3) */
    . = 0x00400000;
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
    . += 16384; /* 16 KiB Ring-3 user stack */
    _user_stack_top = .;

    _user_region_end = 0x00800000;
    ASSERT(_user_stack_top <= _user_region_end, "User image exceeds 4 MiB PSE page 1")

    /DISCARD/ : {
        *(.eh_frame)
        *(.comment)
        *(.note.*)
    }
}
