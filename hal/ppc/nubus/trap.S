/* NuBus Power Macintosh (601 + 603/603e) exception vectors, 603 SW TLB miss, and user entry */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text, "ax"

.global hal_vec_dsi
.global hal_vec_isi
.global hal_vec_ext
.global hal_vec_prog
.global hal_vec_dec
.global hal_vec_sc
.global hal_vec_trace
.global hal_enter_user_mode_asm
.global hal_603_itlb_miss
.global hal_603_itlb_miss_end
.global hal_603_dlb_miss
.global hal_603_dlb_miss_end
.global hal_603_dsb_miss
.global hal_603_dsb_miss_end

/*
 * TrapFrame layout (40 * 4 = 160 bytes, 16-byte aligned):
 *   0..124:  r0..r31
 *   128:     lr
 *   132:     ctr
 *   136:     cr
 *   140:     xer
 *   144:     srr0
 *   148:     srr1
 *   152:     vector
 */
hal_vec_dsi:
    mtsprg 3, %r3
    li %r3, 0x300
    b hal_trap_common

hal_vec_isi:
    mtsprg 3, %r3
    li %r3, 0x400
    b hal_trap_common

hal_vec_ext:
    mtsprg 3, %r3
    li %r3, 0x500
    b hal_trap_common

hal_vec_prog:
    mtsprg 3, %r3
    li %r3, 0x700
    b hal_trap_common

hal_vec_dec:
    mtsprg 3, %r3
    li %r3, 0x900
    b hal_trap_common

hal_vec_sc:
    mtsprg 3, %r3
    li %r3, 0xC00
    b hal_trap_common

hal_vec_trace:
    mtsprg 3, %r3
    li %r3, 0xD00
    b hal_trap_common

hal_trap_common:
    mfcr %r0
    mtctr %r0
    mfsrr1 %r0
    andi. %r0, %r0, 0x4000
    mr %r0, %r1
    beq .Lfrom_super
    mfsprg %r1, 2
    b .Lhave_sp
.Lfrom_super:
    rlwinm %r1, %r1, 0, 2, 31
.Lhave_sp:
    subi %r1, %r1, 160

    stw %r0, 4(%r1)
    mfctr %r0
    stw %r0, 136(%r1)
    mfsprg %r0, 0
    stw %r0, 0(%r1)
    stw %r2, 8(%r1)
    mfsprg %r0, 3
    stw %r0, 12(%r1)
    stw %r3, 152(%r1)

    stw %r4,  16(%r1)
    stw %r5,  20(%r1)
    stw %r6,  24(%r1)
    stw %r7,  28(%r1)
    stw %r8,  32(%r1)
    stw %r9,  36(%r1)
    stw %r10, 40(%r1)
    stw %r11, 44(%r1)
    stw %r12, 48(%r1)
    stw %r13, 52(%r1)
    stw %r14, 56(%r1)
    stw %r15, 60(%r1)
    stw %r16, 64(%r1)
    stw %r17, 68(%r1)
    stw %r18, 72(%r1)
    stw %r19, 76(%r1)
    stw %r20, 80(%r1)
    stw %r21, 84(%r1)
    stw %r22, 88(%r1)
    stw %r23, 92(%r1)
    stw %r24, 96(%r1)
    stw %r25, 100(%r1)
    stw %r26, 104(%r1)
    stw %r27, 108(%r1)
    stw %r28, 112(%r1)
    stw %r29, 116(%r1)
    stw %r30, 120(%r1)
    stw %r31, 124(%r1)

    mflr %r0
    stw %r0, 128(%r1)
    mfsprg %r0, 1
    stw %r0, 132(%r1)
    mfxer %r0
    stw %r0, 140(%r1)
    mfsrr0 %r0
    stw %r0, 144(%r1)
    mfsrr1 %r0
    stw %r0, 148(%r1)

    oris %r3, %r1, 0xC000
    mfmsr %r4
    ori %r4, %r4, 0x0030         /* IR | DR */
    mtsrr1 %r4
    lis %r5, .Lcall_c@ha
    addi %r5, %r5, .Lcall_c@l
    mtsrr0 %r5
    sync
    rfi

.Lcall_c:
    mr %r31, %r3
    subi %r1, %r31, 16
    li %r0, 0
    stw %r0, 0(%r1)
    bl hal_trap_handler
    mr %r1, %r31

    lwz %r0, 128(%r1)
    mtlr %r0
    lwz %r0, 132(%r1)
    mtctr %r0
    lwz %r0, 136(%r1)
    mtcr %r0
    lwz %r0, 140(%r1)
    mtxer %r0
    lwz %r0, 144(%r1)
    mtsrr0 %r0
    lwz %r0, 148(%r1)
    mtsrr1 %r0

    lwz %r2,   8(%r1)
    lwz %r3,  12(%r1)
    lwz %r4,  16(%r1)
    lwz %r5,  20(%r1)
    lwz %r6,  24(%r1)
    lwz %r7,  28(%r1)
    lwz %r8,  32(%r1)
    lwz %r9,  36(%r1)
    lwz %r10, 40(%r1)
    lwz %r11, 44(%r1)
    lwz %r12, 48(%r1)
    lwz %r13, 52(%r1)
    lwz %r14, 56(%r1)
    lwz %r15, 60(%r1)
    lwz %r16, 64(%r1)
    lwz %r17, 68(%r1)
    lwz %r18, 72(%r1)
    lwz %r19, 76(%r1)
    lwz %r20, 80(%r1)
    lwz %r21, 84(%r1)
    lwz %r22, 88(%r1)
    lwz %r23, 92(%r1)
    lwz %r24, 96(%r1)
    lwz %r25, 100(%r1)
    lwz %r26, 104(%r1)
    lwz %r27, 108(%r1)
    lwz %r28, 112(%r1)
    lwz %r29, 116(%r1)
    lwz %r30, 120(%r1)
    lwz %r31, 124(%r1)
    lwz %r0,   0(%r1)
    lwz %r1,   4(%r1)
    sync
    rfi

