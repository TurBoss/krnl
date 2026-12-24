/* A kernel for vrtl's AArch64 machine that reads a register its CPU does not have: scripts/test-vrtl.py */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

#define UART       0x09000000
#define SYSTEM_OFF 0x84000008 /* of PSCI */
#define ESR_UNKNOWN 0x02000000
#define SPSR_EL1H  0x3c5      /* as the machine starts it: interrupts masked, no flags */

    .text
    .globl _start
_start:
    adr  x0, vectors
    msr  vbar_el1, x0
    isb
absent:
    mrs  x1, pmcr_el0               /* the PMU is hidden: an undefined instruction */
    adr  x0, wrong
    b    print

    .balign 2048
vectors:
    .org vectors + 0x200            /* synchronous, from EL1 with SP_EL1 */
    mrs  x1, esr_el1
    mrs  x2, elr_el1
    mrs  x3, spsr_el1
    adr  x4, absent
    mov  x5, #ESR_UNKNOWN
    cmp  x1, x5
    ccmp x2, x4, #0, eq
    mov  x5, #SPSR_EL1H
    ccmp x3, x5, #0, eq
    adr  x0, right
    adr  x6, wrong
    csel x0, x0, x6, eq
print:
    mov  x1, #UART
1:  ldrb w2, [x0], #1
    cbz  w2, 2f
    strb w2, [x1]
    b    1b
2:  mov  x0, #SYSTEM_OFF & 0xffff0000
    add  x0, x0, #SYSTEM_OFF & 0xffff
    hvc  #0
3:  b    3b
right:
    .asciz "guest: undefined instruction OK\r\n"
wrong:
    .asciz "guest: undefined instruction FAIL\r\n"
