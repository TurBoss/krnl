/* MIPS32 kernel entry: the boot loader's $a0-$a3 reach hal_main */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.set noreorder
.set noat

.globl _start
_start:
    /* kernel mode, interrupts off, exception vectors in RAM (BEV = 0) */
    mtc0    $zero, $12
    mtc0    $zero, $13
    mtc0    $zero, $4               /* Context: CPU 0 */
    ehb

    lui     $sp, %hi(_boot_stack_top)
    addiu   $sp, $sp, %lo(_boot_stack_top)
    addiu   $sp, $sp, -16

    lui     $t0, %hi(_bss_start)
    addiu   $t0, $t0, %lo(_bss_start)
    lui     $t1, %hi(_bss_end)
    addiu   $t1, $t1, %lo(_bss_end)
1:
    sltu    $t2, $t0, $t1
    beqz    $t2, 2f
     nop
    sw      $zero, 0($t0)
    b       1b
     addiu  $t0, $t0, 4
2:
    lui     $t9, %hi(hal_main)
    addiu   $t9, $t9, %lo(hal_main)
    jalr    $t9
     nop
3:
    b       3b
     nop
