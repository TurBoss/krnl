/* PowerPC 64-bit POWER8 pseries (PAPR) boot entry (BE & LE) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.global _start

/*
 * Direct -kernel entry on QEMU pseries (POWER8, 64-bit Real Mode):
 *   r3 = Flattened Device Tree (FDT) physical address
 *   r4 = kernel load address
 *   r5 = 0 (direct boot) or Open Firmware entry
 */
_start:
#ifdef __LITTLE_ENDIAN__
    /*
     * QEMU pseries enters direct -kernel images in big-endian mode even for
     * ppc64le ELFs. Switch to little-endian if entered in BE; no-op if already LE.
     */
    .long   0x48000008      /* LE: b .+8 (to 0x08); BE: tdi 0, 0, 0x48 (NOP) */
    .long   0x08000048      /* BE: b .+8 (to 0x0C) */
    b       .Lle_ok         /* LE: already little-endian */
    .long   0xa600607d      /* BE: mfmsr  r11 */
    .long   0x01006b69      /* BE: xori   r11, r11, 1 (toggle MSR.LE) */
    .long   0x05009f42      /* BE: bcl    20, 31, .+4 (LR = 0x18) */
    .long   0xa602487d      /* BE: mflr   r10 */
    .long   0x14004a39      /* BE: addi   r10, r10, 20 (0x18 + 20 = 0x2C) */
    .long   0xa6035a7d      /* BE: mtsrr0 r10 */
    .long   0xa6037b7d      /* BE: mtsrr1 r11 */
    .long   0x2400004c      /* BE: rfid */
.Lle_ok:
#endif

    /* Preserve FDT pointer (r3) in r30 while entering clean 64-bit Real Mode */
    mr      %r30, %r3

    /* Clean 64-bit Real Mode: MSR.SF=1 (bit 63), MSR.ME=1 (0x1000), LE=1 on ppc64le */
    li      %r3, 1
    sldi    %r3, %r3, 63
#ifdef __LITTLE_ENDIAN__
    ori     %r3, %r3, 0x1001
#else
    ori     %r3, %r3, 0x1000
#endif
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

    /* Zero kernel .bss (8 bytes at a time) while preserving r30 (FDT) */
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
    mr      %r3, %r30
    bl      hal_main
    nop

3:
    b       3b
