/* PowerPC 64-bit Book-E (e5500 / e6500) IVPR/IVOR vectors and trap entry/exit */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.vectors, "ax"
.balign 65536
.global hal_booke_vectors
hal_booke_vectors:

.macro BOOKE_VEC name, id
.balign 16
.global \name
\name:
    mtsprg  0, %r0
    mfctr   %r0
    mtsprg  1, %r0
    mtsprg  3, %r3
    li      %r3, \id
    b       hal_trap_common
.endm

BOOKE_VEC hal_vec_mchk,    0x0100
BOOKE_VEC hal_vec_dsi,     0x0200
BOOKE_VEC hal_vec_isi,     0x0300
BOOKE_VEC hal_vec_ext,     0x0400
BOOKE_VEC hal_vec_align,   0x0500
BOOKE_VEC hal_vec_prog,    0x0600
BOOKE_VEC hal_vec_fpu,     0x0700
BOOKE_VEC hal_vec_sc,      0x0800
BOOKE_VEC hal_vec_dec,     0x0A00
BOOKE_VEC hal_vec_dtlb,    0x0D00
BOOKE_VEC hal_vec_itlb,    0x0E00
BOOKE_VEC hal_vec_debug,   0x0F00
BOOKE_VEC hal_vec_altivec, 0x2000

.section .text, "ax"
.global hal_enter_user_mode_asm

/*
 * TrapFrame64 layout (40 * 8 = 320 bytes, 16-byte aligned):
 *   0..248:  r0..r31
 *   256:     lr
 *   264:     ctr
 *   272:     cr
 *   280:     xer
 *   288:     srr0
 *   296:     srr1
 *   304:     vector
 */
hal_trap_common:
    mfcr    %r0
    mtctr   %r0
    mfsrr1  %r0
    andi.   %r0, %r0, 0x4000        /* MSR.PR (user mode) */
    mr      %r0, %r1
    beq     .Lfrom_super
    mfsprg  %r1, 2                  /* kernel trap stack top */
