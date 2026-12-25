/* Raspberry Pi 0 to 3 in 32-bit mode (BCM2835, BCM2836, BCM2837): entry of all cores */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.syntax unified
.arm
.section .text.boot, "ax"

.equ KERN_VIRT_BASE, KRNL_KERN_VIRT_BASE
.equ MAILBOX3_CLEAR, 0x400000CC     /* of core 0, BCM2836 QA7 */

/* r0 = 1 on an ARM1176 (BCM2835), else 0 */
.macro IS_ARM1176
    mrc p15, 0, r0, c0, c0, 0       /* MIDR */
    lsl r0, r0, #16
    lsr r0, r0, #20                 /* part number */
    sub r0, r0, #0xB70
    cmp r0, #6
    moveq r0, #1
    movne r0, #0
.endm

/* To SVC mode with interrupts masked; the firmware of the BCM2836 enters in HYP mode. Changes r0, r1 */
.macro ENTER_SVC
    mrs r0, cpsr
    and r1, r0, #0x1F
    cmp r1, #0x1A
    beq 1f
    cpsid if, #0x13
    b 2f
1:  mrc p15, 4, r1, c14, c1, 0      /* CNTHCTL: counter and physical timer for SVC mode */
    orr r1, r1, #3
    mcr p15, 4, r1, c14, c1, 0
    mov r1, #0
    mcrr p15, 4, r1, r1, c14        /* CNTVOFF */
    mcr p15, 4, r1, c1, c1, 0       /* HCR */
    mcr p15, 4, r1, c1, c1, 3       /* HSTR */
    ldr r1, =0x33FF                 /* HCPTR: no trap of VFP and NEON */
    mcr p15, 4, r1, c1, c1, 2
    mrc p15, 4, r1, c1, c1, 1       /* HDCR: keep only the number of counters */
    and r1, r1, #0x1F
    mcr p15, 4, r1, c1, c1, 1
    mrc p15, 0, r1, c0, c0, 0
    mcr p15, 4, r1, c0, c0, 0       /* VPIDR */
    mrc p15, 0, r1, c0, c0, 5
    mcr p15, 4, r1, c0, c0, 5       /* VMPIDR */
    bic r0, r0, #0x1F
    orr r0, r0, #0xD3
    msr spsr_cxsf, r0
    adr r1, 2f
    .inst 0xE12EF301                /* msr ELR_hyp, r1 */
    .inst 0xE160006E                /* eret */
2:
.endm

/* MMU and data cache off, instruction cache on, nothing stale in caches and TLB. Changes r0 */
.macro RESET_CACHES
    mrc p15, 0, r0, c1, c0, 0
    bic r0, r0, #0x70000000         /* TE, AFE, TRE */
    bic r0, r0, #0x02000000         /* EE */
    bic r0, r0, #0x00000007         /* C, A, M */
    orr r0, r0, #0x00400000         /* U: unaligned accesses, always set on ARMv7 */
    orr r0, r0, #0x00001000         /* I */
    mcr p15, 0, r0, c1, c0, 0
    mov r0, #0
    mcr p15, 0, r0, c7, c5, 0       /* ICIALLU */
    mcr p15, 0, r0, c8, c7, 0       /* TLBIALL */
    mcr p15, 0, r0, c7, c10, 4      /* DSB */
    mcr p15, 0, r0, c7, c5, 4       /* ISB */
.endm

.global _start
_start:
    mov r9, r2                      /* ATAGs or device tree */
    ENTER_SVC
    IS_ARM1176
    mov r8, r0                      /* r8 = ARM1176 */
    cmp r8, #0
    bne .Lboot_cpu
    mrc p15, 0, r0, c0, c0, 5       /* MPIDR */
    ands r0, r0, #3
    beq .Lboot_cpu

    /* All cores start here in QEMU with an ELF kernel: wait for an address in mailbox 3, as in the firmware */
    ldr r5, =MAILBOX3_CLEAR
    add r5, r5, r0, lsl #4
1:  ldr r1, [r5]
    cmp r1, #0
    wfeeq
    beq 1b
    str r1, [r5]
    bx r1

.Lboot_cpu:
    cmp r8, #0
    movne r0, #0
    mcrne p15, 0, r0, c7, c14, 0    /* ARM1176: clean and invalidate the data cache; the others start with it invalid */
    RESET_CACHES

    /* Move the image to its link address. The firmware loads it below that, at 0x8000: copy from the end */
    adr r4, _start
    ldr r6, =_start - KERN_VIRT_BASE
    ldr r7, =_image_end
    ldr r0, =_start
    sub r7, r7, r0
    cmp r4, r6
    beq .Lplaced
    bhi 3f
    add r0, r4, r7
    add r1, r6, r7
2:  ldmdb r0!, {r2, r3, r10, r11}
    stmdb r1!, {r2, r3, r10, r11}
    cmp r1, r6
    bhi 2b
    b 5f
3:  mov r0, r4
    mov r1, r6
    add r7, r6, r7
4:  ldmia r0!, {r2, r3, r10, r11}
    stmia r1!, {r2, r3, r10, r11}
    cmp r1, r7
    blo 4b
5:  mov r0, #0
    mcr p15, 0, r0, c7, c5, 0       /* ICIALLU */
    mcr p15, 0, r0, c7, c10, 4      /* DSB */
    mcr p15, 0, r0, c7, c5, 4       /* ISB */
    ldr r0, =.Lplaced - KERN_VIRT_BASE
    bx r0

