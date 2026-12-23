/* Motorola 68030/68040 vector table, trap/syscall/TLS dispatch, and MMU/cache ops */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * TrapFrame32 layout (96 bytes, fits in TaskContext::storage[320]):
 *    0..28  d[0..7]
 *   32..56  a[0..6]
 *   60      usp        (user stack pointer)
 *   64      pc         (saved PC)
 *   68      sr         (saved SR, uint16_t)
 *   70      fmt_vec    (hardware (format << 12) | (vector * 4), uint16_t)
 *   72      fault_addr (fault VA for bus/access error)
 *   76      ssw        (Special Status Word for bus/access error)
 *   80      tls        (user TLS pointer)
 *   84      is_write   (1 if write fault)
 *   88..95  pad[2]
 */

    .section .rodata
    .align 1024
    .globl m68k_vbr
m68k_vbr:
    .long 0                     /* 0: Reset SSP */
    .long 0                     /* 1: Reset PC */
    .rept 32                    /* 2..33: Exceptions, autovectors (24..31), trap #0 (32), trap #1 (33) */
    .long m68k_trap_entry
    .endr
    .long m68k_vec_tls          /* 34: trap #2 = fast __m68k_read_tp -> %a0 */
    .rept 221                   /* 35..255: trap #3..#15, FP/MMU, user vectors (64..255) */
    .long m68k_trap_entry
    .endr

    .text
    .align 4

/* Ultra-fast TLS pointer read: GCC expects result in %a0 and all other regs preserved. */
    .globl m68k_vec_tls
m68k_vec_tls:
    move.l  g_m68k_current_tls, %a0
    rte

/* Common exception/interrupt/syscall entry (entered in supervisor mode on SSP). */
    .globl m68k_trap_entry
m68k_trap_entry:
    /* Mask interrupts while saving state (prevent nested traps clobbering frame). */
    ori.w   #0x0700, %sr

    /* Allocate 96-byte TrapFrame32 right below the hardware exception frame. */
    lea     -96(%sp), %sp
    movem.l %d0-%d7/%a0-%a6, (%sp)

    /* Save USP and current TLS pointer. */
    move.l  %usp, %a0
    move.l  %a0, 60(%sp)
    move.l  g_m68k_current_tls, 80(%sp)

    /* Extract hardware frame fields from 96(%sp): SR (0), PC (2), fmt_vec (6). */
    lea     96(%sp), %a1
    move.w  0(%a1), 68(%sp)     /* sr */
    move.l  2(%a1), 64(%sp)     /* pc */
    move.w  6(%a1), %d0
    move.w  %d0, 70(%sp)        /* fmt_vec */
    clr.l   72(%sp)             /* fault_addr */
    clr.l   76(%sp)             /* ssw */
    clr.l   84(%sp)             /* is_write */

    /* Decode bus/access fault info by exception frame format (top 4 bits of fmt_vec). */
    move.w  %d0, %d1
    lsr.w   #8, %d1
    lsr.w   #4, %d1
    cmp.w   #7, %d1             /* MC68040 Format $7 Access Error */
    beq.s   .Lfmt7
    cmp.w   #10, %d1            /* MC68030 Format $A Short Bus Cycle Fault */
    beq.s   .LfmtAB
    cmp.w   #11, %d1            /* MC68030 Format $B Long Bus Cycle Fault */
    beq.s   .LfmtAB
    bra.s   .Ldispatch

.Lfmt7:
    /* MC68040 Format $7: SSW at +12 (16-bit), FA at +20 (32-bit).
     * SSW bit 8 (0x0100) = RW (1=read, 0=write). */
    moveq   #0, %d2
    move.w  12(%a1), %d2
    move.l  %d2, 76(%sp)        /* ssw */
    move.l  20(%a1), 72(%sp)    /* fault_addr */
    btst    #8, %d2
    bne.s   .Ldispatch
    moveq   #1, %d3
    move.l  %d3, 84(%sp)        /* is_write = 1 */
    bra.s   .Ldispatch

