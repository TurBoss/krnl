/* SPARC64 Sun4u Open Firmware boot entry */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.global _start

/*
 * Entry from OpenBIOS on Sun UltraSPARC (sun4u, 64-bit big-endian SPARCv9):
 *   %o4 = IEEE 1275 Open Firmware client interface entry
 */
_start:
    /* Disable interrupts (PSTATE = PRIV | PEF = 0x14), enable FPRS.FEF, clear TL, set clean window state */
    wrpr    %g0, 0x14, %pstate
    wr      %g0, 4, %fprs
    wrpr    %g0, 0, %tl
    wrpr    %g0, 0, %cwp
    wrpr    %g0, 6, %cansave
    wrpr    %g0, 0, %canrestore
    wrpr    %g0, 0, %otherwin
    wrpr    %g0, 6, %cleanwin
    wrpr    %g0, 0, %wstate

    /* Save Open Firmware client interface pointer in %l0 */
    mov     %o4, %l0

    /*
     * OpenBIOS loads our ELF at PA 0x00400000, VA 0x40004000.
     * Lock identity-mapped 4 MiB TLB entries up to _kernel_end in both ITLB and
     * DTLB (Context 0, V=1, SIZE=3(4M), L=1, CP=1, CV=1, P=1, W=1), so that
     * kernel, trap table and stacks never miss.
     */
    sethi   %hi(0x00400000), %g1        /* VA | ctx=0 */
    mov     %g1, %g5                    /* page size */
    sethi   %hi(_kernel_end), %g4
    or      %g4, %lo(_kernel_end), %g4
    mov     0x30, %g2                   /* Tag Access reg offset */
    mov     0xE, %g6
    sllx    %g6, 60, %g6
    or      %g6, 0x77, %g6              /* V, 4M, L, CP, CV, P, W, G */
.Llock:
    stxa    %g1, [%g2] 0x50             /* IMMU Tag Access */
    stxa    %g1, [%g2] 0x58             /* DMMU Tag Access */
    or      %g6, %g1, %g3
    stxa    %g3, [%g0] 0x54             /* IMMU Data In */
    stxa    %g3, [%g0] 0x5C             /* DMMU Data In */
    membar  #Sync
    add     %g1, %g5, %g1
    cmp     %g1, %g4
    blu     %xcc, .Llock
    nop

    /* Jump from OpenBIOS VA (0x40004xxx) to our linked identity VA (0x00400xxx) */
    sethi   %hi(.Llow), %g1
    or      %g1, %lo(.Llow), %g1
    jmpl    %g1, %g0
    nop

.Llow:
    /* Set up 64-bit SPARCv9 biased kernel boot stack (%sp = _stack_top - 2047 - 192) */
    sethi   %hi(_stack_top), %sp
    or      %sp, %lo(_stack_top), %sp
    sub     %sp, 2047 + 192, %sp

    /* Zero kernel .bss (8 bytes at a time) */
    sethi   %hi(_bss_start), %g1
    or      %g1, %lo(_bss_start), %g1
    sethi   %hi(_bss_end), %g2
    or      %g2, %lo(_bss_end), %g2
1:
    cmp     %g1, %g2
    bgeu    %xcc, 2f
    nop
    stx     %g0, [%g1]
    ba      1b
    add     %g1, 8, %g1
2:
    /* Install our 32 KiB-aligned SPARCv9 trap table (%tba) */
    sethi   %hi(hal_trap_table), %g1
    or      %g1, %lo(hal_trap_table), %g1
    wrpr    %g1, 0, %tba

    /* Call C++ hal_main(of_entry) */
    call    hal_main
    mov     %l0, %o0

3:
    ba      3b
    nop