.Lplaced:
    /* _boot_l1 (16 KiB), _vec_l2 (4 KiB) and _ident_l1 (4 KiB) follow each other */
    ldr r4, =_boot_l1 - KERN_VIRT_BASE
    mov r1, r4
    add r2, r4, #24576
    mov r0, #0
6:  str r0, [r1], #4
    cmp r1, r2
    blo 6b

    /* Normal memory is shared between cores; an ARM1176 would not cache it then */
    ldr r5, =0x0000040E             /* privileged read and write, C, B, section */
    cmp r8, #0
    orreq r5, r5, #0x00010000       /* S */

    /* The MiB of this code at its physical address, only while the MMU goes on */
    ldr r6, =_ident_l1 - KERN_VIRT_BASE
    adr r1, .Lplaced
    lsr r1, r1, #20
    orr r2, r5, r1, lsl #20
    str r2, [r6, r1, lsl #2]

    /* RAM: 512 MiB, or all below the peripherals of the BCM2836. hal.cc drops what belongs to the VideoCore */
    add r2, r4, #(KERN_VIRT_BASE >> 18)
    mov r1, r5
    cmp r8, #0
    movne r3, #512
    moveq r3, #1008
7:  str r1, [r2], #4
    add r1, r1, #0x00100000
    subs r3, r3, #1
    bne 7b

    /* 0xF0000000: 16 MiB of peripherals, 0xF1000000: the controller of the cores at 0x40000000 */
    ldr r1, =0x3F000416             /* Device, XN, privileged read and write, section */
    ldr r3, =0x20000416
    cmp r8, #0
    movne r1, r3
    add r2, r4, #(0xF00 * 4)
    mov r3, #16
8:  str r1, [r2], #4
    add r1, r1, #0x00100000
    subs r3, r3, #1
    bne 8b
    ldr r1, =0x40000416
    cmp r8, #0
    streq r1, [r2]

    /* Vectors at 0xFFFF0000 */
    ldr r7, =_vec_l2 - KERN_VIRT_BASE
    orr r1, r7, #1
    ldr r2, =0xFFF
    str r1, [r4, r2, lsl #2]
    ldr r1, =hal_vectors - KERN_VIRT_BASE
    orr r1, r1, #0x1E               /* small page, privileged, C, B */
    cmp r8, #0
    orreq r1, r1, #0x400            /* S */
    str r1, [r7, #(0xF0 * 4)]
    mov r10, #0                     /* first core */
    b .Lmmu_on

/* The other cores, started through mailbox 3 at the physical address */
.global hal_secondary_start
hal_secondary_start:
    ENTER_SVC
    RESET_CACHES
    mov r8, #0
    mov r10, #1

.Lmmu_on:
    cmp r8, #0
    bne 9f
    mrc p15, 0, r0, c0, c0, 0
    lsl r0, r0, #16
    lsr r0, r0, #20                 /* part number */
    sub r0, r0, #0xC00
    cmp r0, #7                      /* Cortex-A7: coherent only with ACTLR.SMP */
    mrceq p15, 0, r0, c1, c0, 1
    tsteq r0, #0x40
    bne 9f
    orr r0, r0, #0x40
    mcr p15, 0, r0, c1, c0, 1
9:  ldr r4, =_boot_l1 - KERN_VIRT_BASE
    ldr r6, =_ident_l1 - KERN_VIRT_BASE
    ldr r0, =0x55555555
    mcr p15, 0, r0, c3, c0, 0       /* DACR: client */
    mov r0, #2
    mcr p15, 0, r0, c2, c0, 2       /* TTBCR: TTBR0 below 1 GiB */
    mcr p15, 0, r6, c2, c0, 0       /* TTBR0 */
    mcr p15, 0, r4, c2, c0, 1       /* TTBR1 */
    mov r0, #0
    mcr p15, 0, r0, c13, c0, 1      /* CONTEXTIDR */
    mcr p15, 0, r0, c8, c7, 0       /* TLBIALL */
    mcr p15, 0, r0, c7, c10, 4      /* DSB */
    mcr p15, 0, r0, c7, c5, 4       /* ISB */
    mrc p15, 0, r0, c1, c0, 0
    orr r0, r0, #0x00800000         /* XP */
    orr r0, r0, #0x00002000         /* V: vectors at 0xFFFF0000 */
    orr r0, r0, #0x00000005         /* C, M */
    mcr p15, 0, r0, c1, c0, 0
    mov r0, #0
    mcr p15, 0, r0, c7, c5, 4       /* ISB */
    ldr pc, =.Lhigh

.Lhigh:
    cmp r10, #0
    bne .Lsecondary
    ldr r1, =_bss_start
    ldr r2, =_bss_end
    mov r0, #0
10: cmp r1, r2
    strlo r0, [r1], #4
    blo 10b
    ldr r0, =hal_mode_scratch
    ldr r1, =_stack_top
    bl .Lstacks
    mov r0, r9
    bl hal_main

.Lsecondary:
    mrc p15, 0, r4, c0, c0, 5
    and r4, r4, #3
    ldr r2, =hal_secondary_boot     /* {stack, scratch} of each core */
    ldr r2, [r2]
    add r2, r2, r4, lsl #3
    ldr r1, [r2]
    ldr r0, [r2, #4]
    bl .Lstacks
    mov r0, r4
    bl hal_secondary_main

.Lstacks:                           /* r0 = scratch of the exception modes, r1 = stack */
    mov r2, lr
    cps #0x12                       /* IRQ */
    mov sp, r0
    cps #0x17                       /* ABT */
    mov sp, r0
    cps #0x1B                       /* UND */
    mov sp, r0
    cps #0x13                       /* SVC */
    mov sp, r1
    bx r2
.ltorg
