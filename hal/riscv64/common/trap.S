/* RISC-V 64-bit supervisor trap vector and user-mode context switch */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text, "ax"
.align 2
.global hal_trap_entry
.global hal_enter_user_mode_asm

/*
 * TrapFrame layout (36 * 8 = 288 bytes):
 *   0..240:  x1..x31 (ra=0, sp=8, gp=16, tp=24, t0=32, ..., t6=240)
 *   248:     sepc
 *   256:     sstatus
 *   264:     scause
 *   272:     stval
 */
hal_trap_entry:
    /* Swap sp with sscratch. In U-mode, sscratch = trap stack top (non-zero).
       In S-mode, sscratch = 0. */
    csrrw sp, sscratch, sp
    bnez sp, .Lfrom_user

    /* Trapped from S-mode: restore kernel sp and keep sscratch = 0 */
    csrrw sp, sscratch, sp
    addi sp, sp, -288
    sd x1,   0(sp)
    sd x3,  16(sp)
    sd x4,  24(sp)
    sd x5,  32(sp)
    addi x5, sp, 288
    sd x5,   8(sp) /* saved kernel sp */
    j .Lsave_rest

.Lfrom_user:
    /* sp = trap stack top, sscratch = user sp; the word at the top is this hart's record */
    addi sp, sp, -288
    sd x1,   0(sp)
    sd x3,  16(sp)
    sd x4,  24(sp)
    ld x4, 288(sp)
    sd x5,  32(sp)
    csrrw x5, sscratch, zero /* x5 = user sp, sscratch = 0 while in S-mode */
    sd x5,   8(sp)

.Lsave_rest:
    sd x6,   40(sp)
    sd x7,   48(sp)
    sd x8,   56(sp)
    sd x9,   64(sp)
    sd x10,  72(sp)
    sd x11,  80(sp)
    sd x12,  88(sp)
    sd x13,  96(sp)
    sd x14, 104(sp)
    sd x15, 112(sp)
    sd x16, 120(sp)
    sd x17, 128(sp)
    sd x18, 136(sp)
    sd x19, 144(sp)
    sd x20, 152(sp)
    sd x21, 160(sp)
    sd x22, 168(sp)
    sd x23, 176(sp)
    sd x24, 184(sp)
    sd x25, 192(sp)
    sd x26, 200(sp)
    sd x27, 208(sp)
    sd x28, 216(sp)
    sd x29, 224(sp)
    sd x30, 232(sp)
    sd x31, 240(sp)

    csrr t0, sepc
    sd t0, 248(sp)
    csrr t0, sstatus
    sd t0, 256(sp)
    csrr t0, scause
    sd t0, 264(sp)
    csrr t0, stval
    sd t0, 272(sp)

    mv a0, sp
    call hal_trap_handler

    /* Restore sepc and sstatus */
    ld t0, 248(sp)
    csrw sepc, t0
    ld t0, 256(sp)
    csrw sstatus, t0

    /* If returning to U-mode (sstatus.SPP == 0), arm sscratch = kernel trap stack top */
    andi t1, t0, (1 << 8)
    bnez t1, .Lrestore_regs
    addi t0, sp, 288
    csrw sscratch, t0

.Lrestore_regs:
    ld x1,    0(sp)
    ld x3,   16(sp)
    ld x4,   24(sp)
    ld x5,   32(sp)
    ld x6,   40(sp)
    ld x7,   48(sp)
    ld x8,   56(sp)
    ld x9,   64(sp)
    ld x10,  72(sp)
    ld x11,  80(sp)
    ld x12,  88(sp)
    ld x13,  96(sp)
    ld x14, 104(sp)
    ld x15, 112(sp)
    ld x16, 120(sp)
    ld x17, 128(sp)
    ld x18, 136(sp)
    ld x19, 144(sp)
    ld x20, 152(sp)
    ld x21, 160(sp)
    ld x22, 168(sp)
    ld x23, 176(sp)
    ld x24, 184(sp)
    ld x25, 192(sp)
    ld x26, 200(sp)
    ld x27, 208(sp)
    ld x28, 216(sp)
    ld x29, 224(sp)
    ld x30, 232(sp)
    ld x31, 240(sp)
    /* Restore sp last */
    ld x2,    8(sp)
    sret

/* The first task on this hart may already have run on another hart.
   a0 = saved trap frame, a1 = this hart's kernel trap stack top. */
