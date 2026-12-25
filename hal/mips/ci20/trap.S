/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */
#include "../common/trap.S"

/*
 * Reset entry of the second core, copied to a 64 KiB boundary and run uncached from there. Its caches
 * hold nothing valid yet: 32 KiB each with lines of 32 bytes.
 */
.globl hal_core_entry
.globl hal_core_entry_end
hal_core_entry:
    mtc0    $zero, $13
    lui     $t0, 0x1000             /* Status: CU0 */
    mtc0    $t0, $12
    ehb
    lui     $t0, 0x8000
    ori     $t1, $t0, 0x8000
    mtc0    $zero, $28              /* TagLo */
    ehb
1:
    cache   0x08, 0($t0)            /* Index_Store_Tag_I */
    cache   0x09, 0($t0)            /* Index_Store_Tag_D */
    addiu   $t0, $t0, 32
    bne     $t0, $t1, 1b
     nop
    mfc0    $t0, $16                /* Config: KSEG0 cached as on the first core */
    ori     $t0, $t0, 7
    xori    $t0, $t0, 4
    mtc0    $t0, $16
    ehb
    lui     $t9, %hi(hal_secondary_start)
    addiu   $t9, $t9, %lo(hal_secondary_start)
    jr      $t9
     nop
hal_core_entry_end:
