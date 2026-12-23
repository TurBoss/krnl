/* PowerPC 32-bit PReP (IBM 40p / Motorola PowerStack) boot entry */
/* Supports both OpenBIOS/QEMU -kernel (ELF with OF + residual) and type 0x41 PReP partition boot. */
/* Based on René Rebe's arch/powerpc/boot/prep-head.S. */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .data
.balign 8
.globl hal_bootargs
hal_bootargs:
    .space 256
.globl prep_of_model
prep_of_model:
    .space 64
.globl prep_of_mem_reg
prep_of_mem_reg:
    .long 0, 0, 0, 0
.globl prep_of_tb_hz
prep_of_tb_hz:
    .long 0
.globl prep_residual_len
prep_residual_len:
    .long 0
.balign 16
.globl prep_residual_copy
prep_residual_copy:
    .space 32768

of_finddevice_name: .asciz "finddevice"
of_child_name:      .asciz "child"
of_getprop_name:    .asciz "getprop"
of_root_name:       .asciz "/"
of_chosen_name:     .asciz "/chosen"
of_memory_name:     .asciz "/memory"
of_memory0_name:    .asciz "/memory@0"
of_cpus_name:       .asciz "/cpus"
of_model_prop:      .asciz "model"
of_bootargs_prop:   .asciz "bootargs"
of_reg_prop:        .asciz "reg"
of_tb_prop:         .asciz "timebase-frequency"

.section .text.boot, "ax"
.global _start

_start:
    /* r28 = delta = runtime(&_start) - link(&_start) */
    bl      .Lpic_here
.Lpic_here:
    mflr    %r28
    lis     %r29, .Lpic_here@ha
    addi    %r29, %r29, .Lpic_here@l
    subf    %r28, %r29, %r28

    mr      %r30, %r3               /* r30 = firmware PReP residual data pointer (or 0) */
    mr      %r31, %r5               /* r31 = Open Firmware entry (or 0) */

    /*
     * Copy PReP residual data while still in firmware's MMU state (OpenBIOS on
     * QEMU 40p enters translated with residual data in its virtually mapped heap).
     */
    cmplwi  %r30, 0
    beq     .Lno_residual
    lwz     %r6, 0(%r30)            /* residual_length */
    cmplwi  %r6, 504                /* offsetof(struct prep_residual, total_memory) */
    blt     .Lno_residual
    lis     %r7, 0x0010             /* sanity limit 1 MiB */
    cmplw   %r6, %r7
    bgt     .Lno_residual
    lis     %r7, 0
    ori     %r7, %r7, 32768         /* cap copy to sizeof(prep_residual_copy) */
    cmplw   %r6, %r7
    ble     .Lres_len_ok
    mr      %r6, %r7
.Lres_len_ok:
    lis     %r4, prep_residual_len@ha
    addi    %r4, %r4, prep_residual_len@l
    add     %r4, %r4, %r28
    stw     %r6, 0(%r4)

    lis     %r4, prep_residual_copy@ha
    addi    %r4, %r4, prep_residual_copy@l
    add     %r4, %r4, %r28
    mtctr   %r6
    addi    %r7, %r30, -1
    addi    %r8, %r4, -1
.Lcopy_res:
    lbzu    %r0, 1(%r7)
    stbu    %r0, 1(%r8)
    bdnz    .Lcopy_res
