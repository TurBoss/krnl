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
