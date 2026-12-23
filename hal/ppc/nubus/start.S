/* NuBus Power Macintosh (PDM 601, Performa 5200/6200, M2 PowerBook) boot entry */
/* Supports MAME -quik ELF load (at 0x00200000, MMU off) and BootX (r3='BooX', r4=boot_infos). */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.global _start

_start:
    /* Preserve entry arguments: r3 = magic ('BooX' or 0), r4 = boot_infos (or 0) */
    mr      %r29, %r3
    mr      %r30, %r4

    /* Enter clean real mode with EE=0, IR=0, DR=0, IP=0 (vectors at 0x00000000) */
    mfmsr   %r3
    rlwinm  %r3, %r3, 0, 17, 15     /* clear EE */
    rlwinm  %r3, %r3, 0, 28, 25     /* clear IR, DR */
    rlwinm  %r3, %r3, 0, 26, 24     /* clear IP */
    mtsrr1  %r3
    bl      .Lpic_here
.Lpic_here:
    mflr    %r4
    addi    %r4, %r4, (.Lreal_mode - .Lpic_here)
    mtsrr0  %r4
    sync
    rfi

.Lreal_mode:
    /* Check PVR[16:31] == 1 for PowerPC 601 (unified 8 MiB BATs in IBAT0..3 only). */
    mfspr   %r10, 287               /* PVR */
    srwi    %r10, %r10, 16
    cmpwi   %r10, 1
    beq     .Lbats_601

    /* PowerPC 603 / 603e / 604: clear all IBATs/DBATs, then map 128M RAM + 64M I/O + 16M Valkyrie. */
    li      %r0, 0
    mtibatu 0, %r0; mtibatl 0, %r0
    mtibatu 1, %r0; mtibatl 1, %r0
    mtibatu 2, %r0; mtibatl 2, %r0
    mtibatu 3, %r0; mtibatl 3, %r0
    mtdbatu 0, %r0; mtdbatl 0, %r0
    mtdbatu 1, %r0; mtdbatl 1, %r0
    mtdbatu 2, %r0; mtdbatl 2, %r0
    mtdbatu 3, %r0; mtdbatl 3, %r0

    /* IBAT0/DBAT0: [0xC0000000, 0xC8000000) -> [0, 128 MiB) RAM, Supv RW */
    lis     %r6, 0xC000
    ori     %r6, %r6, 0x0FFE        /* BL=128M, Vs=1, Vp=0 */
    li      %r7, 0x0002             /* BRPN=0, WIMG=0000, PP=2 */
    mtibatl 0, %r7; mtibatu 0, %r6
    mtdbatl 0, %r7; mtdbatu 0, %r6

    /* DBAT1: [0x50000000, 0x54000000) -> 64 MiB PrimeTime/AMIC/Capella I/O, CI+G, Supv RW */
    lis     %r6, 0x5000
    ori     %r6, %r6, 0x07FE        /* BL=64M, Vs=1, Vp=0 */
    lis     %r7, 0x5000
    ori     %r7, %r7, 0x002A        /* WIMG=0101 (I|G), PP=2 */
    mtdbatl 1, %r7; mtdbatu 1, %r6

    /* DBAT2: [0xF9000000, 0xFA000000) -> 16 MiB Valkyrie VRAM, CI+G, Supv RW */
    lis     %r6, 0xF900
    ori     %r6, %r6, 0x01FE        /* BL=16M, Vs=1, Vp=0 */
    lis     %r7, 0xF900
    ori     %r7, %r7, 0x002A
    mtdbatl 2, %r7; mtdbatu 2, %r6
    b       .Lenable_mmu

.Lbats_601:
    /* PowerPC 601: 4 unified BATs (8 MiB max each, V=0x40 + BSM=0x3F = 0x7F in BATL).
     * BATU: BEPI | WIM | Ks=0, Ku=1 (0x04) | PP=00 (Supv RW, User none). */
    li      %r0, 0
    mtibatl 0, %r0; mtibatu 0, %r0
    mtibatl 1, %r0; mtibatu 1, %r0
    mtibatl 2, %r0; mtibatu 2, %r0
    mtibatl 3, %r0; mtibatu 3, %r0

    /* IBAT0: [0xC0000000, 0xC0800000) -> [0x00000000, 8 MiB) RAM */
    lis     %r6, 0xC000
    ori     %r6, %r6, 0x0004
    li      %r7, 0x007F
    mtibatu 0, %r6; mtibatl 0, %r7

    /* IBAT1: [0xC0800000, 0xC1000000) -> [0x00800000, 16 MiB) RAM */
    addis   %r6, %r6, 0x0080
    addis   %r7, %r7, 0x0080
    mtibatu 1, %r6; mtibatl 1, %r7

    /* IBAT2: [0xC1000000, 0xC1800000) -> [0x01000000, 24 MiB) RAM */
    addis   %r6, %r6, 0x0080
    addis   %r7, %r7, 0x0080
    mtibatu 2, %r6; mtibatl 2, %r7

    /* IBAT3: [0x50800000, 0x51000000) -> 8 MiB AMIC/SCC/VIA/SCSI/MACE I/O, I=0x20 */
    lis     %r6, 0x5080
    ori     %r6, %r6, 0x0024        /* I=1 (0x20), Ku=1 (0x04), Ks=0, PP=00 */
    lis     %r7, 0x5080
    ori     %r7, %r7, 0x007F        /* V=1, BSM=8M */
    mtibatu 3, %r6; mtibatl 3, %r7

.Lenable_mmu:
    isync
    mfmsr   %r6
    ori     %r6, %r6, 0x0030        /* IR | DR */
    mtsrr1  %r6
    lis     %r6, .Lhi_start@ha
    addi    %r6, %r6, .Lhi_start@l
    mtsrr0  %r6
    sync
    rfi

.Lhi_start:
    /* Set up higher-half kernel boot stack */
    lis     %r1, _stack_top@ha
    addi    %r1, %r1, _stack_top@l
    li      %r0, 0
    stwu    %r0, -16(%r1)

    /* Zero kernel .bss */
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
    mr      %r3, %r29
    mr      %r4, %r30
    bl      hal_main

3:
    b       3b
