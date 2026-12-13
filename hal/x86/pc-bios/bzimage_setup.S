/* x86 32-bit Linux bzImage (Boot Protocol 2.06) real-mode setup stub */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Wraps the Multiboot 1 krnl.elf binary (loaded at 0x00100000) in a standard
 * Linux x86 bzImage header so PXELINUX, SYSLINUX, iPXE, GRUB, and QEMU can
 * boot it directly with `KERNEL krnl.bzImage`.
 *
 * When entered in 16-bit real mode at cs:0 (= file offset 0x200):
 *   1. Enables A20.
 *   2. Queries BIOS INT 15h E820 and builds a Multiboot 1 info + mmap table
 *      at physical 0x00005000 (cmdline at 0x00005080, mmap at 0x00005100,
 *      optional VBE mode info at 0x00005800).
 *   3. Copies Linux boot_params cmd_line_ptr (if present) and, if "vbe=1"
 *      is in cmdline, sets VBE 1024x768x32 linear framebuffer mode (0x4118).
 *   4. Switches to 32-bit flat protected mode and jumps to code32_start
 *      (_start at 0x00100030) with eax = 0x2BADB002, ebx = 0x00005000.
 */

.section .text, "ax"
.code16

bootsect_base:
    .org 0x01F1
hdr_setup_sects:
    .byte 2                     /* 2 setup sectors (1024 B) after 512 B bootsect */
hdr_root_flags:
    .word 0
hdr_syssize:
    .long 0                     /* patched by Makefile: (len(krnl.bin) + 15) >> 4 */
hdr_ram_size:
    .word 0
hdr_vid_mode:
    .word 0xFFFF                /* normal VGA */
hdr_root_dev:
    .word 0
hdr_boot_flag:
    .word 0xAA55

/* Offset 0x0200: Linux setup header & 16-bit real-mode entry (cs:0) */
setup_base:
    .byte 0xEB                  /* jmp short setup_start */
    .byte (setup_start - setup_base - 2)
hdr_magic:
    .ascii "HdrS"               /* 0x202 */
hdr_version:
    .word 0x0206                /* 0x206: Boot protocol 2.06 */
hdr_realmode_swtch:
    .long 0                     /* 0x208 */
hdr_start_sys_seg:
    .word 0x1000                /* 0x20C */
hdr_kernel_version:
    .word (krnl_ver_str - setup_base) /* 0x20E */
hdr_type_of_loader:
    .byte 0                     /* 0x210 */
hdr_loadflags:
    .byte 0x01                  /* 0x211: LOADED_HIGH (0x00100000) */
hdr_setup_move_size:
    .word 0x8000                /* 0x212 */
hdr_code32_start:
    .long 0x00100030            /* 0x214: patched from krnl.elf e_entry */
hdr_ramdisk_image:
    .long 0                     /* 0x218 */
hdr_ramdisk_size:
    .long 0                     /* 0x21C */
hdr_bootsect_kludge:
    .long 0                     /* 0x220 */
hdr_heap_end_ptr:
    .word 0                     /* 0x224 */
hdr_ext_loader_ver:
    .byte 0                     /* 0x226 */
hdr_ext_loader_type:
    .byte 0                     /* 0x227 */
hdr_cmd_line_ptr:
    .long 0                     /* 0x228 */
hdr_initrd_addr_max:
    .long 0x37FFFFFF            /* 0x22C */
hdr_kernel_alignment:
    .long 0x00100000            /* 0x230 */
hdr_relocatable_kernel:
    .byte 0                     /* 0x234 */
hdr_min_alignment:
    .byte 0                     /* 0x235 */
hdr_xloadflags:
    .word 0                     /* 0x236 */
hdr_cmdline_size:
    .long 255                   /* 0x238 */
hdr_hardware_subarch:
    .long 0                     /* 0x23C */
hdr_hardware_subarch_data:
    .quad 0                     /* 0x240 */

setup_start:
    cli
    cld
    movw %cs, %ax
    movw %ax, %ds
    xorw %ax, %ax
    movw %ax, %ss
    movw $0x7C00, %sp

    /* Enable fast A20 gate (port 0x92) */
    inb $0x92, %al
    orb $0x02, %al
    andb $0xFE, %al
    outb %al, $0x92

    /* Zero 256 bytes for synthetic Multiboot 1 info at physical 0x00005000 */
    movw $0x0500, %ax
    movw %ax, %es
    xorw %di, %di
    xorw %ax, %ax
    movw $128, %cx
    rep stosw

    /* Query BIOS INT 15h E820 into MultibootMmapEntry[] at physical 0x00005100 */
    movw $0x0100, %di           /* es:di = 0x0500:0x0100 = phys 0x5100 */
    xorl %ebx, %ebx             /* continuation = 0 */
    xorw %bp, %bp               /* total mmap bytes written */
e820_loop:
    cmpw $(64 * 24), %bp
    jae e820_done
    movl $20, %es:(%di)         /* MultibootMmapEntry::size = 20 */
    addw $4, %di
    movl $0x0000E820, %eax
    movl $0x534D4150, %edx      /* "SMAP" */
    movl $20, %ecx
    int $0x15
    jc e820_err
    cmpl $0x534D4150, %eax
    jne e820_err
    addw $20, %di               /* advance past 20-byte E820 payload (24 B total) */
    addw $24, %bp
    testl %ebx, %ebx
    jnz e820_loop
    jmp e820_done
