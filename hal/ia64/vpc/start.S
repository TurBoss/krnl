/* IA-64 QEMU ia64-vpc kernel entry point (BSP + SMP APs in physical mode at 0x00100000) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

    .section .text.boot, "ax"
    .global _start
    .type _start, @function
    .proc _start
    .explicit
_start:
    /* Raw -bios krnl.bin entry: no UEFI Boot Services. */
    mov r4 = r0
    mov r5 = r0
    ;;
    /* Extract CPU ID from cr.lid[31:24]. */
    mov r14 = cr.lid
    ;;
    extr.u r14 = r14, 24, 8
    ;;
    cmp.ne p6, p7 = r14, r0
    ;;
(p6) br.cond.sptk.few _ap_entry
(p7) br.cond.sptk.few _bsp_entry
    ;;

    /* Architected PAL_PROC entry at IA64_FW_BASE + 0x60 (0x100060). */
    .org 0x60
    .global ia64_pal_proc_entry
    .type ia64_pal_proc_entry, @function
ia64_pal_proc_entry:
    break.m 0x100000
    ;;
    br.many b0
    ;;

    /*
     * UEFI PE32+ / QEMU -bios krnl.efi entry point.
     * On UEFI StartImage: r32 = EFI_HANDLE, r33 = EFI_SYSTEM_TABLE*.
     * On QEMU -bios krnl.efi: r32 = 0, r33 = 0 on all CPUs.
     */
    .align 16
    .global _efi_entry
    .type _efi_entry, @function
_efi_entry:
    mov r4 = r0
    mov r5 = r0
    mov r14 = cr.lid
    ;;
    extr.u r14 = r14, 24, 8
    ;;
    cmp.ne p6, p7 = r14, r0
    ;;
(p6) br.cond.sptk.few _ap_entry
    ;;
    /* Allocate frame so r32/r33 are valid on both UEFI StartImage and QEMU -bios reset. */
    alloc r16 = ar.pfs, 2, 0, 2, 0
    ;;
    cmp.eq p6, p7 = r33, r0
    ;;
(p6) br.cond.sptk.few _bsp_entry
    ;;
    /* Real UEFI boot: discover ACPI RSDP + RAM top and ExitBootServices on UEFI stack. */
    mov r34 = r32
    mov r35 = r33
    ;;
    br.call.sptk.many b0 = ia64_efi_handoff
    ;;
    mov r4 = r8
    mov r5 = r9
    ;;
    br.cond.sptk.few _bsp_entry
    ;;

    /*
     * int64_t ia64_pal_call_static(uint64_t idx, uint64_t a1, uint64_t a2, uint64_t a3,
     *                              uint64_t* out9, uint64_t* out10, uint64_t* out11)
     */
    .align 16
    .global ia64_pal_call_static
    .type ia64_pal_call_static, @function
ia64_pal_call_static:
    alloc r2 = ar.pfs, 7, 1, 0, 0
    ;;
    mov r39 = b0
    mov r28 = r32
    mov r29 = r33
    mov r30 = r34
    mov r31 = r35
    ;;
    movl r14 = ia64_pal_proc_addr
    movl r15 = 1f
    ;;
    ld8 r14 = [r14]
    ;;
    mov b6 = r14
    mov b0 = r15
    ;;
    br.sptk.many b6
    ;;
1:
    st8 [r36] = r9
    st8 [r37] = r10
    ;;
    st8 [r38] = r11
    mov b0 = r39
    mov ar.pfs = r2
    ;;
    br.ret.sptk.many b0
    ;;

    /*
     * int64_t ia64_sal_call_static(uint64_t idx, uint64_t a1, uint64_t a2, uint64_t a3,
     *                              uint64_t* out9, uint64_t* out10, uint64_t* out11)
     * Calls SAL_PROC discovered from EFI SAL_SYSTEM_TABLE (returns -1 if unavailable).
     */
    .align 16
    .global ia64_sal_call_static
    .type ia64_sal_call_static, @function
