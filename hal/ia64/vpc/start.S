/* IA-64 QEMU ia64-vpc kernel entry point (physical mode at 0x00100000) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

    .section .text.boot, "ax"
    .global _start
    .type _start, @function
    .proc _start
    .explicit
_start:
    /* Park secondary CPUs until SMP bring-up. */
    mov r14 = cr.lid
    ;;
    cmp.ne p6, p7 = r14, r0
    ;;
(p6) br.cond.sptk.few _ap_park
    ;;

    /* Clear .bss before touching any C++ globals. */
    movl r14 = _bss_start
    ;;
    movl r15 = _bss_end
    ;;
1:
    cmp.ltu p6, p7 = r14, r15
    ;;
(p7) br.cond.dpnt.few 2f
    ;;
    st8 [r14] = r0, 8
    ;;
    br.cond.sptk.few 1b
    ;;
2:
    /* Set up kernel GP, memory stack, and RSE backing store (physical mode). */
    movl r1 = __gp
    movl r12 = _boot_stack_top
    ;;
    adds r12 = -16, r12
    mov ar.rsc = r0
    ;;
    movl r14 = _boot_bsp_base
    ;;
    mov ar.bspstore = r14
    ;;
    mov ar.rnat = r0
    mov r15 = 3                  /* RSC.mode = 3 (enforced lazy) */
    ;;
    mov ar.rsc = r15
    ;;

    /* Install 32 KiB-aligned IVT, disable VHPT walker (VE=0, size=15), set DCR. */
    movl r14 = ia64_ivt
    mov r15 = (15 << 2)          /* PTA: VE=0, size=15 (minimum legal 32 KiB) */
    ;;
    mov cr.iva = r14
    mov cr.pta = r15
    mov r15 = 0x300              /* DCR: DM | DP */
    ;;
    mov cr.dcr = r15
    srlz.d
    srlz.i
    ;;

    /* Enable interruption collection (PSR.ic=1) and switch to register bank 1. */
    ssm psr.ic
    ;;
    srlz.d
    srlz.i
    ;;
    bsw.1
    ;;

    alloc r2 = ar.pfs, 0, 0, 0, 0
    ;;
    br.call.sptk.many b0 = hal_main
    ;;

_ap_park:
    hint @pause
    ;;
    br.cond.sptk.few _ap_park
    ;;
    .endp _start
    .size _start, . - _start
