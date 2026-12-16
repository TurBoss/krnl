/* AArch64 QEMU virt early boot entry and MMU/EL1 setup */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text.boot, "ax"
.global _start

/*
 * Entry from QEMU virt in EL1:
 *   x0 = physical address of Device Tree Blob (DTB)
 */
_start:
    /* Mask all exceptions during early bring-up */
    msr daifset, #0xf

    /* Set up EL1 boot stack (SP_EL1) */
    adrp x1, _stack_top
    add  x1, x1, :lo12:_stack_top
    mov  sp, x1

    /* Zero kernel .bss while preserving x0 (dtb_addr) */
    adrp x1, _bss_start
    add  x1, x1, :lo12:_bss_start
    adrp x2, _bss_end
    add  x2, x2, :lo12:_bss_end
1:
    cmp  x1, x2
    b.hs 2f
    str  xzr, [x1], #8
    b    1b
2:
    bl   hal_main

3:
    wfe
    b    3b

.global hal_secondary_start
/*
 * Entry for secondary CPU from PSCI CPU_ON in EL1:
 *   x0 = context_id (this CPU's record, its first word is the stack top)
 */
hal_secondary_start:
    msr  daifset, #0xf
    ldr  x1, [x0]
    mov  sp, x1
    bl   hal_secondary_main
4:
    wfe
    b    4b

.section .text, "ax"
.global hal_psci_suspend
/*
 * int64_t hal_psci_suspend(function, state, context, smc): returns the status of a call that came back
 * at once, or 0 after the CPU was powered down and started again at hal_cpu_resume.
 *   context: x19..x30, sp, daif, then the system registers in the order below
 */
hal_psci_suspend:
    stp  x19, x20, [x2, #0]
    stp  x21, x22, [x2, #16]
    stp  x23, x24, [x2, #32]
    stp  x25, x26, [x2, #48]
    stp  x27, x28, [x2, #64]
    stp  x29, x30, [x2, #80]
    mov  x9,  sp
    mrs  x10, daif
    stp  x9,  x10, [x2, #96]
    mrs  x9,  mair_el1
    mrs  x10, tcr_el1
    stp  x9,  x10, [x2, #112]
    mrs  x9,  ttbr0_el1
    mrs  x10, ttbr1_el1
    stp  x9,  x10, [x2, #128]
    mrs  x9,  cpacr_el1
    mrs  x10, vbar_el1
    stp  x9,  x10, [x2, #144]
    mrs  x9,  tpidr_el1
    mrs  x10, cntkctl_el1
    stp  x9,  x10, [x2, #160]
    mrs  x9,  sctlr_el1
    str  x9,  [x2, #176]
    /* It is read back with the caches off. */
    add  x10, x2, #192
    mov  x9,  x2
1:  dc   cvac, x9
    add  x9,  x9, #16
    cmp  x9,  x10
    b.lo 1b
    dsb  sy
    mov  x9,  x3
    mov  x3,  x2
    adrp x2,  hal_cpu_resume
    add  x2,  x2, :lo12:hal_cpu_resume
    tbnz w9,  #0, 2f
    hvc  #0
    ret
2:  smc  #0
    ret

/* Entry in EL1 with the MMU off, x0 = context */
.global hal_cpu_resume
hal_cpu_resume:
    msr  daifset, #0xf
    tlbi vmalle1
    ic   iallu
    dsb  nsh
    ldp  x9,  x10, [x0, #112]
    msr  mair_el1, x9
    msr  tcr_el1,  x10
    ldp  x9,  x10, [x0, #128]
    msr  ttbr0_el1, x9
    msr  ttbr1_el1, x10
    ldp  x9,  x10, [x0, #144]
    msr  cpacr_el1, x9
    msr  vbar_el1,  x10
    ldp  x9,  x10, [x0, #160]
    msr  tpidr_el1, x9
    msr  cntkctl_el1, x10
    isb
    ldr  x9,  [x0, #176]
    msr  sctlr_el1, x9
    isb
    ldp  x9,  x10, [x0, #96]
    mov  sp,  x9
    msr  daif, x10
    ldp  x19, x20, [x0, #0]
    ldp  x21, x22, [x0, #16]
    ldp  x23, x24, [x0, #32]
    ldp  x25, x26, [x0, #48]
    ldp  x27, x28, [x0, #64]
    ldp  x29, x30, [x0, #80]
    mov  x0,  #0
    ret
