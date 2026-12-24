/* PlayStation 3 boot entry: kexec (petitboot) hands over like to a ppc64 Linux kernel */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.global _start

/*
 * kexec-tools ppc64 (purgatory v2wrap.S) jumps to the first byte of the image wherever it
 * loaded it, 64-bit real mode: r3 = flattened device tree, r4 = load address, r5 = 0.
 * Other threads run a copy of the first 0x100 bytes at real address 0 from 0x60, r3 = their
 * cpu number; purgatory stores its run_at_load word at 0x5c. kexec places the image in the
 * lowest free hole, normally 0 [kexec-elf-ppc64.c:300, kexec.c:293-301].
 */
_start:
    b       .Lmaster

    .org    _start + 0x5c
    .long   0

    .org    _start + 0x60
.Lsecondary:
    or      1, 1, 1                 /* low thread priority */
    li      %r4, 0
    mtmsrd  %r4, 1                  /* EE = 0: the vectors belong to the boot thread */
1:
    lis     %r3, 0x7fff
    ori     %r3, %r3, 0xffff
    mtdec   %r3
    li      %r3, 0
    li      %r11, 9                 /* lv1_pause(0): until an interrupt */
    sc      1
    b       1b

    /* The exception vectors up to 0x1800 are installed later, the code starts above them */
    .org    _start + 0x2000
.Lmaster:
    mr      %r30, %r3
    bl      1f
1:
    mflr    %r31
    addi    %r31, %r31, _start - 1b /* r31 = where the image is */

    /* Copy the device tree into the image before anything can overwrite it */
    li      %r29, 0
    cmpldi  %r30, 0
    beq     3f
    lis     %r6, 0x0800             /* real mode reaches only the RMA, 128 MiB */
    cmpld   %r30, %r6
    bge     3f
    lwz     %r5, 0(%r30)
    lis     %r6, 0xd00d
    ori     %r6, %r6, 0xfeed
    cmplw   %r5, %r6
    bne     3f
    lwz     %r7, 4(%r30)            /* totalsize */
    lis     %r6, 1                  /* sizeof g_ps3_fdt */
    cmplw   %r7, %r6
    bgt     3f
    lis     %r8, g_ps3_fdt@ha
    addi    %r8, %r8, g_ps3_fdt@l
    clrldi  %r8, %r8, 32
    add     %r9, %r8, %r31          /* buffer in the image as loaded */
    addi    %r7, %r7, 7
    srdi    %r7, %r7, 3
    mtctr   %r7
    mr      %r10, %r30
2:
    ld      %r0, 0(%r10)
    std     %r0, 0(%r9)
    addi    %r10, %r10, 8
    addi    %r9, %r9, 8
    bdnz    2b
    mr      %r29, %r8               /* the link address of the copy */
3:
    /* Move the image to its link address 0 in two steps, so that the copy loop never overwrites itself */
    cmpldi  %r31, 0
    beq     .Lrelocated_abs
    li      %r9, 0
    lis     %r7, .Lcopy_end@ha
    addi    %r7, %r7, .Lcopy_end@l
    clrldi  %r7, %r7, 32
    bl      .Lcopy
    lis     %r4, .Lstage2@ha
    addi    %r4, %r4, .Lstage2@l
    clrldi  %r4, %r4, 32
    mtctr   %r4
    bctr
.Lstage2:
    lis     %r7, _load_end@ha
    addi    %r7, %r7, _load_end@l
    clrldi  %r7, %r7, 32
    bl      .Lcopy
    b       .Lrelocated_abs

    /* Copies [r9, r7) from r31 + r9 to r9 and syncs the caches; position independent */
.Lcopy:
    mr      %r8, %r9
4:
    ldx     %r0, %r31, %r9
    std     %r0, 0(%r9)
    addi    %r9, %r9, 8
    cmpld   %r9, %r7
    blt     4b
    mr      %r6, %r8
5:
    dcbst   0, %r6
    addi    %r6, %r6, 128
    cmpld   %r6, %r7
    blt     5b
    sync
6:
    icbi    0, %r8
    addi    %r8, %r8, 128
    cmpld   %r8, %r7
    blt     6b
    sync
    isync
    blr
.Lcopy_end:

.Lrelocated_abs:
    lis     %r4, .Lrelocated@ha
    addi    %r4, %r4, .Lrelocated@l
    clrldi  %r4, %r4, 32
    mtctr   %r4
    bctr

.Lrelocated:
    /* Clean 64-bit real mode: MSR.SF = 1, MSR.ME = 1, EE = IR = DR = 0 */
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
    lis     %r2, .TOC.@ha
    addi    %r2, %r2, .TOC.@l
    clrldi  %r2, %r2, 32
    lis     %r1, _stack_top@ha
    addi    %r1, %r1, _stack_top@l
    clrldi  %r1, %r1, 32
    li      %r0, 0
    stdu    %r0, -32(%r1)

    lis     %r6, _bss_start@ha
    addi    %r6, %r6, _bss_start@l
    clrldi  %r6, %r6, 32
    lis     %r7, _bss_end@ha
    addi    %r7, %r7, _bss_end@l
    clrldi  %r7, %r7, 32
7:
    cmpld   %r6, %r7
    bge     8f
    std     %r0, 0(%r6)
    addi    %r6, %r6, 8
    b       7b
8:
    mr      %r3, %r29
    mr      %r4, %r30
    bl      hal_main
    nop
9:
    b       9b

/* Device tree copy, part of the loaded image so that zeroing .bss keeps it */
.section .data
.balign 8
.global g_ps3_fdt
g_ps3_fdt:
    .space  65536