.Lno_residual:

    /* Query Open Firmware properties if r5 looks like a valid OF client entry */
    cmplwi  %r31, 0
    beq     .Lno_of
    andi.   %r0, %r31, 3
    bne     .Lno_of

    stwu    %r1, -96(%r1)

    /* 1. Root "/": model -> prep_of_model */
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_root_name@ha; addi %r4, %r4, of_root_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r27, 32(%r1)
    cmpwi   %r27, -1
    beq     .Ltry_chosen
    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r27, 28(%r1)
    lis     %r4, of_model_prop@ha; addi %r4, %r4, of_model_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, prep_of_model@ha; addi %r4, %r4, prep_of_model@l; add %r4, %r4, %r28
    stw     %r4, 36(%r1)
    li      %r4, 63; stw %r4, 40(%r1); li %r4, 0; stw %r4, 44(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl

.Ltry_chosen:
    /* 2. "/chosen": bootargs -> hal_bootargs */
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_chosen_name@ha; addi %r4, %r4, of_chosen_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r27, 32(%r1)
    cmpwi   %r27, -1
    beq     .Ltry_mem
    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r27, 28(%r1)
    lis     %r4, of_bootargs_prop@ha; addi %r4, %r4, of_bootargs_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, hal_bootargs@ha; addi %r4, %r4, hal_bootargs@l; add %r4, %r4, %r28
    stw     %r4, 36(%r1)
    li      %r4, 255; stw %r4, 40(%r1); li %r4, 0; stw %r4, 44(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl

.Ltry_mem:
    /* 3. "/memory" or "/memory@0": reg -> prep_of_mem_reg */
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_memory_name@ha; addi %r4, %r4, of_memory_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r27, 32(%r1)
    cmpwi   %r27, -1
    bne     .Lgot_mem
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_memory0_name@ha; addi %r4, %r4, of_memory0_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r27, 32(%r1)
    cmpwi   %r27, -1
    beq     .Ltry_cpu
.Lgot_mem:
    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r27, 28(%r1)
    lis     %r4, of_reg_prop@ha; addi %r4, %r4, of_reg_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, prep_of_mem_reg@ha; addi %r4, %r4, prep_of_mem_reg@l; add %r4, %r4, %r28
    stw     %r4, 36(%r1)
    li      %r4, 16; stw %r4, 40(%r1); li %r4, 0; stw %r4, 44(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl

.Ltry_cpu:
    /* 4. "/cpus" -> child -> timebase-frequency -> prep_of_tb_hz */
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_cpus_name@ha; addi %r4, %r4, of_cpus_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r27, 32(%r1)
    cmpwi   %r27, -1
    beq     .Lof_done
    lis     %r4, of_child_name@ha; addi %r4, %r4, of_child_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    stw     %r27, 28(%r1)
    li      %r4, 0; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r27, 32(%r1)
    cmplwi  %r27, 0
    beq     .Lof_done
    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r27, 28(%r1)
    lis     %r4, of_tb_prop@ha; addi %r4, %r4, of_tb_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, prep_of_tb_hz@ha; addi %r4, %r4, prep_of_tb_hz@l; add %r4, %r4, %r28
    stw     %r4, 36(%r1)
    li      %r4, 4; stw %r4, 40(%r1); li %r4, 0; stw %r4, 44(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl

.Lof_done:
    addi    %r1, %r1, 96
.Lno_of:
    /*
     * Enter real mode at runtime physical address.
     * Note: OpenBIOS may run us with 1:1 virtual == physical in low RAM, so
     * runtime address + delta works directly once IR/DR are cleared.
     */
    mfmsr   %r3
    rlwinm  %r3, %r3, 0, 17, 15     /* clear EE */
    rlwinm  %r3, %r3, 0, 28, 25     /* clear IR, DR */
    rlwinm  %r3, %r3, 0, 26, 24     /* clear IP */
    mtsrr1  %r3
    lis     %r4, .Lreal_mode@ha
    addi    %r4, %r4, .Lreal_mode@l
    add     %r4, %r4, %r28
    mtsrr0  %r4
    sync
    rfi

.Lreal_mode:
    /* Self-relocate [ _start .. _bss_start ) to physical 0x01000000 if loaded elsewhere */
    lis     %r6, _start@ha
    addi    %r6, %r6, _start@l
    add     %r8, %r6, %r28          /* r8 = current load address */
    rlwinm  %r6, %r6, 0, 2, 31      /* r6 = target physical 0x01000000 */
    cmplw   %r8, %r6
    beq     .Lrelocated

    lis     %r6, .Ltramp_start@ha; addi %r6, %r6, .Ltramp_start@l; add %r6, %r6, %r28
    lis     %r7, .Ltramp_end@ha;   addi %r7, %r7, .Ltramp_end@l;   add %r7, %r7, %r28
    li      %r8, 0x4000
.Lcopy_tramp:
    cmplw   %r6, %r7
    bge     .Lrun_tramp
    lwz     %r0, 0(%r6)
    stw     %r0, 0(%r8)
    dcbf    0, %r8; sync; icbi 0, %r8
    addi    %r6, %r6, 4; addi %r8, %r8, 4
    b       .Lcopy_tramp
.Lrun_tramp:
    sync; isync
    lis     %r6, _start@ha; addi %r6, %r6, _start@l; add %r8, %r6, %r28; rlwinm %r6, %r6, 0, 2, 31
    lis     %r7, _bss_start@ha; addi %r7, %r7, _bss_start@l; rlwinm %r7, %r7, 0, 2, 31
    lis     %r9, .Lrelocated@ha; addi %r9, %r9, .Lrelocated@l; rlwinm %r9, %r9, 0, 2, 31
    li      %r10, 0x4000; mtctr %r10; bctr

.Ltramp_start:
    subf    %r11, %r6, %r7
    cmplw   %r8, %r6
    blt     .Ltramp_bwd
    mr      %r10, %r6
.Ltramp_fwd:
    cmplw   %r10, %r7; bge .Ltramp_flush
    lwz     %r0, 0(%r8); stw %r0, 0(%r10)
    addi    %r8, %r8, 4; addi %r10, %r10, 4
    b       .Ltramp_fwd
.Ltramp_bwd:
    add     %r8, %r8, %r11; mr %r10, %r7
.Ltramp_bwd_loop:
    cmplw   %r10, %r6; ble .Ltramp_flush
    addi    %r8, %r8, -4; addi %r10, %r10, -4
    lwz     %r0, 0(%r8); stw %r0, 0(%r10)
    b       .Ltramp_bwd_loop
.Ltramp_flush:
    mr      %r10, %r6
.Ltramp_flush_loop:
    cmplw   %r10, %r7; bge .Ltramp_go
    dcbf    0, %r10; sync; icbi 0, %r10
    addi    %r10, %r10, 32
    b       .Ltramp_flush_loop
.Ltramp_go:
    sync; isync; mtctr %r9; bctr
.Ltramp_end:

.Lrelocated:
    /* Clear BSS (physical addresses) */
    lis     %r6, _bss_start@ha; addi %r6, %r6, _bss_start@l; rlwinm %r6, %r6, 0, 2, 31
    lis     %r7, _bss_end@ha;   addi %r7, %r7, _bss_end@l;   rlwinm %r7, %r7, 0, 2, 31
    li      %r0, 0
.Lbss_loop:
    cmplw   %r6, %r7
    bge     .Lbss_done
    stw     %r0, 0(%r6)
    addi    %r6, %r6, 4
    b       .Lbss_loop
.Lbss_done:
    /* Clear all BATs, then set IBAT0/DBAT0: 0x40000000 -> 0x00000000 (256 MiB RAM, Supv RW) */
    li      %r0, 0
    mtibatu 0, %r0; mtibatu 1, %r0; mtibatu 2, %r0; mtibatu 3, %r0
    mtdbatu 0, %r0; mtdbatu 1, %r0; mtdbatu 2, %r0; mtdbatu 3, %r0
    isync

    lis     %r4, 0x4000
    ori     %r4, %r4, 0x1FFE        /* BEPI=0x4000, BL=256MiB (0x7FF), Vs=1, Vp=0 */
    li      %r5, 0x0002             /* BRPN=0x0000, WIMG=0000, PP=RW */
    mtibatl 0, %r5; mtibatu 0, %r4
    mtdbatl 0, %r5; mtdbatu 0, %r4
    isync

    /* Switch to virtual 0x41000000+ with IR|DR|FP enabled */
    lis     %r1, _stack_top@ha
    addi    %r1, %r1, _stack_top@l
    subi    %r1, %r1, 16
    li      %r0, 0
    stw     %r0, 0(%r1)

    li      %r4, 0x2030             /* MSR_FP | MSR_IR | MSR_DR */
    mtsrr1  %r4
    lis     %r5, .Lvirt_entry@ha
    addi    %r5, %r5, .Lvirt_entry@l
    mtsrr0  %r5
    sync
    rfi

.Lvirt_entry:
    mr      %r3, %r31               /* pass OF entry (or 0) */
    bl      hal_main
.Lhalt:
    b       .Lhalt
