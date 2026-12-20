/* ARMv6 Raspberry Pi Zero (BCM2835 / ARM1176JZF-S) entry: enable higher-half MMU, jump to 0xC0010000 */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.syntax unified
.arm
.section .text.boot, "ax"

.equ KERN_VIRT_BASE, 0xC0000000

.global _start
_start:
    cpsid if, #0x13            /* SVC mode, IRQ/FIQ masked */
    mov r9, r2                 /* save DTB physical address (if provided) */

    /* Disable MMU and caches before building page tables. */
    mrc p15, 0, r0, c1, c0, 0
    bic r0, r0, #0x00000005    /* M=0, C=0 */
    bic r0, r0, #0x00001000    /* I=0 */
    mcr p15, 0, r0, c1, c0, 0
    mov r0, #0
    mcr p15, 0, r0, c7, c5, 0  /* ICIALLU */
    mcr p15, 0, r0, c8, c7, 0  /* TLBIALL */
    mcr p15, 0, r0, c7, c10, 4 /* DSB */
    mcr p15, 0, r0, c7, c5, 4  /* ISB */

    /* Zero _boot_l1 (16 KiB) and _vec_l2 (4 KiB) at their physical addresses. */
    ldr r4, =_boot_l1
    sub r4, r4, #KERN_VIRT_BASE
    mov r5, r4
    add r6, r4, #20480         /* 16384 + 4096 */
    mov r0, #0
1:
    str r0, [r5], #4
    cmp r5, r6
    blo 1b

    /* Temporary identity map [0x00000000, 0x04000000) (64 MiB) in boot_l1[0..63]. */
    ldr r1, =0x0000040E        /* PA=0x00000000, Priv RW, C=1, B=1, Section */
    mov r2, r4
    mov r3, #64
2:
    str r1, [r2], #4
    add r1, r1, #0x00100000
    subs r3, r3, #1
    bne 2b

    /* Higher-half direct map [0xC0000000, 0xE0000000) -> [0x00000000, 0x20000000) (512 MiB RAM). */
    ldr r1, =0x0000040E
    add r2, r4, #(0xC00 * 4)
    mov r3, #512
3:
    str r1, [r2], #4
    add r1, r1, #0x00100000
    subs r3, r3, #1
    bne 3b

    /* BCM2835 peripheral MMIO [0xF0000000, 0xF1000000) -> [0x20000000, 0x21000000) (16 MiB). */
    ldr r1, =0x20000416        /* Device (B=1, XN=1, Priv RW, Section) */
    add r2, r4, #(0xF00 * 4)
    mov r3, #16
4:
    str r1, [r2], #4
    add r1, r1, #0x00100000
    subs r3, r3, #1
    bne 4b

    /* High exception vectors at 0xFFFF0000 via _vec_l2 (L1[4095], L2[0xF0]). */
    ldr r5, =_vec_l2
    sub r5, r5, #KERN_VIRT_BASE
    orr r1, r5, #0x1           /* Coarse L2 page table */
    ldr r2, =0xFFF
    str r1, [r4, r2, lsl #2]

    ldr r1, =hal_vectors
    sub r1, r1, #KERN_VIRT_BASE
    orr r1, r1, #0x1E          /* Small page, Priv RWX, C=1, B=1, Global */
    str r1, [r5, #(0xF0 * 4)]

    /* Configure TTBCR.N=2 (1 GiB TTBR0 / 3 GiB TTBR1), DACR=Client, TTBR0/TTBR1. */
    ldr r0, =0x55555555
    mcr p15, 0, r0, c3, c0, 0  /* DACR */
    mov r0, #2
    mcr p15, 0, r0, c2, c0, 2  /* TTBCR */
    mcr p15, 0, r4, c2, c0, 0  /* TTBR0 */
    mcr p15, 0, r4, c2, c0, 1  /* TTBR1 */
    mov r0, #0
    mcr p15, 0, r0, c13, c0, 1 /* CONTEXTIDR = 0 */
    mcr p15, 0, r0, c8, c7, 0  /* TLBIALL */
    mcr p15, 0, r0, c7, c10, 4 /* DSB */
    mcr p15, 0, r0, c7, c5, 4  /* ISB */

    /* Enable MMU + I/D caches + XP=1 (bit 23) + High Vectors V=1 (bit 13). */
    mrc p15, 0, r0, c1, c0, 0
    orr r0, r0, #0x00800000    /* XP = 1 */
    orr r0, r0, #0x00002000    /* V  = 1 (vectors at 0xFFFF0000) */
    orr r0, r0, #0x00001000    /* I  = 1 */
    orr r0, r0, #0x00000005    /* C  = 1, M = 1 */
    mcr p15, 0, r0, c1, c0, 0
    mov r0, #0
    mcr p15, 0, r0, c7, c5, 4  /* ISB */

    ldr pc, =.Lhigh

.Lhigh:
    /* Remove temporary identity map [0x00000000, 0x04000000) from _boot_l1. */
    ldr r4, =_boot_l1
    mov r2, r4
    mov r3, #64
    mov r0, #0
5:
    str r0, [r2], #4
    subs r3, r3, #1
    bne 5b
    mcr p15, 0, r0, c8, c7, 0  /* TLBIALL */
    mcr p15, 0, r0, c7, c10, 4 /* DSB */
    mcr p15, 0, r0, c7, c5, 4  /* ISB */

    /* Zero .bss */
    ldr r1, =_bss_start
    ldr r2, =_bss_end
    mov r0, #0
6:
    cmp r1, r2
    strlo r0, [r1], #4
    blo 6b

    /* Set per-mode scratch stacks for IRQ, ABT, UND, then return to SVC. */
    ldr r0, =hal_mode_scratch
    cps #0x12                  /* IRQ */
    mov sp, r0
    cps #0x17                  /* ABT */
    mov sp, r0
    cps #0x1B                  /* UND */
    mov sp, r0
    cps #0x13                  /* SVC */

    ldr sp, =_stack_top
    bic sp, sp, #7
    mov r0, r9                 /* arg0 = dtb_pa */
    bl hal_main

.Lhalt:
    cpsid if
    mov r0, #0
    mcr p15, 0, r0, c7, c0, 4
    b .Lhalt
