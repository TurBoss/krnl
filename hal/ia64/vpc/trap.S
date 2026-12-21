/* IA-64 32 KiB Interruption Vector Table (IVT) and Trap Entry/Exit */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * TrapFrame64 layout (must match hal/ia64/vpc/hal.cc):
 *   0x000..0x0F8: r[0..31]      (32 * 8 = 256 bytes; r[16..31] are bank-1 regs)
 *   0x100..0x138: b[0..7]       (8 * 8 = 64 bytes)
 *   0x140: pr
 *   0x148: ipsr
 *   0x150: iip
 *   0x158: ifs
 *   0x160: ifa
 *   0x168: isr
 *   0x170: iim
 *   0x178: pfs
 *   0x180: unat
 *   0x188: ccv
 *   0x190: lc
 *   0x198: ec
 *   0x1A0: fpsr
 *   0x1A8: user_rsc
 *   0x1B0: user_bsp
 *   0x1B8: user_bspstore
 *   0x1C0: user_rnat
 *   0x1C8: ndirty
 *   0x1D0: k_bsp_end
 *   0x1D8: k_rnat
 *   0x1E0: rse_buf_pa           (512-byte-aligned physical buffer inside TaskContext::rse_buf)
 */

#define TF_R(n)          ((n) * 8)
#define TF_B(n)          (0x100 + (n) * 8)
#define TF_PR            0x140
#define TF_IPSR          0x148
#define TF_IIP           0x150
#define TF_IFS           0x158
#define TF_IFA           0x160
#define TF_ISR           0x168
#define TF_IIM           0x170
#define TF_PFS           0x178
#define TF_UNAT          0x180
#define TF_CCV           0x188
#define TF_LC            0x190
#define TF_EC            0x198
#define TF_FPSR          0x1A0
#define TF_USER_RSC      0x1A8
#define TF_USER_BSP      0x1B0
#define TF_USER_BSPSTORE 0x1B8
#define TF_USER_RNAT     0x1C0
#define TF_NDIRTY        0x1C8
#define TF_K_BSP_END     0x1D0
#define TF_K_RNAT        0x1D8
#define TF_RSE_BUF_PA    0x1E0

    .section .text.ivt, "ax"
    .align 32768
    .global ia64_ivt
    .explicit
ia64_ivt:

.macro IVT_ENTRY offset, vec_id
    .org ia64_ivt + \offset
    movl r16 = \vec_id
    ;;
    br.sptk.many ia64_trap_common
    ;;
.endm

    IVT_ENTRY 0x0000, 0x0000   /* VHPT Translation */
    IVT_ENTRY 0x0400, 0x0400   /* Instruction TLB */
    IVT_ENTRY 0x0800, 0x0800   /* Data TLB */
    IVT_ENTRY 0x0C00, 0x0C00   /* Alternate Instruction TLB */
    IVT_ENTRY 0x1000, 0x1000   /* Alternate Data TLB */
    IVT_ENTRY 0x1400, 0x1400   /* Data Nested TLB */
    IVT_ENTRY 0x1800, 0x1800   /* Instruction Key Miss */
    IVT_ENTRY 0x1C00, 0x1C00   /* Data Key Miss */
    IVT_ENTRY 0x2000, 0x2000   /* Dirty-Bit */
    IVT_ENTRY 0x2400, 0x2400   /* Instruction Access-Bit */
    IVT_ENTRY 0x2800, 0x2800   /* Data Access-Bit */
    IVT_ENTRY 0x2C00, 0x2C00   /* Break Instruction */
    IVT_ENTRY 0x3000, 0x3000   /* External Interrupt */
    IVT_ENTRY 0x5000, 0x5000   /* Page Not Present */
    IVT_ENTRY 0x5100, 0x5100   /* Key Permission */
    IVT_ENTRY 0x5200, 0x5200   /* Instruction Access Rights */
    IVT_ENTRY 0x5300, 0x5300   /* Data Access Rights */
    IVT_ENTRY 0x5400, 0x5400   /* General Exception */
    IVT_ENTRY 0x5500, 0x5500   /* Disabled FP-Register */
    IVT_ENTRY 0x5600, 0x5600   /* NaT Consumption */
    IVT_ENTRY 0x5700, 0x5700   /* Speculation */
    IVT_ENTRY 0x5900, 0x5900   /* Debug */
    IVT_ENTRY 0x5A00, 0x5A00   /* Unaligned Reference */
    IVT_ENTRY 0x5B00, 0x5B00   /* Unsupported Data Reference */
    IVT_ENTRY 0x5C00, 0x5C00   /* Floating-Point Fault */
    IVT_ENTRY 0x5D00, 0x5D00   /* Floating-Point Trap */
    IVT_ENTRY 0x5E00, 0x5E00   /* Lower-Privilege Transfer / Unimpl Inst */
    IVT_ENTRY 0x5F00, 0x5F00   /* Taken Branch Trap */
    IVT_ENTRY 0x6000, 0x6000   /* Single Step Trap */

    .org ia64_ivt + 0x8000