.LfmtAB:
    /* MC68030 Format $A/$B: SSW at +10 (16-bit), DCFA at +16 (32-bit).
     * SSW bit 8 (DF=0x0100): data fault -> DCFA; else instruction fault -> PC.
     * SSW bit 6 (RW=0x0040): 1=read, 0=write; bit 7 (RM=0x0080): RMW=write. */
    moveq   #0, %d2
    move.w  10(%a1), %d2
    move.l  %d2, 76(%sp)        /* ssw */
    btst    #8, %d2
    beq.s   .L030_ifault
    move.l  16(%a1), 72(%sp)    /* fault_addr = DCFA */
    btst    #6, %d2
    beq.s   .L030_write
    btst    #7, %d2
    beq.s   .Ldispatch
.L030_write:
    moveq   #1, %d3
    move.l  %d3, 84(%sp)
    bra.s   .Ldispatch
.L030_ifault:
    move.l  2(%a1), 72(%sp)     /* fault_addr = PC */

.Ldispatch:
    /* Call int32_t hal_trap_dispatch(TrapFrame32* frame).
     * Returns:
     *   1 = resume in-place using the original hardware frame on stack (same task or kernel IRQ)
     *   0 = switch to g_m68k_resume_frame via clean Format $0 frame on _trap_stack_top
     */
    move.l  %sp, -(%sp)
    jsr     hal_trap_dispatch
    addq.l  #4, %sp
    tst.l   %d0
    beq.s   .Lswitch_task

    /* Resume in-place: copy updated SR/PC back for Format $0/$2 frames, leave $7/$A/$B intact. */
    lea     96(%sp), %a1
    move.w  70(%sp), %d1
    lsr.w   #8, %d1
    lsr.w   #4, %d1
    cmp.w   #7, %d1
    beq.s   .Lrestore_regs
    cmp.w   #10, %d1
    beq.s   .Lrestore_regs
    cmp.w   #11, %d1
    beq.s   .Lrestore_regs
    move.w  68(%sp), 0(%a1)     /* updated SR */
    move.l  64(%sp), 2(%a1)     /* updated PC */

.Lrestore_regs:
    move.l  80(%sp), g_m68k_current_tls
    move.l  60(%sp), %a0
    move.l  %a0, %usp
    movem.l (%sp), %d0-%d7/%a0-%a6
    lea     96(%sp), %sp
    rte

.Lswitch_task:
    move.l  g_m68k_resume_frame, %a0
    bra.s   m68k_enter_frame_a0

/* [[noreturn]] void hal_enter_user_mode_asm(const TrapFrame32* frame) */
    .align 4
    .globl hal_enter_user_mode_asm
    .type hal_enter_user_mode_asm, @function
hal_enter_user_mode_asm:
    move.l  4(%sp), %a0

m68k_enter_frame_a0:
    ori.w   #0x0700, %sr
    lea     _trap_stack_top, %sp
    /* Push clean 8-byte Format $0 exception frame: fmt_vec=0, PC, SR. */
    clr.w   -(%sp)
    move.l  64(%a0), -(%sp)     /* PC */
    move.w  68(%a0), -(%sp)     /* SR */
    move.l  80(%a0), g_m68k_current_tls
    move.l  60(%a0), %a1
    move.l  %a1, %usp
    move.l  32(%a0), -(%sp)     /* save target %a0 below Format $0 frame */
    movem.l (%a0), %d0-%d7
    movem.l 36(%a0), %a1-%a6
    move.l  (%sp)+, %a0
    rte

/* =========================================================================
 * MC68030 MMU & Cache helpers
 * ========================================================================= */
    .chip 68030

/* void m68k_mmu_init_030(uint32_t srp_pa, uint32_t crp_pa) */
    .align 4
    .globl m68k_mmu_init_030
