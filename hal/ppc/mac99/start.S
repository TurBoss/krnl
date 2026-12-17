/* PowerPC 32-bit Mac99 Open Firmware boot entry */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

#include "../../common/ppc_bootargs.S"

.section .text.boot, "ax"
.global _start

/*
 * Entry from OpenBIOS on PowerMac mac99 (32-bit big-endian PowerPC):
 *   r5 = Open Firmware client interface entry (saved for reference)
 */
_start:
    OF_BOOTARGS

    /* Disable external interrupts and address translation (enter clean real mode) */
    mfmsr %r3
    rlwinm %r3, %r3, 0, 17, 15   /* clear EE (bit 16) */
    rlwinm %r3, %r3, 0, 28, 25   /* clear IR (bit 26) and DR (bit 27) */
    rlwinm %r3, %r3, 0, 26, 24   /* clear IP (bit 25 -> vectors at 0x00000000) */
    mtsrr1 %r3
    lis %r4, .Lreal_mode@ha
    addi %r4, %r4, .Lreal_mode@l
    mtsrr0 %r4
    rfi

.Lreal_mode:
    /* Set up kernel boot stack */
    lis %r1, _stack_top@ha
    addi %r1, %r1, _stack_top@l
    li %r0, 0
    stwu %r0, -16(%r1)

    /* Zero kernel .bss while preserving r5 */
    lis %r6, _bss_start@ha
    addi %r6, %r6, _bss_start@l
    lis %r7, _bss_end@ha
    addi %r7, %r7, _bss_end@l
1:
    cmplw %r6, %r7
    bge 2f
    stw %r0, 0(%r6)
    addi %r6, %r6, 4
    b 1b
2:
    mr %r3, %r5
    bl hal_main

3:
    b 3b
