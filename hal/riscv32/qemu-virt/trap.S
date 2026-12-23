/* RISC-V 32-bit supervisor trap vector and user-mode context switch */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text, "ax"
.align 2
.global hal_trap_entry
.global hal_enter_user_mode_asm

/*
 * TrapFrame layout (36 * 4 = 144 bytes):
 *   0..120:  x1..x31 (ra=0, sp=4, gp=8, tp=12, t0=16, ..., t6=120)
 *   124:     sepc
 *   128:     sstatus
 *   132:     scause
 *   136:     stval
 */
hal_trap_entry:
    /* Swap sp with sscratch. In U-mode, sscratch = trap stack top (non-zero).
       In S-mode, sscratch = 0. */
    csrrw sp, sscratch, sp
    bnez sp, .Lfrom_user

    /* Trapped from S-mode: restore kernel sp and keep sscratch = 0 */
    csrrw sp, sscratch, sp
    addi sp, sp, -144
    sw x1,    0(sp)
    sw x3,    8(sp)
    sw x4,   12(sp)
    sw x5,   16(sp)
    addi x5, sp, 144
    sw x5,    4(sp) /* saved kernel sp */
    j .Lsave_rest

.Lfrom_user:
    /* sp = trap stack top, sscratch = user sp; word at top is this hart's Cpu* */
    addi sp, sp, -144
    sw x1,    0(sp)
    sw x3,    8(sp)
    sw x4,   12(sp)
    lw x4,  144(sp)
    sw x5,   16(sp)
    csrrw x5, sscratch, zero /* x5 = user sp, sscratch = 0 while in S-mode */
    sw x5,    4(sp)

.Lsave_rest:
    sw x6,   20(sp)
    sw x7,   24(sp)
    sw x8,   28(sp)
    sw x9,   32(sp)
    sw x10,  36(sp)
    sw x11,  40(sp)
    sw x12,  44(sp)
    sw x13,  48(sp)
    sw x14,  52(sp)
    sw x15,  56(sp)
    sw x16,  60(sp)
    sw x17,  64(sp)
    sw x18,  68(sp)
    sw x19,  72(sp)
    sw x20,  76(sp)
    sw x21,  80(sp)
    sw x22,  84(sp)
    sw x23,  88(sp)
    sw x24,  92(sp)
    sw x25,  96(sp)
    sw x26, 100(sp)
    sw x27, 104(sp)
    sw x28, 108(sp)
    sw x29, 112(sp)
    sw x30, 116(sp)
    sw x31, 120(sp)

    csrr t0, sepc
    sw t0,  124(sp)
    csrr t0, sstatus
    sw t0,  128(sp)
    csrr t0, scause
    sw t0,  132(sp)
    csrr t0, stval
    sw t0,  136(sp)

    mv a0, sp
    call hal_trap_handler

    /* Restore sepc and sstatus */
    lw t0,  124(sp)
    csrw sepc, t0
    lw t0,  128(sp)
    csrw sstatus, t0

    /* If returning to U-mode (sstatus.SPP == 0), arm sscratch = kernel trap stack top */
    andi t1, t0, (1 << 8)
    bnez t1, .Lrestore_regs
    addi t0, sp, 144
    csrw sscratch, t0

.Lrestore_regs:
    lw x1,    0(sp)
    lw x3,    8(sp)
    lw x4,   12(sp)
    lw x5,   16(sp)
    lw x6,   20(sp)
    lw x7,   24(sp)
    lw x8,   28(sp)
    lw x9,   32(sp)
    lw x10,  36(sp)
    lw x11,  40(sp)
    lw x12,  44(sp)
    lw x13,  48(sp)
    lw x14,  52(sp)
    lw x15,  56(sp)
    lw x16,  60(sp)
    lw x17,  64(sp)
    lw x18,  68(sp)
    lw x19,  72(sp)
    lw x20,  76(sp)
    lw x21,  80(sp)
    lw x22,  84(sp)
    lw x23,  88(sp)
    lw x24,  92(sp)
    lw x25,  96(sp)
    lw x26, 100(sp)
    lw x27, 104(sp)
    lw x28, 108(sp)
    lw x29, 112(sp)
    lw x30, 116(sp)
    lw x31, 120(sp)
    /* Restore sp last */
    lw x2,    4(sp)
    sret

/* a0 = saved trap frame, a1 = this hart's kernel trap stack top */
hal_enter_user_mode_asm:
    csrw sscratch, a1
    mv sp, a0
    lw t0,  124(sp)
    csrw sepc, t0
    lw t0,  128(sp)
    csrw sstatus, t0
    j .Lrestore_regs
