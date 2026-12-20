/* ARMv6/v7 (32-bit ARM) unified exception vectors, trap entry/exit, and user entry */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.syntax unified
.arm

/*
 * TrapFrame32 layout (20 * 4 = 80 bytes, 8-byte aligned):
 *   0..48:  r0..r12
 *   52:     sp_usr (or interrupted SVC sp)
 *   56:     lr_usr (or interrupted SVC lr)
 *   60:     pc     (return address)
 *   64:     cpsr   (saved SPSR)
 *   68:     vector (0=und, 1=svc, 2=pabt, 3=dabt, 4=irq)
 *   72:     fsr    (IFSR for pabt, DFSR for dabt)
 *   76:     far    (IFAR for pabt, DFAR for dabt)
 */

/* High exception vector table mapped at 0xFFFF0000 (SCTLR.V = 1). */
.section .text.vectors, "ax"
.balign 4096
.global hal_vectors
hal_vectors:
    ldr pc, .Lvec_reset
    ldr pc, .Lvec_und
    ldr pc, .Lvec_svc
    ldr pc, .Lvec_pabt
    ldr pc, .Lvec_dabt
    ldr pc, .Lvec_unused
    ldr pc, .Lvec_irq
    ldr pc, .Lvec_fiq

.Lvec_reset:  .word hal_trap_und
.Lvec_und:    .word hal_trap_und
.Lvec_svc:    .word hal_trap_svc
.Lvec_pabt:   .word hal_trap_pabt
.Lvec_dabt:   .word hal_trap_dabt
.Lvec_unused: .word hal_trap_und
.Lvec_irq:    .word hal_trap_irq
.Lvec_fiq:    .word hal_trap_irq

.section .text, "ax"

/* Per-mode scratch (16 bytes): [0]=r0, [4]=r1, [8]=ret_pc, [12]=spsr */
.section .bss
.balign 16
.global hal_mode_scratch
hal_mode_scratch:
    .space 16

.section .text, "ax"

hal_trap_und:
    sub lr, lr, #4
    stmia sp, {r0, r1, lr}
    mrs r0, spsr
    str r0, [sp, #12]
    mov r0, sp
    mov r1, #0
    b hal_trap_to_svc

hal_trap_pabt:
    sub lr, lr, #4
    stmia sp, {r0, r1, lr}
    mrs r0, spsr
    str r0, [sp, #12]
    mov r0, sp
    mov r1, #2
    b hal_trap_to_svc

hal_trap_dabt:
    sub lr, lr, #8
    stmia sp, {r0, r1, lr}
    mrs r0, spsr
    str r0, [sp, #12]
    mov r0, sp
    mov r1, #3
    b hal_trap_to_svc

hal_trap_irq:
    sub lr, lr, #4
    stmia sp, {r0, r1, lr}
    mrs r0, spsr
    str r0, [sp, #12]
    mov r0, sp
    mov r1, #4
    /* fall through */

hal_trap_to_svc:
    cpsid if, #0x13            /* switch to SVC mode with IRQ/FIQ masked */
    sub sp, sp, #80
    stmia sp, {r0-r12}         /* save r2..r12 (r0, r1 overwritten below) */
    ldr r2, [r0, #0]           /* saved r0 */
    ldr r3, [r0, #4]           /* saved r1 */
    str r2, [sp, #0]
    str r3, [sp, #4]
    ldr r2, [r0, #8]           /* return pc */
    ldr r3, [r0, #12]          /* saved spsr */
    str r2, [sp, #60]
    str r3, [sp, #64]
    str r1, [sp, #68]          /* vector id */
    b hal_trap_finish_save

hal_trap_svc:
    /* Already in SVC mode: lr = return pc, spsr = caller cpsr */
    sub sp, sp, #80
    stmia sp, {r0-r12}
    str lr, [sp, #60]
    mrs r3, spsr
    str r3, [sp, #64]
    mov r1, #1
    str r1, [sp, #68]

hal_trap_finish_save:
    /* Save sp/lr according to whether caller was User (0x10) or SVC (0x13). */
    and r2, r3, #0x1F
    cmp r2, #0x10
    bne .Lsave_svc_sp
    add r0, sp, #52
    stmia r0, {sp, lr}^
    nop
    b .Lsave_fault_regs
.Lsave_svc_sp:
    add r2, sp, #80
    str r2, [sp, #52]
    str lr, [sp, #56]

.Lsave_fault_regs:
    mov r2, #0
    mov r3, #0
    cmp r1, #2                 /* PABT */
    mrceq p15, 0, r2, c5, c0, 1   /* IFSR */
    mrceq p15, 0, r3, c6, c0, 2   /* IFAR */
    cmp r1, #3                 /* DABT */
    mrceq p15, 0, r2, c5, c0, 0   /* DFSR */
    mrceq p15, 0, r3, c6, c0, 0   /* DFAR */
    str r2, [sp, #72]
    str r3, [sp, #76]

    /* Ensure 8-byte stack alignment for AAPCS call into C++. */
    mov r4, sp
    bic sp, sp, #7
    mov r0, r4
    bl hal_trap_handler
    mov sp, r4

    /* Return to User or SVC mode based on frame->cpsr. */
    ldr r3, [sp, #64]
    msr spsr_cxsf, r3
    and r2, r3, #0x1F
    cmp r2, #0x10
    bne .Lret_svc

    add r0, sp, #52
    ldmia r0, {sp, lr}^
    nop
    ldr lr, [sp, #60]
    ldmia sp, {r0-r12}
    add sp, sp, #80
    movs pc, lr

.Lret_svc:
    ldr lr, [sp, #56]
    ldr r0, [sp, #60]
    str r0, [sp, #76]          /* stash return pc at top of frame */
    ldmia sp, {r0-r12}
    add sp, sp, #76
    ldmia sp!, {pc}^

/*
 * void hal_enter_user_mode_asm(uint32_t entry, uint32_t user_sp, uint32_t arg0, uint32_t cpsr)
 *   r0 = entry, r1 = user_sp, r2 = arg0, r3 = cpsr
 */
.global hal_enter_user_mode_asm
hal_enter_user_mode_asm:
    msr spsr_cxsf, r3
    sub sp, sp, #8
    str r1, [sp, #0]
    mov r4, #0
    str r4, [sp, #4]
    ldmia sp, {sp, lr}^
    nop
    add sp, sp, #8
    mov lr, r0
    mov r0, r2
    mov r1, #0
    mov r2, #0
    mov r3, #0
    mov r4, #0
    mov r5, #0
    mov r6, #0
    mov r7, #0
    mov r8, #0
    mov r9, #0
    mov r10, #0
    mov r11, #0
    mov r12, #0
    movs pc, lr
