/* PowerPC 32-bit CHRP Open Firmware / VOF / GRUB2 boot entry */
/* Queries IEEE 1275 OF for model, bootargs, memory, timebase, and PCI ISA I/O range before leaving OF. */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .data
.balign 8
.globl hal_bootargs
hal_bootargs:
    .space 256
.globl chrp_of_model
chrp_of_model:
    .space 64
.globl chrp_of_mem_reg
chrp_of_mem_reg:
    .long 0, 0, 0, 0
.globl chrp_of_tb_hz
chrp_of_tb_hz:
    .long 0
.globl chrp_of_pci_model
chrp_of_pci_model:
    .space 64
.globl chrp_of_pci_ranges
chrp_of_pci_ranges:
    .space 128
.globl chrp_of_pci_ranges_len
chrp_of_pci_ranges_len:
    .long 0

of_finddevice_name: .asciz "finddevice"
of_child_name:      .asciz "child"
of_peer_name:       .asciz "peer"
of_getprop_name:    .asciz "getprop"
of_root_name:       .asciz "/"
of_chosen_name:     .asciz "/chosen"
of_memory_name:     .asciz "/memory"
of_memory0_name:    .asciz "/memory@0"
of_cpus_name:       .asciz "/cpus"
of_pci8_name:       .asciz "/pci@80000000"
of_pcic_name:       .asciz "/pci@c0000000"
of_model_prop:      .asciz "model"
of_bootargs_prop:   .asciz "bootargs"
of_reg_prop:        .asciz "reg"
of_tb_prop:         .asciz "timebase-frequency"
of_ranges_prop:     .asciz "ranges"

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

    /* Save OF entry in r31; skip OF calls if null or unaligned */
    mr      %r31, %r5
    cmplwi  %r31, 0
    beq     .Lno_of
    andi.   %r0, %r31, 3
    bne     .Lno_of

    /* Allocate OF call frame on OF stack */
    stwu    %r1, -96(%r1)

    /* Helper macro-like inline sequence: finddevice(path) -> r30 */
    /* 1. Root "/": model -> chrp_of_model */
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_root_name@ha; addi %r4, %r4, of_root_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r30, 32(%r1)
    cmpwi   %r30, -1
    beq     .Ltry_chosen
    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r30, 28(%r1)
    lis     %r4, of_model_prop@ha; addi %r4, %r4, of_model_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, chrp_of_model@ha; addi %r4, %r4, chrp_of_model@l; add %r4, %r4, %r28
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
    lwz     %r30, 32(%r1)
    cmpwi   %r30, -1
    beq     .Ltry_mem
    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r30, 28(%r1)
    lis     %r4, of_bootargs_prop@ha; addi %r4, %r4, of_bootargs_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, hal_bootargs@ha; addi %r4, %r4, hal_bootargs@l; add %r4, %r4, %r28
    stw     %r4, 36(%r1)
    li      %r4, 255; stw %r4, 40(%r1); li %r4, 0; stw %r4, 44(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl

.Ltry_mem:
    /* 3. "/memory" or "/memory@0": reg -> chrp_of_mem_reg */
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_memory_name@ha; addi %r4, %r4, of_memory_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r30, 32(%r1)
    cmpwi   %r30, -1
    bne     .Lgot_mem
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_memory0_name@ha; addi %r4, %r4, of_memory0_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r30, 32(%r1)
    cmpwi   %r30, -1
    beq     .Ltry_cpu
.Lgot_mem:
    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r30, 28(%r1)
    lis     %r4, of_reg_prop@ha; addi %r4, %r4, of_reg_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, chrp_of_mem_reg@ha; addi %r4, %r4, chrp_of_mem_reg@l; add %r4, %r4, %r28
    stw     %r4, 36(%r1)
    li      %r4, 16; stw %r4, 40(%r1); li %r4, 0; stw %r4, 44(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl

.Ltry_cpu:
    /* 4. "/cpus" -> child -> timebase-frequency -> chrp_of_tb_hz */
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_cpus_name@ha; addi %r4, %r4, of_cpus_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r30, 32(%r1)
    cmpwi   %r30, -1
    beq     .Ltry_pci
    lis     %r4, of_child_name@ha; addi %r4, %r4, of_child_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    stw     %r30, 28(%r1)
    li      %r4, 0; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r30, 32(%r1)
    cmplwi  %r30, 0
    beq     .Ltry_pci
    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r30, 28(%r1)
    lis     %r4, of_tb_prop@ha; addi %r4, %r4, of_tb_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, chrp_of_tb_hz@ha; addi %r4, %r4, chrp_of_tb_hz@l; add %r4, %r4, %r28
    stw     %r4, 36(%r1)
    li      %r4, 4; stw %r4, 40(%r1); li %r4, 0; stw %r4, 44(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl

.Ltry_pci:
    /* 5. "/pci@80000000" (IBM 7043-150 / Pegasos2 PCI1) or "/pci@c0000000": model & ranges */
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_pci8_name@ha; addi %r4, %r4, of_pci8_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r30, 32(%r1)
    cmpwi   %r30, -1
    bne     .Lgot_pci
    lis     %r4, of_finddevice_name@ha; addi %r4, %r4, of_finddevice_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 1; stw %r4, 20(%r1); stw %r4, 24(%r1)
    lis     %r4, of_pcic_name@ha; addi %r4, %r4, of_pcic_name@l; add %r4, %r4, %r28
    stw     %r4, 28(%r1)
    li      %r4, -1; stw %r4, 32(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r30, 32(%r1)
    cmpwi   %r30, -1
    beq     .Lof_done
.Lgot_pci:
    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r30, 28(%r1)
    lis     %r4, of_model_prop@ha; addi %r4, %r4, of_model_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, chrp_of_pci_model@ha; addi %r4, %r4, chrp_of_pci_model@l; add %r4, %r4, %r28
    stw     %r4, 36(%r1)
    li      %r4, 63; stw %r4, 40(%r1); li %r4, 0; stw %r4, 44(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl

    lis     %r4, of_getprop_name@ha; addi %r4, %r4, of_getprop_name@l; add %r4, %r4, %r28
    stw     %r4, 16(%r1)
    li      %r4, 4; stw %r4, 20(%r1); li %r4, 1; stw %r4, 24(%r1)
    stw     %r30, 28(%r1)
    lis     %r4, of_ranges_prop@ha; addi %r4, %r4, of_ranges_prop@l; add %r4, %r4, %r28
    stw     %r4, 32(%r1)
    lis     %r4, chrp_of_pci_ranges@ha; addi %r4, %r4, chrp_of_pci_ranges@l; add %r4, %r4, %r28
    stw     %r4, 36(%r1)
    li      %r4, 128; stw %r4, 40(%r1); li %r4, 0; stw %r4, 44(%r1)
    addi    %r3, %r1, 16; mtctr %r31; bctrl
    lwz     %r5, 44(%r1)
    lis     %r4, chrp_of_pci_ranges_len@ha; addi %r4, %r4, chrp_of_pci_ranges_len@l; add %r4, %r4, %r28
    stw     %r5, 0(%r4)

.Lof_done:
    addi    %r1, %r1, 96
.Lno_of:
    mr      %r5, %r31

    /* Enter real mode at runtime physical address */
    mfmsr   %r3
    rlwinm  %r3, %r3, 0, 17, 15     /* clear EE */
    rlwinm  %r3, %r3, 0, 28, 25     /* clear IR, DR */
    rlwinm  %r3, %r3, 0, 26, 24     /* clear IP */
    mtsrr1  %r3
    lis     %r4, .Lreal_mode@ha
    addi    %r4, %r4, .Lreal_mode@l
    add     %r4, %r4, %r28
    mtsrr0  %r4
    rfi

.Lreal_mode:
    /* Self-relocate to 0x01000000 if OF/GRUB2 placed us elsewhere */
    lis     %r6, _start@ha
    addi    %r6, %r6, _start@l
    add     %r8, %r6, %r28
    rlwinm  %r6, %r6, 0, 2, 31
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
    /* Set up IBAT0/DBAT0: [0xC0000000, 0xD0000000) -> [0, 256 MiB) RAM, Supv RW */
    li      %r0, 0
    mtibatu 0, %r0; mtibatl 0, %r0
    mtibatu 1, %r0; mtibatl 1, %r0
    mtibatu 2, %r0; mtibatl 2, %r0
    mtibatu 3, %r0; mtibatl 3, %r0
    mtdbatu 0, %r0; mtdbatl 0, %r0
    mtdbatu 1, %r0; mtdbatl 1, %r0
    mtdbatu 2, %r0; mtdbatl 2, %r0
    mtdbatu 3, %r0; mtdbatl 3, %r0

    lis     %r6, 0xC000
    ori     %r6, %r6, 0x1FFE        /* BL=256M, Vs=1, Vp=0 */
    li      %r7, 0x0002             /* BRPN=0, WIMG=0000, PP=2 */
    mtibatl 0, %r7; mtibatu 0, %r6
    mtdbatl 0, %r7; mtdbatu 0, %r6
    isync

    mfmsr   %r6
    ori     %r6, %r6, 0x0030        /* IR | DR */
    mtsrr1  %r6
    lis     %r6, .Lhi_start@ha
    addi    %r6, %r6, .Lhi_start@l
    mtsrr0  %r6
    rfi

.Lhi_start:
    lis     %r1, _stack_top@ha
    addi    %r1, %r1, _stack_top@l
    li      %r0, 0
    stwu    %r0, -16(%r1)

    lis     %r6, _bss_start@ha
    addi    %r6, %r6, _bss_start@l
    lis     %r7, _bss_end@ha
    addi    %r7, %r7, _bss_end@l
1:
    cmplw   %r6, %r7
    bge     2f
    stw     %r0, 0(%r6)
    addi    %r6, %r6, 4
    b       1b
2:
    mr      %r3, %r5
    bl      hal_main

3:
    b       3b