m68k_mmu_init_030:
    move.l  4(%sp), %d0         /* srp_pa */
    move.l  8(%sp), %d1         /* crp_pa */
    /* Clear & disable caches */
    move.l  #0x0808, %d2
    movec   %d2, %cacr
    /* Clear TT0, TT1 */
    clr.l   -(%sp)
    pmove   (%sp), %tt0
    pmove   (%sp), %tt1
    addq.l  #4, %sp
    /* Load 8-byte SRP = { 0x80000002, srp_pa } (upper/lower limit disabled, 4-byte short table) */
    move.l  %d0, -(%sp)
    move.l  #0x80000002, -(%sp)
    pmove   (%sp), %srp
    /* Load 8-byte CRP = { 0x80000002, crp_pa } */
    move.l  %d1, 4(%sp)
    pmove   (%sp), %crp
    addq.l  #8, %sp
    /* Enable TC = 0x82C07760: E=1(31), SRE=1(25), PS=4K(12@23:20), IS=0, TIA=7, TIB=7, TIC=6, TID=0 */
    move.l  #0x82C07760, -(%sp)
    pmove   (%sp), %tc
    addq.l  #4, %sp
    pflusha
    /* Clear & enable I-cache + D-cache (EI=bit0, CI=bit3, ED=bit8, CD=bit11, WA=bit13) */
    move.l  #0x2909, %d2
    movec   %d2, %cacr
    rts

/* void m68k_mmu_switch_030(uint32_t crp_pa) */
    .align 4
    .globl m68k_mmu_switch_030
m68k_mmu_switch_030:
    move.l  4(%sp), -(%sp)
    move.l  #0x80000002, -(%sp)
    pmove   (%sp), %crp
    addq.l  #8, %sp
    pflusha
    rts

/* void m68k_pflusha_030(void) */
    .align 4
    .globl m68k_pflusha_030
m68k_pflusha_030:
    pflusha
    rts

/* void m68k_cache_sync_030(void) */
    .align 4
    .globl m68k_cache_sync_030
m68k_cache_sync_030:
    move.l  #0x2909, %d0
    movec   %d0, %cacr
    rts

/* =========================================================================
 * MC68040 MMU & Cache helpers
 * ========================================================================= */
    .chip 68040

/* void m68k_mmu_init_040(uint32_t srp_pa, uint32_t urp_pa) */
    .align 4
    .globl m68k_mmu_init_040
m68k_mmu_init_040:
    move.l  4(%sp), %d0         /* srp_pa */
    move.l  8(%sp), %d1         /* urp_pa */
    cpusha  %bc
    moveq   #0, %d2
    movec   %d2, %cacr
    cinva   %bc
    movec   %d2, %tc
    movec   %d2, %itt0
    movec   %d2, %itt1
    movec   %d2, %dtt0
    movec   %d2, %dtt1
    movec   %d0, %srp
    movec   %d1, %urp
    pflusha
    move.l  #0x8000, %d2        /* E=1, P=0 (4 KiB pages) */
    movec   %d2, %tc
    move.l  #0x80008000, %d2    /* Enable I-cache + D-cache */
    movec   %d2, %cacr
    rts

/* void m68k_mmu_switch_040(uint32_t urp_pa) */
    .align 4
    .globl m68k_mmu_switch_040
m68k_mmu_switch_040:
    move.l  4(%sp), %d0
    movec   %d0, %urp
    pflusha
    rts

/* void m68k_pflusha_040(void) */
    .align 4
    .globl m68k_pflusha_040
m68k_pflusha_040:
    pflusha
    rts

/* void m68k_cache_sync_040(void) */
    .align 4
    .globl m68k_cache_sync_040
m68k_cache_sync_040:
    cpusha  %bc
    cinva   %ic
    rts

/* void m68k_load_vbr(const void* vbr) */
    .chip 68030
    .align 4
    .globl m68k_load_vbr
m68k_load_vbr:
    move.l  4(%sp), %a0
    movec   %a0, %vbr
    rts
