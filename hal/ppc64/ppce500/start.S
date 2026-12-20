/* PowerPC 64-bit Book-E (e5500 / e6500, ppce500) boot entry */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.global _start

/*
 * ePAPR entry from QEMU ppce500 or U-Boot:
 *   r3 = Flattened Device Tree (FDT) physical address
 *   r6 = ePAPR magic (0x45504150)
 *   r7 = IMA size in bytes (RAM identity-mapped in TLB1)
 */
_start:
    mr      %r30, %r3               /* preserve FDT pointer */
    mr      %r29, %r7               /* preserve IMA size */

    /* Ensure 64-bit Book-E Computation Mode (MSR.CM = bit 31 = 0x80000000) + MSR.ME (0x1000). */
    lis     %r3, 0x8000
    ori     %r3, %r3, 0x1000
    mtsrr1  %r3
    lis     %r4, .Lcm64@ha
    addi    %r4, %r4, .Lcm64@l
    clrldi  %r4, %r4, 32
    mtsrr0  %r4
    rfi

.Lcm64:
    /* Set up ELFv2 TOC pointer (r2 = .TOC.) and 64-bit kernel boot stack */
    lis     %r2, .TOC.@ha
    addi    %r2, %r2, .TOC.@l
    clrldi  %r2, %r2, 32
    lis     %r1, _stack_top@ha
    addi    %r1, %r1, _stack_top@l
    clrldi  %r1, %r1, 32
    li      %r0, 0
    stdu    %r0, -32(%r1)

    /* Zero kernel .bss (8 bytes at a time) */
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
    mr      %r3, %r30               /* dtb_pa */
    mr      %r4, %r29               /* ima_size */
    bl      hal_main
    nop

3:
    b       3b