/*
 * Common trap entry: PSR.ic=0, PSR.i=0, PSR.dt=0, PSR.rt=0, PSR.it=0, PSR.bn=0.
 * Bank-0 r16 = vector ID. All other bank-0 r17..r31 are free scratch.
 */
    .section .text, "ax"
    .align 16
    .global ia64_trap_common
    .type ia64_trap_common, @function
    .proc ia64_trap_common
ia64_trap_common:
    /* Save predicate registers and interruption CRs into bank-0 regs before switching to physical mode. */
    mov r17 = pr
    cover
    ;;
    mov r18 = cr.ipsr
    mov r19 = cr.iip
    mov r22 = cr.ifs
    ;;
    mov r23 = cr.ifa
    mov r24 = cr.isr
    mov r25 = cr.iim
    ;;
    /* Enter pure physical mode (IT=0, DT=0, RT=0, IC=0, I=0, CPL=0, BN=0) via rfi. */
    movl r26 = ia64_trap_phys
    ;;
    mov cr.ipsr = r0
    mov cr.iip = r26
    mov cr.ifs = r0
    ;;
    rfi
    ;;

ia64_trap_phys:
    /* Check if interrupted from user mode (CPL == 3, saved ipsr in r18 bits[33:32]). */
    extr.u r26 = r18, 32, 2
    ;;
    cmp.eq p6, p7 = 3, r26
    ;;
    /* Select TrapFrame64* into r20: g_current_task (user) or g_kern_trap_frame (kernel). */
(p6) movl r21 = g_current_task
(p7) movl r20 = g_kern_trap_frame
    ;;
(p6) ld8 r20 = [r21]
    ;;
    cmp.eq p8, p9 = r0, r20
    ;;
(p8) movl r20 = g_kern_trap_frame
    ;;

    /* Save r1..r15 into TrapFrame64 (use r21 as pointer). */
    adds r21 = TF_R(1), r20
    ;;
    st8 [r21] = r1, 8
    ;;
    st8 [r21] = r2, 8
    ;;
    st8 [r21] = r3, 8
    ;;
    st8 [r21] = r4, 8
    ;;
    st8 [r21] = r5, 8
    ;;
    st8 [r21] = r6, 8
    ;;
    st8 [r21] = r7, 8
    ;;
    st8 [r21] = r8, 8
    ;;
    st8 [r21] = r9, 8
    ;;
    st8 [r21] = r10, 8
    ;;
    st8 [r21] = r11, 8
    ;;
    st8 [r21] = r12, 8
    ;;
    st8 [r21] = r13, 8
    ;;
    st8 [r21] = r14, 8
    ;;
    st8 [r21] = r15, 8
    ;;

    /* Save bank-1 r16..r31: pass pointer in r14 (unbanked), switch bsw.1, store, bsw.0. */
    adds r14 = TF_R(16), r20
    ;;
    bsw.1
    ;;
    st8 [r14] = r16, 8
    ;;
    st8 [r14] = r17, 8
    ;;
    st8 [r14] = r18, 8
    ;;
    st8 [r14] = r19, 8
    ;;
    st8 [r14] = r20, 8
    ;;
    st8 [r14] = r21, 8
    ;;
    st8 [r14] = r22, 8
    ;;
    st8 [r14] = r23, 8
    ;;
    st8 [r14] = r24, 8
    ;;
    st8 [r14] = r25, 8
    ;;
    st8 [r14] = r26, 8
    ;;
    st8 [r14] = r27, 8
    ;;
    st8 [r14] = r28, 8
    ;;
    st8 [r14] = r29, 8
    ;;
    st8 [r14] = r30, 8
    ;;
    st8 [r14] = r31, 8
    ;;
    bsw.0
    ;;

    /* Save branch registers b0..b7 (use r26 as temp; r18,r19,r22..r25 hold saved CRs!). */
    adds r21 = TF_B(0), r20
    mov r26 = b0
    ;;
    st8 [r21] = r26, 8
    mov r26 = b1
    ;;
    st8 [r21] = r26, 8
    mov r26 = b2
    ;;
    st8 [r21] = r26, 8
    mov r26 = b3
    ;;
    st8 [r21] = r26, 8
    mov r26 = b4
    ;;
    st8 [r21] = r26, 8
    mov r26 = b5
    ;;
    st8 [r21] = r26, 8
    mov r26 = b6
    ;;
    st8 [r21] = r26, 8
    mov r26 = b7
    ;;
    st8 [r21] = r26, 8
    ;;

    /* Save pr (r17) and original interruption CRs (r18=ipsr, r19=iip, r22=ifs, r23=ifa, r24=isr, r25=iim). */
    st8 [r21] = r17, 8          /* TF_PR */
    ;;
    st8 [r21] = r18, 8          /* TF_IPSR */
    ;;
    st8 [r21] = r19, 8          /* TF_IIP */
    ;;
    st8 [r21] = r22, 8          /* TF_IFS */
    ;;
    st8 [r21] = r23, 8          /* TF_IFA */
    ;;
    st8 [r21] = r24, 8          /* TF_ISR */
    ;;
    st8 [r21] = r25, 8          /* TF_IIM */
    mov r26 = ar.pfs
    ;;
    st8 [r21] = r26, 8          /* TF_PFS */
    mov r26 = ar.unat
    ;;
    st8 [r21] = r26, 8          /* TF_UNAT */
    mov r26 = ar.ccv
    ;;
    st8 [r21] = r26, 8          /* TF_CCV */
    mov r26 = ar.lc
    ;;
    st8 [r21] = r26, 8          /* TF_LC */
    mov r26 = ar.ec
    ;;
    st8 [r21] = r26, 8          /* TF_EC */
    mov r26 = ar.fpsr
    ;;
    st8 [r21] = r26, 8          /* TF_FPSR */
    ;;

    /* Save RSE state and flush dirty stacked registers into physical frame->rse_buf_pa. */
    mov r23 = ar.rsc
    ;;
    mov ar.rsc = r0             /* mode = 0 (off) */
    ;;
    mov r24 = ar.bsp
    mov r25 = ar.bspstore
    mov r26 = ar.rnat
    ;;
    sub r27 = r24, r25          /* ndirty = bsp - bspstore */
    st8 [r21] = r23, 8          /* TF_USER_RSC */
    ;;
    st8 [r21] = r24, 8          /* TF_USER_BSP */
    ;;
    st8 [r21] = r25, 8          /* TF_USER_BSPSTORE */
    ;;
    st8 [r21] = r26, 8          /* TF_USER_RNAT */
    ;;
    st8 [r21] = r27, 8          /* TF_NDIRTY */
    ;;

    /* Rebase ar.bspstore to frame->rse_buf_pa + (user_bspstore & 0x1F8) and flushrs. */
    adds r28 = TF_RSE_BUF_PA, r20
    mov r29 = 0x1F8
    ;;
    ld8 r28 = [r28]
    and r29 = r29, r25
    ;;
    add r28 = r28, r29
    ;;
    mov ar.bspstore = r28
    ;;
    flushrs
    ;;
    mov r29 = ar.bspstore       /* k_bsp_end */
    mov r30 = ar.rnat           /* k_rnat */
    ;;
    st8 [r21] = r29, 8          /* TF_K_BSP_END */
    ;;
    st8 [r21] = r30, 8          /* TF_K_RNAT */
    ;;

    /* Switch to kernel trap RSE backing store & stack, enable PSR.ic and bank 1. */
    movl r28 = _trap_bsp_base
    ;;
    mov ar.bspstore = r28
    ;;
    mov ar.rnat = r0
    mov r29 = 3                 /* RSC.mode = 3 (enforced lazy) */
    ;;
    mov ar.rsc = r29
    movl r12 = _trap_stack_top
    movl r1 = __gp
    ;;
    adds r12 = -16, r12
    mov r8 = r20                /* pass frame in unbanked r8 */
    mov r9 = r16                /* pass vector in unbanked r9 */
    ;;
    ssm psr.ic
    ;;
    srlz.d
    srlz.i
    ;;
    bsw.1
    ;;

    alloc r2 = ar.pfs, 0, 0, 2, 0
    ;;
    mov r32 = r8                /* arg0 = TrapFrame64* */
    mov r33 = r9                /* arg1 = vector */
    ;;
    br.call.sptk.many b0 = hal_trap_dispatch
    ;;
    /* hal_trap_dispatch returns TrapFrame64* to resume in r8. */
    mov r32 = r8
    ;;
    br.sptk.many hal_enter_user_mode_asm
    ;;
    .endp ia64_trap_common
    .size ia64_trap_common, . - ia64_trap_common

/*
 * [[noreturn]] void hal_enter_user_mode_asm(TrapFrame64* frame)
 * Restores all state (including RSE dirty partition) from frame and executes rfi.
 */
    .align 16
    .global hal_enter_user_mode_asm
    .type hal_enter_user_mode_asm, @function
    .proc hal_enter_user_mode_asm
hal_enter_user_mode_asm:
    /* Move frame ptr to unbanked r14 and clear CFM.sof=0 (required before loadrs). */
    mov r14 = r32
    ;;
    alloc r2 = ar.pfs, 0, 0, 0, 0
    ;;
    rsm psr.i | psr.ic
    ;;
    srlz.d
    srlz.i
    ;;
    bsw.0
    ;;
    mov r20 = r14               /* bank-0 r20 = TrapFrame64* */
    mov ar.rsc = r0             /* mode = 0 (off) */
    ;;

    /* Restore dirty RSE registers from k_bsp_end if ndirty > 0. */
    adds r21 = TF_NDIRTY, r20
    ;;
    ld8 r27 = [r21], 8          /* ndirty */
    ;;
    ld8 r28 = [r21], 8          /* k_bsp_end */
    ;;
    ld8 r29 = [r21]             /* k_rnat */
    ;;
    cmp.ne p6, p7 = r0, r27
    ;;
(p7) br.cond.dpnt.few 1f
    ;;
    mov ar.bspstore = r28
    ;;
    mov ar.rnat = r29
    shl r30 = r27, 16           /* loadrs = ndirty << 16, mode = 0 */
    ;;
    mov ar.rsc = r30
    ;;
    loadrs
    ;;
    mov ar.rsc = r0
    ;;
1:

    /* Rebase ar.bspstore to user_bspstore (preserving the loaded dirty partition). */
    adds r21 = TF_USER_RSC, r20
    ;;
    ld8 r23 = [r21], 8          /* user_rsc */
    ;;
    adds r21 = 8, r21           /* skip user_bsp */
    ;;
    ld8 r25 = [r21], 8          /* user_bspstore */
    ;;
    ld8 r26 = [r21]             /* user_rnat */
    ;;
    mov ar.bspstore = r25
    ;;
    mov ar.rnat = r26
    mov ar.rsc = r23
    ;;

    /* Restore control and application registers. */
    adds r21 = TF_IPSR, r20
    ;;
    ld8 r22 = [r21], 8          /* ipsr */
    ;;
    mov cr.ipsr = r22
    ld8 r22 = [r21], 8          /* iip */
    ;;
    mov cr.iip = r22
    ld8 r22 = [r21], 8          /* ifs */
    ;;
    mov cr.ifs = r22
    adds r21 = TF_PFS, r20
    ;;
    ld8 r22 = [r21], 8          /* pfs */
    ;;
    mov ar.pfs = r22
    ld8 r22 = [r21], 8          /* unat */
    ;;
    mov ar.unat = r22
    ld8 r22 = [r21], 8          /* ccv */
    ;;
    mov ar.ccv = r22
    ld8 r22 = [r21], 8          /* lc */
    ;;
    mov ar.lc = r22
    ld8 r22 = [r21], 8          /* ec */
    ;;
    mov ar.ec = r22
    ld8 r22 = [r21], 8          /* fpsr */
    ;;
    mov ar.fpsr = r22
    ;;

    /* Restore branch registers b0..b7. */
    adds r21 = TF_B(0), r20
    ;;
    ld8 r22 = [r21], 8
    ;;
    mov b0 = r22
    ld8 r22 = [r21], 8
    ;;
    mov b1 = r22
    ld8 r22 = [r21], 8
    ;;
    mov b2 = r22
    ld8 r22 = [r21], 8
    ;;
    mov b3 = r22
    ld8 r22 = [r21], 8
    ;;
    mov b4 = r22
    ld8 r22 = [r21], 8
    ;;
    mov b5 = r22
    ld8 r22 = [r21], 8
    ;;
    mov b6 = r22
    ld8 r22 = [r21], 8
    ;;
    mov b7 = r22
    ;;

    /* Restore predicate registers. */
    adds r21 = TF_PR, r20
    ;;
    ld8 r22 = [r21]
    ;;
    mov pr = r22, -1
    ;;

    /* Restore bank-1 r16..r31 using unbanked r14 as pointer. */
    adds r14 = TF_R(16), r20
    ;;
    bsw.1
    ;;
    ld8 r16 = [r14], 8
    ;;
    ld8 r17 = [r14], 8
    ;;
    ld8 r18 = [r14], 8
    ;;
    ld8 r19 = [r14], 8
    ;;
    ld8 r20 = [r14], 8
    ;;
    ld8 r21 = [r14], 8
    ;;
    ld8 r22 = [r14], 8
    ;;
    ld8 r23 = [r14], 8
    ;;
    ld8 r24 = [r14], 8
    ;;
    ld8 r25 = [r14], 8
    ;;
    ld8 r26 = [r14], 8
    ;;
    ld8 r27 = [r14], 8
    ;;
    ld8 r28 = [r14], 8
    ;;
    ld8 r29 = [r14], 8
    ;;
    ld8 r30 = [r14], 8
    ;;
    ld8 r31 = [r14], 8
    ;;
    bsw.0
    ;;

    /* Restore unbanked r1..r15 (still in bank 0, so r20/r21 are safe!). */
    adds r21 = TF_R(1), r20
    ;;
    ld8 r1 = [r21], 8
    ;;
    ld8 r2 = [r21], 8
    ;;
    ld8 r3 = [r21], 8
    ;;
    ld8 r4 = [r21], 8
    ;;
    ld8 r5 = [r21], 8
    ;;
    ld8 r6 = [r21], 8
    ;;
    ld8 r7 = [r21], 8
    ;;
    ld8 r8 = [r21], 8
    ;;
    ld8 r9 = [r21], 8
    ;;
    ld8 r10 = [r21], 8
    ;;
    ld8 r11 = [r21], 8
    ;;
    ld8 r12 = [r21], 8
    ;;
    ld8 r13 = [r21], 8
    ;;
    ld8 r14 = [r21], 8
    ;;
    ld8 r15 = [r21], 8
    ;;

    rfi
    ;;
    .endp hal_enter_user_mode_asm
    .size hal_enter_user_mode_asm, . - hal_enter_user_mode_asm
