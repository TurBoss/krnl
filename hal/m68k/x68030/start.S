/* Sharp X68030 kernel entry, bus-error hardware probe, and ROM reset trampoline */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

    .chip   68030

    .section .text.start, "ax"
    .globl _start
_start:
    /* Supervisor mode, all interrupts masked */
    move.w  #0x2700, %sr

    /* Preserve optional bootinfo pointer or RAM size passed by loader in %d0 */
    move.l  %d0, %d2

    /* Disable and invalidate MC68030 instruction & data caches */
    move.l  #0x0808, %d0
    movec   %d0, %cacr

    /* Establish initial kernel stack */
    lea     _stack_top, %sp

    /* Zero .bss */
    lea     _bss_start, %a0
    lea     _bss_end, %a1
.Lbss_loop:
    cmp.l   %a1, %a0
    bhs.s   .Lbss_done
    clr.l   (%a0)+
    bra.s   .Lbss_loop
.Lbss_done:

    /* Install krnl exception vector table */
    lea     m68k_vbr, %a0
    movec   %a0, %vbr

    /* Call hal_main(uint32_t boot_arg) */
    move.l  %d2, -(%sp)
    jsr     hal_main

.Lhalt:
    stop    #0x2700
    bra.s   .Lhalt

    .text
    .align 4

/* int x68k_probe_byte_asm(uint32_t addr)
 * Safely tests whether a byte read at addr succeeds without raising a Bus Error.
 * Must be called in supervisor mode with interrupts masked (SR IPL=7). */
    .globl x68k_probe_byte_asm
x68k_probe_byte_asm:
    move.l  4(%sp), %a1
    movem.l %a2/%a3, -(%sp)
    movec   %vbr, %a3
    lea     .Lprobe_vbr, %a0
    lea     .Lprobe_byte_fail, %a2
    move.l  %a2, 8(%a0)         /* vector 2: Bus Error */
    movec   %a0, %vbr
    move.l  %sp, %a2
    moveq   #0, %d0
    tst.b   (%a1)
    nop
    moveq   #1, %d0
.Lprobe_byte_fail:
    move.l  %a2, %sp
    movec   %a3, %vbr
    movem.l (%sp)+, %a2/%a3
    rts

/* int x68k_probe_long_asm(uint32_t addr, uint32_t val)
 * Writes val to *(uint32_t*)addr and reads it back; returns 1 on match, 0 on mismatch or Bus Error.
 * Adapted from René Rebe's arch/m68k/x68k/boot/head.S. */
    .globl x68k_probe_long_asm
x68k_probe_long_asm:
    move.l  4(%sp), %a1
    move.l  8(%sp), %d1
    movem.l %a2/%a3, -(%sp)
    movec   %vbr, %a3
    lea     .Lprobe_vbr, %a0
    lea     .Lprobe_long_fail, %a2
    move.l  %a2, 8(%a0)         /* vector 2: Bus Error */
    movec   %a0, %vbr
    move.l  %sp, %a2
    moveq   #0, %d0
    move.l  %d1, (%a1)
    nop
    cmp.l   (%a1), %d1
    bne.s   .Lprobe_long_fail
    moveq   #1, %d0
.Lprobe_long_fail:
    move.l  %a2, %sp
    movec   %a3, %vbr
    movem.l (%sp)+, %a2/%a3
    rts

/* [[noreturn]] void x68k_rom_reset_asm(void)
 * Re-enter the X68030 IPL ROM with MMU and caches disabled and peripherals reset.
 * Ported from René Rebe's arch/m68k/x68k/reset.S. */
    .align 4
    .globl x68k_rom_reset_asm
x68k_rom_reset_asm:
    move.w  #0x2700, %sr
    /* Disable and invalidate both 68030 caches */
    move.l  #0x0808, %d0
    movec   %d0, %cacr
    /* Disable 68030 PMMU & transparent translation */
    clr.l   -(%sp)
    pmove   (%sp), %tc
    pflusha
    pmove   (%sp), %tt0
    pmove   (%sp), %tt1
    addq.l  #4, %sp
    moveq   #0, %d0
    movec   %d0, %vbr
    /* Pulse external RESET line so hardware returns to power-on state */
    reset
    lea     0x00FF0000, %a0
    move.l  (%a0)+, %sp
    move.l  (%a0), %a0
    jmp     (%a0)

    .section .bss
    .align 4
.Lprobe_vbr:
    .space  16
