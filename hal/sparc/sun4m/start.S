/* SPARC32 Sun4m (SPARCstation) boot entry */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.global _start

/*
 * Entry from OpenBIOS / PROM on Sun4m (32-bit big-endian SPARCv8):
 *   %o0 = OpenBOOT PROM romvec pointer (if provided)
 */
_start:
    /* Save PROM pointer in %g6 across PSR/WIM reset. */
    mov     %o0, %g6

    /* Disable traps (ET=0), supervisor mode (S=1, PS=1), PIL=15, EF=1, CWP=0. */
    rd      %psr, %g1
    sethi   %hi(0xFF000000), %g2
    and     %g1, %g2, %g1
    sethi   %hi(0x00001FC0), %g2
    or      %g2, %lo(0x00001FC0), %g2
    or      %g1, %g2, %g1
    wr      %g1, %g0, %psr
    nop; nop; nop

    /* Mark window 1 invalid (WIM = 0x02) while CWP = 0. */
    mov     2, %g1
    wr      %g1, %g0, %wim
    nop; nop; nop

    /* Install our 4 KiB-aligned SPARCv8 trap table. */
    sethi   %hi(sparc32_trap_table), %g1
    or      %g1, %lo(sparc32_trap_table), %g1
    wr      %g1, %g0, %tbr
    nop; nop; nop

    /* Zero kernel .bss (4 bytes at a time). */
    sethi   %hi(_bss_start), %g1
    or      %g1, %lo(_bss_start), %g1
    sethi   %hi(_bss_end), %g2
    or      %g2, %lo(_bss_end), %g2
1:
    cmp     %g1, %g2
    bgeu    2f
    nop
    st      %g0, [%g1]
    ba      1b
    add     %g1, 4, %g1
2:

    /* Set up 32-bit kernel boot stack (%sp = _stack_top - 96). */
    sethi   %hi(_stack_top), %sp
    or      %sp, %lo(_stack_top), %sp
    sub     %sp, 96, %sp
    mov     0, %fp

    /* Enable traps (ET=1) while keeping PIL=15 (IRQs masked until kernel is ready). */
    rd      %psr, %g1
    or      %g1, 0x20, %g1
    wr      %g1, %g0, %psr
    nop; nop; nop

    /* Jump to C++ HAL entry: hal_main(prom_vec). */
    call    hal_main
    mov     %g6, %o0

3:
    ba      3b
    nop
