/* RISC-V 64-bit VisionFive 2 S-mode boot entry and Sv39 setup */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.global _start

/*
 * Entry from OpenSBI in S-mode:
 *   a0 = boot hart ID
 *   a1 = physical address of Device Tree Blob (DTB)
 */
_start:
    /* Disable supervisor interrupts during early bring-up */
    csrw sie, zero

    /* Set up boot stack */
    la sp, _stack_top

    /* Zero .bss while preserving a0 and a1 */
    la t0, _bss_start
    la t1, _bss_end
1:
    bgeu t0, t1, 2f
    sd zero, 0(t0)
    addi t0, t0, 8
    j 1b
2:
    /* Hand off to C++ HAL entry: hal_main(hart_id, dtb_addr) */
    call hal_main

3:
    wfi
    j 3b

.global hal_secondary_start
/*
 * Entry for secondary hart from OpenSBI HSM (hart_start):
 *   a0 = hart ID
 *   a1 = opaque (this hart's record, its first word is the stack top)
 */
hal_secondary_start:
    csrw sie, zero
    ld   sp, 0(a1)
    mv   a0, a1
    call hal_secondary_main
4:
    wfi
    j 4b