e820_err:
    subw $4, %di
e820_done:
    testw %bp, %bp
    jz no_e820
    movl $(1 << 6), %es:(0x00)  /* flags: MULTIBOOT_INFO_MEM_MAP */
    movzwl %bp, %eax
    movl %eax, %es:(0x2C)       /* mmap_length */
    movl $0x00005100, %es:(0x30)/* mmap_addr */
no_e820:

    /* Forward Linux boot_params cmd_line_ptr (if in conventional RAM) to phys 0x5080 */
    movl (hdr_cmd_line_ptr - setup_base), %eax
    testl %eax, %eax
    jz vbe_done
    cmpl $0x00100000, %eax
    jae vbe_done
    movw %ax, %si
    andw $0x000F, %si
    shrl $4, %eax
    pushw %ds
    movw %ax, %ds               /* ds:si = cmd_line_ptr */
    movw $0x0080, %di           /* es:di = 0x0500:0x0080 = phys 0x5080 */
    movw $127, %cx
    cld
cmdline_copy:
    lodsb
    testb %al, %al
    jz cmdline_nul
    stosb
    loop cmdline_copy
cmdline_nul:
    xorb %al, %al
    stosb
    popw %ds                    /* restore ds = cs */
    movl $0x00005080, %es:(0x10)/* MultibootInfo::cmdline */
    orl $(1 << 2), %es:(0x00)   /* flags |= MULTIBOOT_INFO_CMDLINE */

    /* Optional BIOS VBE 1024x768x32 modeset: ONLY if "vbe=1" is in cmdline */
    movw $0x0080, %bx
vbe_scan:
    movb %es:(%bx), %al
    testb %al, %al
    jz vbe_done
    cmpl $0x3D656276, %es:(%bx) /* "vbe=" little-endian */
    jne vbe_scan_next
    cmpb $'1', %es:4(%bx)
    je vbe_modeset
vbe_scan_next:
    incw %bx
    jmp vbe_scan

vbe_modeset:
    movw $0x0800, %di           /* zero 256-byte VbeModeInfo at phys 0x5800 */
    xorw %ax, %ax
    movw $128, %cx
    rep stosw
    pushw %ds
    pushw %es
    movw $0x4F01, %ax           /* VBE Get Mode Info */
    movw $0x0118, %cx           /* 1024x768x32 */
    movw $0x0800, %di           /* es:di = 0x0500:0x0800 = phys 0x5800 */
    int $0x10
    popw %es
    popw %ds
    cmpw $0x004F, %ax
    jne vbe_done
    testb $0x80, %es:(0x0800)   /* ModeAttributes bit 7: linear framebuffer */
    jz vbe_done
    cmpb $32, %es:(0x0819)      /* BitsPerPixel == 32 */
    jne vbe_done
    pushw %ds
    pushw %es
    movw $0x4F02, %ax           /* VBE Set Mode */
    movw $0x4118, %bx           /* 0x0118 | 0x4000 (linear FB) */
    int $0x10
    popw %es
    popw %ds
    cmpw $0x004F, %ax
    jne vbe_done
    movl $0x00005800, %es:(0x4C)/* MultibootInfo::vbe_mode_info */
    orl $(1 << 11), %es:(0x00)  /* flags |= MULTIBOOT_INFO_VBE */
vbe_done:
    cli

    /* Load protected-mode entry address from header (code32_start) into esi */
    movl (hdr_code32_start - setup_base), %esi

    /* Patch GDT base and 32-bit far-jump target with runtime linear base (cs << 4) */
    xorl %eax, %eax
    movw %cs, %ax
    shll $4, %eax
    addl %eax, (gdt_desc - setup_base + 2)
    addl %eax, (pm_ljmp_off - setup_base)

    /* Load flat 32-bit GDT and enable Protected Mode (CR0.PE = 1) */
    lgdt (gdt_desc - setup_base)
    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0

    /* 32-bit far jump: 66 EA <off32> <0x0008> */
    .byte 0x66, 0xEA
pm_ljmp_off:
    .long (pm32_entry - setup_base)
    .word 0x0008

.code32
pm32_entry:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    movl $0x2BADB002, %eax      /* Multiboot 1 bootloader magic */
    movl $0x00005000, %ebx      /* Multiboot 1 info physical address */
    jmpl *%esi                  /* Jump to krnl _start */

.align 8
gdt_start:
    .quad 0x0000000000000000    /* 0x00: null */
    .quad 0x00CF9A000000FFFF    /* 0x08: 32-bit flat code (0..4 GiB) */
    .quad 0x00CF92000000FFFF    /* 0x10: 32-bit flat data (0..4 GiB) */
gdt_end:

gdt_desc:
    .word (gdt_end - gdt_start - 1)
    .long (gdt_start - setup_base)

krnl_ver_str:
    .asciz "krnl 0.16 (x86 bzImage)"

    .org 0x0600
