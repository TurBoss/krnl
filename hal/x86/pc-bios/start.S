/* x86 32-bit Multiboot entry and protected-mode setup */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .multiboot, "a"
.align 4
.long 0x1BADB002              /* Multiboot 1 magic */
.long 0x00000007              /* Flags: page align + memory map + video mode */
.long -(0x1BADB002 + 7)       /* Checksum */
.long 0                       /* header_addr (unused) */
.long 0                       /* load_addr (unused) */
.long 0                       /* load_end_addr (unused) */
.long 0                       /* bss_end_addr (unused) */
.long 0                       /* entry_addr (unused) */
.long 0                       /* mode_type: 0 = linear graphics */
.long 1024                    /* preferred width */
.long 768                     /* preferred height */
.long 32                      /* preferred bpp */

.section .text.boot, "ax"
.code32
.global _start

/*
 * Entry from Multiboot 1 loader in 32-bit Protected Mode:
 *   eax = 0x2BADB002 (Multiboot magic)
 *   ebx = physical address of multiboot_info_t
 */
_start:
    cli
    mov $_stack_top, %esp

    /* Zero kernel .bss while preserving eax and ebx */
    mov $_bss_start, %edi
    mov $_bss_end, %ecx
    sub %edi, %ecx
    push %eax
    xor %eax, %eax
    cld
    rep stosb
    pop %eax

    /* Call hal_main(multiboot_magic, multiboot_info) */
    push %ebx
    push %eax
    call hal_main

1:
    cli
    hlt
    jmp 1b
