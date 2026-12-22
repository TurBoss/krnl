/* Shared MIPS64 early boot entry and CP0 setup (SGI IP32 KSEG0 & SGI IP30 XKPHYS) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.set noreorder
.set noat

.globl _start
_start:
    /* Disable interrupts, clear BEV, enable 64-bit KX & UX in CP0_Status ($12). */
    ori     $t0, $zero, 0x00a0      /* KX (bit 7) | UX (bit 5) */
    mtc0    $t0, $12
    nop
    nop

    /* Set up kernel boot stack (works in both 32-bit KSEG0 and 64-bit XKPHYS). */
    dla     $sp, _boot_stack_top

    /* Zero BSS. */
    dla     $t0, _bss_start
    dla     $t1, _bss_end
1:
    sltu    $t2, $t0, $t1
    beqz    $t2, 2f
    nop
    sd      $zero, 0($t0)
    b       1b
    daddiu  $t0, $t0, 8
2:
    /* Jump to C++ HAL entry (preserving ARCS boot args in $a0/$a1/$a2). */
    dla     $t9, hal_main
    jalr    $t9
    nop

3:
    b       3b
    nop