.Lfrom_super:
    addi    %r1, %r1, -320

    std     %r0, 8(%r1)             /* r1 (old sp) */
    mfctr   %r0
    std     %r0, 272(%r1)           /* cr */
    mfsprg  %r0, 0
    std     %r0, 0(%r1)             /* r0 */
    std     %r2, 16(%r1)            /* r2 */
    mfsprg  %r0, 3
    std     %r0, 24(%r1)            /* r3 */
    std     %r3, 304(%r1)           /* vector */

    std     %r4,  32(%r1)
    std     %r5,  40(%r1)
    std     %r6,  48(%r1)
    std     %r7,  56(%r1)
    std     %r8,  64(%r1)
    std     %r9,  72(%r1)
    std     %r10, 80(%r1)
    std     %r11, 88(%r1)
    std     %r12, 96(%r1)
    std     %r13, 104(%r1)
    std     %r14, 112(%r1)
    std     %r15, 120(%r1)
    std     %r16, 128(%r1)
    std     %r17, 136(%r1)
    std     %r18, 144(%r1)
    std     %r19, 152(%r1)
    std     %r20, 160(%r1)
    std     %r21, 168(%r1)
    std     %r22, 176(%r1)
    std     %r23, 184(%r1)
    std     %r24, 192(%r1)
    std     %r25, 200(%r1)
    std     %r26, 208(%r1)
    std     %r27, 216(%r1)
    std     %r28, 224(%r1)
    std     %r29, 232(%r1)
    std     %r30, 240(%r1)
    std     %r31, 248(%r1)

    mflr    %r0
    std     %r0, 256(%r1)
    mfsprg  %r0, 1
    std     %r0, 264(%r1)
    mfxer   %r0
    std     %r0, 280(%r1)
    mfsrr0  %r0
    std     %r0, 288(%r1)
    mfsrr1  %r0
    std     %r0, 296(%r1)

    lis     %r2, .TOC.@ha
    addi    %r2, %r2, .TOC.@l
    clrldi  %r2, %r2, 32
    mr      %r31, %r1
    mr      %r3, %r1
    addi    %r1, %r31, -32
    li      %r0, 0
    std     %r0, 0(%r1)
    bl      hal_trap_handler
    nop
    mr      %r1, %r31

    ld      %r0, 256(%r1)
    mtlr    %r0
    ld      %r0, 264(%r1)
    mtctr   %r0
    ld      %r0, 272(%r1)
    mtcr    %r0
    ld      %r0, 280(%r1)
    mtxer   %r0
    ld      %r0, 288(%r1)
    mtsrr0  %r0
    ld      %r0, 296(%r1)
    mtsrr1  %r0

    ld      %r0,  0(%r1)
    ld      %r2,  16(%r1)
    ld      %r3,  24(%r1)
    ld      %r4,  32(%r1)
    ld      %r5,  40(%r1)
    ld      %r6,  48(%r1)
    ld      %r7,  56(%r1)
    ld      %r8,  64(%r1)
    ld      %r9,  72(%r1)
    ld      %r10, 80(%r1)
    ld      %r11, 88(%r1)
    ld      %r12, 96(%r1)
    ld      %r13, 104(%r1)
    ld      %r14, 112(%r1)
    ld      %r15, 120(%r1)
    ld      %r16, 128(%r1)
    ld      %r17, 136(%r1)
    ld      %r18, 144(%r1)
    ld      %r19, 152(%r1)
    ld      %r20, 160(%r1)
    ld      %r21, 168(%r1)
    ld      %r22, 176(%r1)
    ld      %r23, 184(%r1)
    ld      %r24, 192(%r1)
    ld      %r25, 200(%r1)
    ld      %r26, 208(%r1)
    ld      %r27, 216(%r1)
    ld      %r28, 224(%r1)
    ld      %r29, 232(%r1)
    ld      %r30, 240(%r1)
    ld      %r31, 248(%r1)
    ld      %r1,  8(%r1)
    rfi

/* [[noreturn]] void hal_enter_user_mode_asm(const TrapFrame* frame) */
hal_enter_user_mode_asm:
    mr      %r31, %r3
    ld      %r0, 256(%r31)
    mtlr    %r0
    ld      %r0, 264(%r31)
    mtctr   %r0
    ld      %r0, 272(%r31)
    mtcr    %r0
    ld      %r0, 280(%r31)
    mtxer   %r0
    ld      %r0, 288(%r31)
    mtsrr0  %r0
    ld      %r0, 296(%r31)
    mtsrr1  %r0

    ld      %r0,  0(%r31)
    ld      %r1,  8(%r31)
    ld      %r2,  16(%r31)
    ld      %r3,  24(%r31)
    ld      %r4,  32(%r31)
    ld      %r5,  40(%r31)
    ld      %r6,  48(%r31)
    ld      %r7,  56(%r31)
    ld      %r8,  64(%r31)
    ld      %r9,  72(%r31)
    ld      %r10, 80(%r31)
    ld      %r11, 88(%r31)
    ld      %r12, 96(%r31)
    ld      %r13, 104(%r31)
    ld      %r14, 112(%r31)
    ld      %r15, 120(%r31)
    ld      %r16, 128(%r31)
    ld      %r17, 136(%r31)
    ld      %r18, 144(%r31)
    ld      %r19, 152(%r31)
    ld      %r20, 160(%r31)
    ld      %r21, 168(%r31)
    ld      %r22, 176(%r31)
    ld      %r23, 184(%r31)
    ld      %r24, 192(%r31)
    ld      %r25, 200(%r31)
    ld      %r26, 208(%r31)
    ld      %r27, 216(%r31)
    ld      %r28, 224(%r31)
    ld      %r29, 232(%r31)
    ld      %r30, 240(%r31)
    ld      %r31, 248(%r31)
    rfi