ia64_sal_call_static:
    alloc r2 = ar.pfs, 7, 2, 8, 0
    ;;
    mov r39 = b0
    mov r40 = r1
    movl r14 = ia64_sal_proc_addr
    movl r15 = ia64_sal_gp
    ;;
    ld8 r14 = [r14]
    ld8 r15 = [r15]
    ;;
    cmp.eq p6, p7 = r14, r0
    ;;
(p6) mov r8 = -1
(p6) br.cond.dpnt.few 2f
    ;;
    mov r41 = r32
    mov r42 = r33
    mov r43 = r34
    mov r44 = r35
    mov r45 = r0
    mov r46 = r0
    mov r47 = r0
    mov r48 = r0
    mov b6 = r14
    mov r1 = r15
    ;;
    br.call.sptk.many b0 = b6
    ;;
    mov r1 = r40
    st8 [r36] = r9
    st8 [r37] = r10
    ;;
    st8 [r38] = r11
2:
    mov b0 = r39
    mov ar.pfs = r2
    ;;
    br.ret.sptk.many b0
    ;;

    .section .data
    .align 8
    .global ia64_pal_proc_addr
ia64_pal_proc_addr:
    .quad 0x0000000000100060
    .global ia64_sal_proc_addr
ia64_sal_proc_addr:
    .quad 0
    .global ia64_sal_gp
ia64_sal_gp:
    .quad 0
    .section .text.boot, "ax"

_bsp_entry:
    /* BSP: clear .bss before touching any C++ globals. */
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
    /* BSP (CPU 0) GP, memory stack, and RSE backing store. */
    movl r1 = __gp
    movl r12 = _boot_stack_bases
    mov r15 = 0xFFF0             /* 64 KiB - 16 */
    ;;
    add r12 = r12, r15
    mov ar.rsc = r0
    ;;
    movl r14 = _boot_bsp_bases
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
    mov r15 = (15 << 2)
    ;;
    mov cr.iva = r14
    mov cr.pta = r15
    mov r15 = 0x300              /* DCR: DM | DP */
    ;;
    mov cr.dcr = r15
    srlz.d
    srlz.i
    ;;

    ssm psr.ic
    ;;
    srlz.d
    srlz.i
    ;;
    bsw.1
    ;;

    alloc r2 = ar.pfs, 0, 0, 2, 0
    ;;
    mov r32 = r4
    mov r33 = r5
    ;;
    br.call.sptk.many b0 = hal_main
    ;;

_ap_entry:
    /* Secondary CPU (r14 = cpu_id in 1..3): set per-CPU stack, RSE BSP, IVT, and enter hal_ap_main(cpu). */
    movl r1 = __gp
    shl r15 = r14, 16            /* cpu * 64 KiB */
    movl r12 = _boot_stack_bases
    ;;
    add r12 = r12, r15
    mov r15 = 0xFFF0
    ;;
    add r12 = r12, r15           /* _boot_stack_bases + (cpu + 1) * 64 KiB - 16 */
    mov ar.rsc = r0
    ;;
    shl r15 = r14, 15            /* cpu * 32 KiB */
    movl r16 = _boot_bsp_bases
    ;;
    add r16 = r16, r15
    ;;
    mov ar.bspstore = r16
    ;;
    mov ar.rnat = r0
    mov r15 = 3
    ;;
    mov ar.rsc = r15
    ;;
    movl r16 = ia64_ivt
    mov r15 = (15 << 2)
    ;;
    mov cr.iva = r16
    mov cr.pta = r15
    mov r15 = 0x300
    ;;
    mov cr.dcr = r15
    srlz.d
    srlz.i
    ;;
    ssm psr.ic
    ;;
    srlz.d
    srlz.i
    ;;
    bsw.1
    ;;
    alloc r2 = ar.pfs, 0, 0, 1, 0
    ;;
    mov r32 = r14
    ;;
    br.call.sptk.many b0 = hal_ap_main
    ;;

_ap_park:
    hint @pause
    ;;
    br.cond.sptk.few _ap_park
    ;;
    .endp _start
    .size _start, . - _start
