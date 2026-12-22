/* PowerPC 64-bit Mac99 Open Firmware boot entry */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

#include "../../common/ppc_bootargs.S"

.section .text.boot, "ax"
.global _start

/*
 * Entry from OpenBIOS on PowerMac mac99 with PowerPC 970 (64-bit big-endian, ELFv2):
 *   r5 = Open Firmware client interface entry
 */
_start:
    OF_BOOTARGS

    /* Save OpenBIOS entry, stack, and MSR so hal_ofw_call() can flatten the device tree. */
    lis     %r6, hal_ofw_entry@ha
    addi    %r6, %r6, hal_ofw_entry@l
    stw     %r5, 0(%r6)
    stw     %r1, 4(%r6)
    mfmsr   %r7
    stw     %r7, 8(%r6)

    /* Enter clean 64-bit Real Mode: MSR.SF = 1 (bit 63), MSR.ME = 1 (0x1000), EE=IR=DR=IP=0 */
    li      %r3, 1
    sldi    %r3, %r3, 63
    ori     %r3, %r3, 0x1000
    mtsrr1  %r3
    lis     %r4, .Lreal_mode@ha
    addi    %r4, %r4, .Lreal_mode@l
    clrldi  %r4, %r4, 32
    mtsrr0  %r4
    rfid

.Lreal_mode:
    /* Set up ELFv2 TOC pointer (r2 = .TOC.) and 64-bit kernel boot stack */
    lis     %r2, .TOC.@ha
    addi    %r2, %r2, .TOC.@l
    clrldi  %r2, %r2, 32
    lis     %r1, _stack_top@ha
    addi    %r1, %r1, _stack_top@l
    clrldi  %r1, %r1, 32
    li      %r0, 0
    stdu    %r0, -32(%r1)

    /* Zero kernel .bss (8 bytes at a time) while preserving r5 */
    lis     %r6, _bss_start@ha
    addi    %r6, %r6, _bss_start@l
    clrldi  %r6, %r6, 32
    lis     %r7, _bss_end@ha
    addi    %r7, %r7, _bss_end@l
    clrldi  %r7, %r7, 32
1:
    cmpld   %r6, %r7
    bge     2f
    std     %r0, 0(%r6)
    addi    %r6, %r6, 8
    b       1b
2:
    clrldi  %r3, %r5, 32
    bl      hal_main
    nop

3:
    b       3b

/*
 * void hal_ofw_call(uint32_t* args)
 * Trampoline from 64-bit real mode into 32-bit OpenBIOS client interface and back.
 * Only valid during early boot before install_vectors() / init_ppc64_mmu().
 */
.global hal_ofw_call
hal_ofw_call:
    mflr    %r0
    mfcr    %r12
    stdu    %r1, -208(%r1)
    std     %r0,  224(%r1)
    std     %r2,   24(%r1)
    stw     %r12,  32(%r1)
    std     %r14,  40(%r1)
    std     %r15,  48(%r1)
    std     %r16,  56(%r1)
    std     %r17,  64(%r1)
    std     %r18,  72(%r1)
    std     %r19,  80(%r1)
    std     %r20,  88(%r1)
    std     %r21,  96(%r1)
    std     %r22, 104(%r1)
    std     %r23, 112(%r1)
    std     %r24, 120(%r1)
    std     %r25, 128(%r1)
    std     %r26, 136(%r1)
    std     %r27, 144(%r1)
    std     %r28, 152(%r1)
    std     %r29, 160(%r1)
    std     %r30, 168(%r1)
    std     %r31, 176(%r1)

    /* Save 64-bit kernel SP and load OpenBIOS state */
    lis     %r6, hal_ofw_entry@ha
    addi    %r6, %r6, hal_ofw_entry@l
    clrldi  %r6, %r6, 32
    std     %r1, 16(%r6)
    lwz     %r12, 0(%r6)        /* of_entry */
    lwz     %r1,  4(%r6)        /* of_sp */
    lwz     %r7,  8(%r6)        /* of_msr */
    cmplwi  %r12, 0
    beq     .Lofw_back

    /* Switch to OpenBIOS MSR and call of_entry(r3) */
    lis     %r8, .Lofw_enter@ha
    addi    %r8, %r8, .Lofw_enter@l
    clrldi  %r8, %r8, 32
    mtsrr0  %r8
    mtsrr1  %r7
    rfid

.Lofw_enter:
    stwu    %r1, -64(%r1)
    mtctr   %r12
    bctrl
    addi    %r1, %r1, 64

    /* Return to 64-bit Real Mode */
    li      %r4, 1
    sldi    %r4, %r4, 63
    ori     %r4, %r4, 0x1000
    mtsrr1  %r4
    lis     %r5, .Lofw_back@ha
    addi    %r5, %r5, .Lofw_back@l
    clrldi  %r5, %r5, 32
    mtsrr0  %r5
    rfid

.Lofw_back:
    lis     %r6, hal_ofw_entry@ha
    addi    %r6, %r6, hal_ofw_entry@l
    clrldi  %r6, %r6, 32
    ld      %r1, 16(%r6)

    ld      %r14,  40(%r1)
    ld      %r15,  48(%r1)
    ld      %r16,  56(%r1)
    ld      %r17,  64(%r1)
    ld      %r18,  72(%r1)
    ld      %r19,  80(%r1)
    ld      %r20,  88(%r1)
    ld      %r21,  96(%r1)
    ld      %r22, 104(%r1)
    ld      %r23, 112(%r1)
    ld      %r24, 120(%r1)
    ld      %r25, 128(%r1)
    ld      %r26, 136(%r1)
    ld      %r27, 144(%r1)
    ld      %r28, 152(%r1)
    ld      %r29, 160(%r1)
    ld      %r30, 168(%r1)
    ld      %r31, 176(%r1)
    lwz     %r12,  32(%r1)
    ld      %r2,   24(%r1)
    ld      %r0,  224(%r1)
    addi    %r1, %r1, 208
    mtcr    %r12
    mtlr    %r0
    blr

.section .data
.balign 8
hal_ofw_entry: .long 0
hal_ofw_sp:    .long 0
hal_ofw_msr:   .long 0
               .long 0
hal_kern_sp:   .quad 0
