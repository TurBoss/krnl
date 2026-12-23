/* NeXT Computer / NeXTcube / NeXTstation kernel entry and ROM reset trampoline */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

    .section .text.start, "ax"
    .globl _start
_start:
    move.w  #0x2700, %sr

    /* NeXT boot ROM keeps struct mon_global* in slot 1 of its VBR table.
     * Guard against VBR == 0 (e.g. direct QEMU -kernel boot without ROM monitor). */
    movec   %vbr, %a0
    moveq   #0, %d2
    move.l  %a0, %d0
    beq.s   .Lno_mg
    move.l  4(%a0), %d2
.Lno_mg:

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

    /* Call hal_main(uint32_t mon_global) */
    move.l  %d2, -(%sp)
    jsr     hal_main

.Lhalt:
    stop    #0x2700
    bra.s   .Lhalt

/* void next_rom_reset_asm(uint32_t rom_base, uint32_t is_040)
 * Re-enter the NeXT boot ROM with MMU and caches disabled (adapted from René Rebe's reset.S). */
    .text
    .align 4
    .globl next_rom_reset_asm
next_rom_reset_asm:
    move.w  #0x2700, %sr
    move.l  4(%sp), %a1         /* rom_base: 0x00000000 (030) or 0x01000000 (040) */
    tst.l   8(%sp)
    beq.s   .Lreset_030

    .chip 68040
    cpusha  %bc
    moveq   #0, %d0
    movec   %d0, %cacr
    cinva   %bc
    movec   %d0, %tc
    nop
    pflusha
    movec   %d0, %itt0
    movec   %d0, %itt1
    movec   %d0, %dtt0
    movec   %d0, %dtt1
    bra.s   .Ljump_rom

.Lreset_030:
    .chip 68030
    move.l  #0x0808, %d0
    movec   %d0, %cacr
    clr.l   -(%sp)
    pmove   (%sp), %tc
    pflusha
    pmove   (%sp), %tt0
    pmove   (%sp), %tt1
    addq.l  #4, %sp

.Ljump_rom:
    moveq   #0, %d0
    movec   %d0, %vbr
    move.l  (%a1), %sp
    move.l  4(%a1), %a0
    jmp     (%a0)