hal_enter_user_mode_asm:
    csrw sscratch, a1
    mv sp, a0
    ld t0, 248(sp)
    csrw sepc, t0
    ld t0, 256(sp)
    csrw sstatus, t0
    j .Lrestore_regs

/* Hypervisor extension: a0 = the vCPU, with the guest's x1..x31 at 8 * n and room for the host's registers at 256.
   Enters the guest with its CSRs loaded and returns to the caller at its next trap. */
.global hal_guest_enter
.global hal_guest_fetch16
.global hal_guest_fetch_insn
.global hal_guest_fetch_fault
hal_guest_enter:
    sd ra, 256(a0)
    sd sp, 264(a0)
    sd gp, 272(a0)
    sd tp, 280(a0)
    sd s0, 288(a0)
    sd s1, 296(a0)
    sd s2, 304(a0)
    sd s3, 312(a0)
    sd s4, 320(a0)
    sd s5, 328(a0)
    sd s6, 336(a0)
    sd s7, 344(a0)
    sd s8, 352(a0)
    sd s9, 360(a0)
    sd s10, 368(a0)
    sd s11, 376(a0)
    la t0, .Lguest_exit
    csrw stvec, t0
    csrw sscratch, a0
    ld x1,    8(a0)
    ld x2,   16(a0)
    ld x3,   24(a0)
    ld x4,   32(a0)
    ld x5,   40(a0)
    ld x6,   48(a0)
    ld x7,   56(a0)
    ld x8,   64(a0)
    ld x9,   72(a0)
    ld x11,  88(a0)
    ld x12,  96(a0)
    ld x13, 104(a0)
    ld x14, 112(a0)
    ld x15, 120(a0)
    ld x16, 128(a0)
    ld x17, 136(a0)
    ld x18, 144(a0)
    ld x19, 152(a0)
    ld x20, 160(a0)
    ld x21, 168(a0)
    ld x22, 176(a0)
    ld x23, 184(a0)
    ld x24, 192(a0)
    ld x25, 200(a0)
    ld x26, 208(a0)
    ld x27, 216(a0)
    ld x28, 224(a0)
    ld x29, 232(a0)
    ld x30, 240(a0)
    ld x31, 248(a0)
    ld x10,  80(a0)
    sret

.align 2
.Lguest_exit:
    csrrw a0, sscratch, a0
    sd x1,    8(a0)
    sd x2,   16(a0)
    sd x3,   24(a0)
    sd x4,   32(a0)
    sd x5,   40(a0)
    sd x6,   48(a0)
    sd x7,   56(a0)
    sd x8,   64(a0)
    sd x9,   72(a0)
    sd x11,  88(a0)
    sd x12,  96(a0)
    sd x13, 104(a0)
    sd x14, 112(a0)
    sd x15, 120(a0)
    sd x16, 128(a0)
    sd x17, 136(a0)
    sd x18, 144(a0)
    sd x19, 152(a0)
    sd x20, 160(a0)
    sd x21, 168(a0)
    sd x22, 176(a0)
    sd x23, 184(a0)
    sd x24, 192(a0)
    sd x25, 200(a0)
    sd x26, 208(a0)
    sd x27, 216(a0)
    sd x28, 224(a0)
    sd x29, 232(a0)
    sd x30, 240(a0)
    sd x31, 248(a0)
    csrrw t0, sscratch, zero
    sd t0,   80(a0)
    la t0, hal_trap_entry
    csrw stvec, t0
    ld ra, 256(a0)
    ld sp, 264(a0)
    ld gp, 272(a0)
    ld tp, 280(a0)
    ld s0, 288(a0)
    ld s1, 296(a0)
    ld s2, 304(a0)
    ld s3, 312(a0)
    ld s4, 320(a0)
    ld s5, 328(a0)
    ld s6, 336(a0)
    ld s7, 344(a0)
    ld s8, 352(a0)
    ld s9, 360(a0)
    ld s10, 368(a0)
    ld s11, 376(a0)
    ret

/* a0 = an address of the guest that trapped -> a0 = its 16 bits as an instruction, a1 = 0; a1 = 1 if it has none.
   hal_trap_handler sends a fault of the hlvx.hu to hal_guest_fetch_fault. */
hal_guest_fetch16:
    li a1, 0
hal_guest_fetch_insn:
    .word 0x64354573 /* hlvx.hu a0, (a0) */
    ret
hal_guest_fetch_fault:
    li a1, 1
    ret
