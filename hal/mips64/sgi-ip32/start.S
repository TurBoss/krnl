/* MIPS64 SGI IP32 early boot entry and CP0 setup */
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

    /* Set up kernel boot stack in KSEG0. */
    lui     $sp, %hi(_boot_stack_top)
    addiu   $sp, $sp, %lo(_boot_stack_top)

    /* Zero BSS. */
    lui     $t0, %hi(_bss_start)
    addiu   $t0, $t0, %lo(_bss_start)
    lui     $t1, %hi(_bss_end)
    addiu   $t1, $t1, %lo(_bss_end)
1:
    sltu    $t2, $t0, $t1
    beqz    $t2, 2f
    nop
    sd      $zero, 0($t0)
    b       1b
    daddiu  $t0, $t0, 8
2:
    /* Jump to C++ HAL entry (preserving ARCS boot args in $a0/$a1/$a2). */
    jal     hal_main
    nop

3:
    b       3b
    nop
