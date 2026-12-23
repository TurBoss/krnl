/* x86_64 Linux bzImage 32-bit -> 64-bit long-mode trampoline */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text, "ax"
.code32

.global bzimage_entry_32
.extern bzimage_main
.extern g_bz_meta

/*
 * Entered by Linux bzImage bootloader (PXELINUX, SYSLINUX, iPXE, GRUB, QEMU -kernel)
 * in 32-bit flat protected mode with paging disabled, IF=0, and %esi = boot_params.
 * The image can be loaded at any address below 4 GiB.
 */
bzimage_entry_32:
    cli
    cld

    /* No protocol provides a stack: borrow one word of low RAM to read %eip. */
    movl 0xffc, %edi
    movl $0x1000, %esp
    call .Lbase
.Lbase:
    popl %ebp
    movl %edi, 0xffc
    subl $.Lbase, %ebp                  /* load offset, 0 if krnl's kexec already relocated the image */

    movl %eax, bz_saved_eax(%ebp)       /* multiboot magic (0x2BADB002 if from bzimage_setup.S) */
    movl %ebx, bz_saved_ebx(%ebp)       /* multiboot info pa */
    movl %esi, bz_saved_esi(%ebp)       /* Linux boot_params pa */
    testl %ebp, %ebp
    jz .Lrelocated

    /* Apply the PE base relocations. All addresses are below 4 GiB, so the low words suffice. */
    leal __ImageBase(%ebp), %ebx
    movl 0x94(%ebx), %esi               /* manifest: table offset and size */
    addl %ebx, %esi
    movl 0x98(%ebx), %edi
    addl %esi, %edi
.Lreloc_block:
    cmpl %edi, %esi
    jae .Lrelocated
    movl (%esi), %edx
    addl %ebx, %edx                     /* page */
    movl 4(%esi), %ecx
    addl %esi, %ecx                     /* end of block */
    addl $8, %esi
.Lreloc_item:
    cmpl %ecx, %esi
    jae .Lreloc_block
    movzwl (%esi), %eax
    addl $2, %esi
    testl $0xf000, %eax                 /* type 0 pads the block */
    jz .Lreloc_item
    andl $0x0fff, %eax
    addl %ebp, (%edx, %eax)
    jmp .Lreloc_item
.Lrelocated:

    /* The packager wrote the addresses in g_bz_meta[1..3] without fixups. */
    leal g_bz_meta, %ebx
    addl %ebp, 8(%ebx)
    addl %ebp, 16(%ebx)
    addl %ebp, 24(%ebx)

    /* Zero .bss range in g_bz_meta[1..2] (bss_start..bss_end) */
    movl 8(%ebx), %edi                  /* bss_start */
    movl 16(%ebx), %ecx                 /* bss_end */
    cmpl %edi, %ecx
    jbe .Lbss_done
    subl %edi, %ecx
    shrl $2, %ecx
    xorl %eax, %eax
    rep stosl
.Lbss_done:

    /* Build temporary 4-level identity page tables for 0..4 GiB (2 MiB pages) */
    leal bz_pml4, %edi
    leal bz_pdpt, %eax
    orl  $0x03, %eax                    /* Present | Write */
    movl %eax, (%edi)
    movl $0, 4(%edi)

    leal bz_pdpt, %edi
    leal bz_pd, %eax
    orl  $0x03, %eax
    movl $4, %ecx
.Lfill_pdpt:
    movl %eax, (%edi)
    movl $0, 4(%edi)
    addl $0x1000, %eax
    addl $8, %edi
    decl %ecx
    jnz .Lfill_pdpt

    leal bz_pd, %edi
    xorl %edx, %edx                     /* high 32 bits of phys addr */
    movl $0x00000083, %eax              /* Present | Write | PS (2 MiB) */
    movl $2048, %ecx                    /* 2048 * 2 MiB = 4 GiB */
.Lfill_pd:
    movl %eax, (%edi)
    movl %edx, 4(%edi)
    addl $0x00200000, %eax
    adcl $0, %edx
    addl $8, %edi
    decl %ecx
    jnz .Lfill_pd

    /* Load minimal 64-bit GDT */
    lgdt bz_gdt_desc

    /* Enable PAE (CR4.PAE = bit 5) */
    movl %cr4, %eax
    orl  $0x20, %eax
    movl %eax, %cr4

    /* Load PML4 into CR3 */
    leal bz_pml4, %eax
    movl %eax, %cr3

    /* Enable Long Mode (IA32_EFER.LME = bit 8) */
    movl $0xC0000080, %ecx
    rdmsr
    orl  $0x00000100, %eax
    wrmsr

    /* Enable Paging + Protected Mode (CR0.PG | CR0.PE) */
    movl %cr0, %eax
    orl  $0x80000001, %eax
    movl %eax, %cr0

    /* Far jump into 64-bit code segment (selector 0x08) */
    ljmp $0x08, $bz_entry_64

.code64
bz_entry_64:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    lea bz_stack_top(%rip), %rsp
    andq $-16, %rsp
    subq $32, %rsp                      /* MS x64 ABI 32-byte home space */

    movl bz_saved_eax(%rip), %ecx       /* arg0 (%rcx) = eax (multiboot magic) */
    movl bz_saved_ebx(%rip), %edx       /* arg1 (%rdx) = ebx (multiboot info pa) */
    movl bz_saved_esi(%rip), %r8d       /* arg2 (%r8)  = esi (Linux boot_params pa) */
    call bzimage_main

.Lhalt64:
    cli
    hlt
    jmp .Lhalt64

.section .rodata, "a"
.align 8
bz_gdt:
    .quad 0x0000000000000000            /* 0x00: null */
    .quad 0x00AF9A000000FFFF            /* 0x08: 64-bit kernel code */
    .quad 0x00CF92000000FFFF            /* 0x10: 64-bit kernel data */
bz_gdt_end:

bz_gdt_desc:
    .word bz_gdt_end - bz_gdt - 1
    .long bz_gdt

.section .data, "aw"
.align 4
bz_saved_eax: .long 0
bz_saved_ebx: .long 0
bz_saved_esi: .long 0

.section .bss, "aw"
.align 4096
bz_pml4:
    .space 4096
bz_pdpt:
    .space 4096
bz_pd:
    .space 4096 * 4
.align 16
bz_stack:
    .space 16384
bz_stack_top:
