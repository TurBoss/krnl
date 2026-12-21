/* IA-64 32 KiB Interruption Vector Table (IVT), SMP Trap Entry/Exit, and FPU Save/Restore */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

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
#define TF_FPU_PA        0x1E8
#define TF_SIZE          0x200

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
 * Common trap entry: PSR.ic=0, PSR.i=0, PSR.bn=0.
 * Bank-0 r16 = vector ID. All other bank-0 r17..r31 are free scratch.
 */
    .section .text, "ax"
    .align 16
    .global ia64_trap_common
    .type ia64_trap_common, @function
    .proc ia64_trap_common
ia64_trap_common:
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
    /* Compute cpu_id = (cr.lid >> 24) & 15 into r31. */
    mov r31 = cr.lid
    ;;
    extr.u r31 = r31, 24, 4
    ;;
    /* Check if interrupted from user mode (CPL == 3, saved ipsr in r18 bits[33:32]). */
    extr.u r26 = r18, 32, 2
    ;;
    cmp.eq p6, p7 = 3, r26
    ;;
    /* Compute g_current_task[cpu] or g_kern_trap_frame[cpu] into r20. */
(p6) shl r27 = r31, 3           /* cpu * 8 */
(p6) movl r21 = g_current_task
(p7) shl r27 = r31, 9           /* cpu * 512 (TF_SIZE) */
(p7) movl r20 = g_kern_trap_frame
    ;;
(p6) add r21 = r21, r27
(p7) add r20 = r20, r27
    ;;
(p6) ld8 r20 = [r21]
    ;;
    cmp.eq p8, p9 = r0, r20
    ;;
(p8) shl r27 = r31, 9
(p8) movl r20 = g_kern_trap_frame
    ;;
(p8) add r20 = r20, r27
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

    /* Save branch registers b0..b7 (r26 = temp; r18,r19,r22..r25 hold saved CRs, r31 = cpu). */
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

    /* Save pr (r17) and original interruption CRs. */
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

    /* Save lower FP registers f2..f31 (480 bytes) into frame->fpu_pa before kernel C++ runs. */
    adds r28 = TF_FPU_PA, r20
    ;;
    ld8 r28 = [r28]
    ;;
    cmp.eq p6, p7 = r0, r28
    ;;
(p6) br.cond.dpnt.few 2f
    ;;
    .irp n, 2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    stf.spill [r28] = f\n, 16
    ;;
    .endr
2:

    /* Switch to per-CPU kernel trap RSE backing store & stack, enable PSR.ic and bank 1. */
    shl r27 = r31, 15           /* cpu * 32 KiB */
    movl r28 = _trap_bsp_bases
    ;;
    add r28 = r28, r27
    ;;
    mov ar.bspstore = r28
    ;;
    mov ar.rnat = r0
    mov r29 = 3                 /* RSC.mode = 3 (enforced lazy) */
    ;;
    mov ar.rsc = r29
    shl r27 = r31, 16           /* cpu * 64 KiB */
    movl r12 = _trap_stack_bases
    movl r1 = __gp
    ;;
    add r12 = r12, r27
    mov r27 = 0xFFF0
    ;;
    add r12 = r12, r27          /* _trap_stack_bases + (cpu + 1) * 64 KiB - 16 */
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
    mov r32 = r8
    ;;
    br.sptk.many hal_enter_user_mode_asm
    ;;
    .endp ia64_trap_common
    .size ia64_trap_common, . - ia64_trap_common

/*
 * [[noreturn]] void hal_enter_user_mode_asm(TrapFrame64* frame)
 */
    .align 16
    .global hal_enter_user_mode_asm
    .type hal_enter_user_mode_asm, @function
    .proc hal_enter_user_mode_asm
hal_enter_user_mode_asm:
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
    mov ar.rsc = r0             /* mode = 0, loadrs = 0 */
    ;;
    loadrs                      /* discard any kernel dirty/clean RSE frames before loading user RSE */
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

    /* Restore lower FP registers f2..f31 (480 bytes) from frame->fpu_pa. */
    adds r28 = TF_FPU_PA, r20
    ;;
    ld8 r28 = [r28]
    ;;
    cmp.eq p6, p7 = r0, r28
    ;;
(p6) br.cond.dpnt.few 3f
    ;;
    .irp n, 2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    ldf.fill f\n = [r28], 16
    ;;
    .endr
3:
    /* Re-restore predicate registers (clobbered by cmp.eq above). */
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

    /* Restore unbanked r1..r15. */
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

/*
 * void ia64_fpu_save(uint8_t* dst) — spills upper f32..f127 (96 * 16 = 1536 bytes) at dst+480
 */
    .align 16
    .global ia64_fpu_save
    .type ia64_fpu_save, @function
    .proc ia64_fpu_save
ia64_fpu_save:
    alloc r2 = ar.pfs, 1, 0, 0, 0
    ;;
    adds r14 = 480, r32
    ;;
    .irp n, 32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63,64,65,66,67,68,69,70,71,72,73,74,75,76,77,78,79,80,81,82,83,84,85,86,87,88,89,90,91,92,93,94,95,96,97,98,99,100,101,102,103,104,105,106,107,108,109,110,111,112,113,114,115,116,117,118,119,120,121,122,123,124,125,126,127
    stf.spill [r14] = f\n, 16
    ;;
    .endr
    br.ret.sptk.many b0
    ;;
    .endp ia64_fpu_save
    .size ia64_fpu_save, . - ia64_fpu_save

/*
 * void ia64_fpu_load(const uint8_t* src) — fills upper f32..f127 (96 * 16 = 1536 bytes) from src+480
 */
    .align 16
    .global ia64_fpu_load
    .type ia64_fpu_load, @function
    .proc ia64_fpu_load
ia64_fpu_load:
    alloc r2 = ar.pfs, 1, 0, 0, 0
    ;;
    adds r14 = 480, r32
    ;;
    .irp n, 32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63,64,65,66,67,68,69,70,71,72,73,74,75,76,77,78,79,80,81,82,83,84,85,86,87,88,89,90,91,92,93,94,95,96,97,98,99,100,101,102,103,104,105,106,107,108,109,110,111,112,113,114,115,116,117,118,119,120,121,122,123,124,125,126,127
    ldf.fill f\n = [r14], 16
    ;;
    .endr
    br.ret.sptk.many b0
    ;;
    .endp ia64_fpu_load
    .size ia64_fpu_load, . - ia64_fpu_load
