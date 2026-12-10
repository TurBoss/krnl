.section .multiboot, "a"
.align 4
.long 0x1BADB002              /* Multiboot 1 magic */
.long 0x00000003              /* Flags: page align + memory map */
.long -(0x1BADB002 + 3)       /* Checksum */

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