hal_enter_user_mode_asm:
    mtsrr0 %r3
    mtsrr1 %r6
    mr %r1, %r4
    mr %r3, %r5
    sync
    rfi

/* =========================================================================
 * PowerPC 603 / 603e Software TLB Miss Handlers (copied directly to 0x1000/0x1100/0x1200)
 * Executed in real mode with MSR[TGPR]=1 (temporary r0..r3, CR0 saved in SRR1[0:3]).
 * ========================================================================= */
.balign 4
hal_603_itlb_miss:
    mfspr   %r2, 978            /* HASH1 */
    mfspr   %r1, 981            /* ICMP */
    addi    %r2, %r2, -8
    li      %r0, 8
1:
    lwzu    %r3, 8(%r2)
    cmpw    %r3, %r1
    beq     3f
    addi    %r0, %r0, -1
    cmpwi   %r0, 0
    bne     1b
    andi.   %r3, %r1, 0x40
    bne     4f
    ori     %r1, %r1, 0x40
    mfspr   %r2, 979            /* HASH2 */
    addi    %r2, %r2, -8
    li      %r0, 8
    b       1b
3:
    lwz     %r3, 4(%r2)         /* PTE1 */
    mtspr   982, %r3            /* RPA */
    mfspr   %r3, 980            /* IMISS */
    tlbli   %r3
    mfsrr1  %r3
    mtcrf   0x80, %r3
    rfi
4:
    mfsrr1  %r3
    mtcrf   0x80, %r3
    rlwinm  %r3, %r3, 0, 16, 31
    oris    %r3, %r3, 0x4000    /* ISI page fault */
    mtsrr1  %r3
    mfmsr   %r0
    xoris   %r0, %r0, 0x0002    /* clear MSR[TGPR] */
    mtmsr   %r0
    isync
    ba      0x400
hal_603_itlb_miss_end:

.balign 4
hal_603_dlb_miss:
    mfspr   %r2, 978            /* HASH1 */
    mfspr   %r1, 977            /* DCMP */
    addi    %r2, %r2, -8
    li      %r0, 8
1:
    lwzu    %r3, 8(%r2)
    cmpw    %r3, %r1
    beq     3f
    addi    %r0, %r0, -1
    cmpwi   %r0, 0
    bne     1b
    andi.   %r3, %r1, 0x40
    bne     4f
    ori     %r1, %r1, 0x40
    mfspr   %r2, 979            /* HASH2 */
    addi    %r2, %r2, -8
    li      %r0, 8
    b       1b
3:
    lwz     %r3, 4(%r2)
    mtspr   982, %r3            /* RPA */
    mfspr   %r3, 976            /* DMISS */
    tlbld   %r3
    mfsrr1  %r3
    mtcrf   0x80, %r3
    rfi
4:
    mfsrr1  %r3
    mtcrf   0x80, %r3
    mfspr   %r0, 976            /* DMISS -> DAR */
    mtdar   %r0
    lis     %r0, 0x4000         /* DSISR: translation not found */
    mtdsisr %r0
    mfmsr   %r0
    xoris   %r0, %r0, 0x0002
    mtmsr   %r0
    isync
    ba      0x300
hal_603_dlb_miss_end:

.balign 4
hal_603_dsb_miss:
    mfspr   %r2, 978            /* HASH1 */
    mfspr   %r1, 977            /* DCMP */
    addi    %r2, %r2, -8
    li      %r0, 8
1:
    lwzu    %r3, 8(%r2)
    cmpw    %r3, %r1
    beq     3f
    addi    %r0, %r0, -1
    cmpwi   %r0, 0
    bne     1b
    andi.   %r3, %r1, 0x40
    bne     4f
    ori     %r1, %r1, 0x40
    mfspr   %r2, 979            /* HASH2 */
    addi    %r2, %r2, -8
    li      %r0, 8
    b       1b
3:
    lwz     %r3, 4(%r2)
    /* Check write permission: PP==3 is read-only -> forward protection fault (CoW) to DSI! */
    andi.   %r0, %r3, 3
    cmpwi   %r0, 3
    beq     5f
    ori     %r3, %r3, 0x80      /* set C (changed) bit */
    stw     %r3, 4(%r2)
    mtspr   982, %r3            /* RPA */
    mfspr   %r3, 976            /* DMISS */
    tlbld   %r3
    mfsrr1  %r3
    mtcrf   0x80, %r3
    rfi
5:
    mfsrr1  %r3
    mtcrf   0x80, %r3
    mfspr   %r0, 976
    mtdar   %r0
    lis     %r0, 0x0A00         /* DSISR: protection + store */
    mtdsisr %r0
    mfmsr   %r0
    xoris   %r0, %r0, 0x0002
    mtmsr   %r0
    isync
    ba      0x300
4:
    mfsrr1  %r3
    mtcrf   0x80, %r3
    mfspr   %r0, 976
    mtdar   %r0
    lis     %r0, 0x4200         /* DSISR: translation not found + store */
    mtdsisr %r0
    mfmsr   %r0
    xoris   %r0, %r0, 0x0002
    mtmsr   %r0
    isync
    ba      0x300
hal_603_dsb_miss_end:
