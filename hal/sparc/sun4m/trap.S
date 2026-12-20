/* SPARC32 Sun4m (SPARCv8) trap table, window spill/fill, and user-mode entry */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * TrapFrame32 layout (96 bytes, 8-byte aligned):
 *   +0x00: g[0..7]  (32 bytes; g[0] unused, g[1..7] = %g1..%g7)
 *   +0x20: o[0..7]  (32 bytes; trapped %o0..%o7 == trap window %i0..%i7)
 *   +0x40: psr      (4 bytes)
 *   +0x44: pc       (4 bytes)
 *   +0x48: npc      (4 bytes)
 *   +0x4C: y        (4 bytes)
 *   +0x50: tt       (4 bytes)
 *   +0x54: sfsr     (4 bytes)
 *   +0x58: sfar     (4 bytes)
 *   +0x5C: pad      (4 bytes)
 */
.equ TF_SIZE, 96
.equ TF_G,    0x00
.equ TF_O,    0x20
.equ TF_PSR,  0x40
.equ TF_PC,   0x44
.equ TF_NPC,  0x48
.equ TF_Y,    0x4C
.equ TF_TT,   0x50
.equ TF_SFSR, 0x54
.equ TF_SFAR, 0x58

/* Each SPARCv8 trap table entry is 16 bytes (4 instructions). */
.macro TRAP_VEC tt
    rd      %psr, %l0
    ba      sparc32_common_trap
    mov     \tt, %l3
    nop
.endm

.macro TRAP_JUMP target
    rd      %psr, %l0
    ba      \target
    nop
    nop
.endm

.section .text.traptable, "ax"
.balign 4096
.global sparc32_trap_table
sparc32_trap_table:
    /* 0x00 - 0x0F */
    TRAP_VEC 0x00                       /* 0x00: Reset */
    TRAP_VEC 0x01                       /* 0x01: Instruction access exception */
    TRAP_VEC 0x02                       /* 0x02: Illegal instruction */
    TRAP_VEC 0x03                       /* 0x03: Privileged instruction */
    TRAP_VEC 0x04                       /* 0x04: FP disabled */
    TRAP_JUMP sparc32_win_overflow      /* 0x05: Window overflow */
    TRAP_JUMP sparc32_win_underflow     /* 0x06: Window underflow */
    TRAP_VEC 0x07                       /* 0x07: Mem address not aligned */
    TRAP_VEC 0x08                       /* 0x08: FP exception */
    TRAP_VEC 0x09                       /* 0x09: Data access exception */
    TRAP_VEC 0x0A                       /* 0x0A: Tag overflow */
    TRAP_VEC 0x0B                       /* 0x0B: Watchpoint */
    TRAP_VEC 0x0C
    TRAP_VEC 0x0D
    TRAP_VEC 0x0E
    TRAP_VEC 0x0F

    /* 0x10 - 0x1F: Hardware interrupts (IRL 1..15) */
    TRAP_VEC 0x10
    TRAP_VEC 0x11                       /* IRL 1 */
    TRAP_VEC 0x12                       /* IRL 2 */
    TRAP_VEC 0x13                       /* IRL 3 */
    TRAP_VEC 0x14                       /* IRL 4 */
    TRAP_VEC 0x15                       /* IRL 5 */
    TRAP_VEC 0x16                       /* IRL 6 */
    TRAP_VEC 0x17                       /* IRL 7 */
    TRAP_VEC 0x18                       /* IRL 8 */
    TRAP_VEC 0x19                       /* IRL 9 */
    TRAP_VEC 0x1A                       /* IRL 10: System timer */
    TRAP_VEC 0x1B                       /* IRL 11 */
    TRAP_VEC 0x1C                       /* IRL 12: Serial ZS0 */
    TRAP_VEC 0x1D                       /* IRL 13 */
    TRAP_VEC 0x1E                       /* IRL 14: CPU timer */
    TRAP_VEC 0x1F                       /* IRL 15: NMI */

    /* 0x20 - 0x7F */
    .set _v, 0x20
    .rept 0x60
        TRAP_VEC _v
        .set _v, _v + 1
    .endr

    /* 0x80 - 0xFF: Software traps (ta 0x00 .. ta 0x7F) */
    TRAP_VEC 0x80                       /* ta 0 */
    TRAP_VEC 0x81                       /* ta 1: debug breakpoint */
    TRAP_VEC 0x82                       /* ta 2 */
    TRAP_VEC 0x83                       /* ta 3: ST_FLUSH_WINDOWS */
    .set _v, 0x84
    .rept 0x7C
        TRAP_VEC _v
        .set _v, _v + 1
    .endr

.section .text

/*
 * Window Overflow (trap 0x05):
 * Entered with ET=0, CWP already decremented into the invalid window.
 * Save %g1 in %l7, rotate WIM right by 1 (mod 8), spill the window at CWP-1.
 */
sparc32_win_overflow:
    mov     %g1, %l7
    rd      %wim, %l3
    srl     %l3, 1, %l4
    sll     %l3, 7, %l5
    or      %l4, %l5, %g1
    and     %g1, 0xFF, %g1
    save
    wr      %g1, %g0, %wim
    nop; nop; nop
    st      %l0, [%sp + 0x00]
    st      %l1, [%sp + 0x04]
    st      %l2, [%sp + 0x08]
    st      %l3, [%sp + 0x0C]
    st      %l4, [%sp + 0x10]
    st      %l5, [%sp + 0x14]
    st      %l6, [%sp + 0x18]
    st      %l7, [%sp + 0x1C]
    st      %i0, [%sp + 0x20]
    st      %i1, [%sp + 0x24]
    st      %i2, [%sp + 0x28]
    st      %i3, [%sp + 0x2C]
    st      %i4, [%sp + 0x30]
    st      %i5, [%sp + 0x34]
    st      %i6, [%sp + 0x38]
    st      %i7, [%sp + 0x3C]
    restore
    mov     %l7, %g1
    wr      %l0, %g0, %psr
    nop; nop; nop
    jmpl    %l1, %g0
    rett    %l2

/*
 * Window Underflow (trap 0x06):
 * Rotate WIM left by 1 (mod 8), restore twice into target window, reload 16 regs.
 */
sparc32_win_underflow:
    rd      %wim, %l3
    sll     %l3, 1, %l4
    srl     %l3, 7, %l5
    or      %l4, %l5, %l3
    and     %l3, 0xFF, %l3
    wr      %l3, %g0, %wim
    nop; nop; nop
    restore
    restore
    ld      [%sp + 0x00], %l0
    ld      [%sp + 0x04], %l1
    ld      [%sp + 0x08], %l2
    ld      [%sp + 0x0C], %l3
    ld      [%sp + 0x10], %l4
    ld      [%sp + 0x14], %l5
    ld      [%sp + 0x18], %l6
    ld      [%sp + 0x1C], %l7
    ld      [%sp + 0x20], %i0
    ld      [%sp + 0x24], %i1
    ld      [%sp + 0x28], %i2
    ld      [%sp + 0x2C], %i3
    ld      [%sp + 0x30], %i4
    ld      [%sp + 0x34], %i5
    ld      [%sp + 0x38], %i6
    ld      [%sp + 0x3C], %i7
    save
    save
    wr      %l0, %g0, %psr
    nop; nop; nop
    jmpl    %l1, %g0
    rett    %l2

/*
 * Common trap handler:
 * On entry: ET=0, %l0 = %psr, %l1 = PC, %l2 = nPC, %l3 = tt.
 */
sparc32_common_trap:
    /* Check PS (bit 6 of %psr): 0 = from user, 1 = from kernel. */
    andcc   %l0, 0x40, %g0
    bnz     1f
    nop
    /* From user: switch to kernel trap stack. */
    sethi   %hi(_trap_stack_top), %sp
    or      %sp, %lo(_trap_stack_top), %sp
    ba      2f
    sub     %sp, TF_SIZE + 96, %sp
1:
    /* From kernel: allocate frame below trapped %sp (%i6). */
    sub     %i6, TF_SIZE + 96, %sp
2:
    /* Save globals, trapped %o0..%o7 (%i0..%i7), PSR, PC, nPC, Y, TT into [sp + 96]. */
    add     %sp, 96, %l4
    st      %g0, [%l4 + TF_G + 0x00]
    st      %g1, [%l4 + TF_G + 0x04]
    st      %g2, [%l4 + TF_G + 0x08]
    st      %g3, [%l4 + TF_G + 0x0C]
    st      %g4, [%l4 + TF_G + 0x10]
    st      %g5, [%l4 + TF_G + 0x14]
    st      %g6, [%l4 + TF_G + 0x18]
    st      %g7, [%l4 + TF_G + 0x1C]

    st      %i0, [%l4 + TF_O + 0x00]
    st      %i1, [%l4 + TF_O + 0x04]
    st      %i2, [%l4 + TF_O + 0x08]
    st      %i3, [%l4 + TF_O + 0x0C]
    st      %i4, [%l4 + TF_O + 0x10]
    st      %i5, [%l4 + TF_O + 0x14]
    st      %i6, [%l4 + TF_O + 0x18]
    st      %i7, [%l4 + TF_O + 0x1C]

    st      %l0, [%l4 + TF_PSR]
    st      %l1, [%l4 + TF_PC]
    st      %l2, [%l4 + TF_NPC]
    rd      %y, %l5
    st      %l5, [%l4 + TF_Y]
    st      %l3, [%l4 + TF_TT]

    /* Read SRMMU SFSR (ASI 0x04, 0x300) and SFAR (ASI 0x04, 0x400) for fault traps. */
    cmp     %l3, 0x01
    be      3f
    cmp     %l3, 0x09
    bne     4f
    nop
3:
    mov     0x300, %g1
    lda     [%g1] 0x04, %g2             /* SFSR */
    mov     0x400, %g1
    lda     [%g1] 0x04, %g3             /* SFAR */
    st      %g2, [%l4 + TF_SFSR]
    ba      5f
    st      %g3, [%l4 + TF_SFAR]
4:
    st      %g0, [%l4 + TF_SFSR]
    st      %g0, [%l4 + TF_SFAR]
5:
    /*
     * If trapped from user mode, spill ALL valid user register windows to their
     * user stacks right now while the user SRMMU context is still active!
     * Then set WIM = 1 << ((trap_cwp + 1) & 7) so kernel code has 7 free windows
     * and zero user windows remain in the register file.
     */
    andcc   %l0, 0x40, %g0
    bnz     6f
    nop

    /* Spill user windows using %g1=old_wim, %g2=steps, %g3=tmp, %g4=tmp (all saved in TrapFrame). */
    rd      %wim, %g1
    mov     0, %g2
    wr      %g0, %g0, %wim
    nop; nop; nop
.Lspill_user:
    restore
    add     %g2, 1, %g2
    rd      %psr, %g3
    and     %g3, 0x07, %g3
    mov     1, %g4
    sll     %g4, %g3, %g4
    andcc   %g1, %g4, %g0
    bnz     .Lspill_done
    nop
    /* Spill this user window to [%sp]. */
    st      %l0, [%sp + 0x00]
    st      %l1, [%sp + 0x04]
    st      %l2, [%sp + 0x08]
    st      %l3, [%sp + 0x0C]
    st      %l4, [%sp + 0x10]
    st      %l5, [%sp + 0x14]
    st      %l6, [%sp + 0x18]
    st      %l7, [%sp + 0x1C]
    st      %i0, [%sp + 0x20]
    st      %i1, [%sp + 0x24]
    st      %i2, [%sp + 0x28]
    st      %i3, [%sp + 0x2C]
    st      %i4, [%sp + 0x30]
    st      %i5, [%sp + 0x34]
    st      %i6, [%sp + 0x38]
    st      %i7, [%sp + 0x3C]
    ba      .Lspill_user
    nop
.Lspill_done:
    /* Walk back %g2 windows via `save` to return to the trap window. */
    subcc   %g2, 1, %g2
    save
    bnz     .Lspill_done
    nop
    /* Set WIM = 1 << ((trap_cwp + 1) & 7). */
    and     %l0, 0x07, %g1
    add     %g1, 1, %g1
    and     %g1, 0x07, %g1
    mov     1, %g2
    sll     %g2, %g1, %g2
    wr      %g2, %g0, %wim
    nop; nop; nop

6:
    /* Re-enable traps (ET=1) with PIL=15 so nested window traps work in C++. */
    rd      %psr, %g1
    or      %g1, 0x0F20, %g1            /* PIL=15 | ET=1 */
    wr      %g1, %g0, %psr
    nop; nop; nop

    /* Call C++ dispatcher: hal_trap_dispatch(TrapFrame32* frame). */
    call    hal_trap_dispatch
    mov     %l4, %o0

    /* Disable traps (ET=0) for return sequence. */
    rd      %psr, %g1
    andn    %g1, 0x20, %g1
    wr      %g1, %g0, %psr
    nop; nop; nop

    /* Reload trapped window's %o0..%o7 (%i0..%i7), PC, nPC, Y, PSR. */
    ld      [%l4 + TF_O + 0x00], %i0
    ld      [%l4 + TF_O + 0x04], %i1
    ld      [%l4 + TF_O + 0x08], %i2
    ld      [%l4 + TF_O + 0x0C], %i3
    ld      [%l4 + TF_O + 0x10], %i4
    ld      [%l4 + TF_O + 0x14], %i5
    ld      [%l4 + TF_O + 0x18], %i6
    ld      [%l4 + TF_O + 0x1C], %i7

    ld      [%l4 + TF_PC], %l1
    ld      [%l4 + TF_NPC], %l2
    ld      [%l4 + TF_Y], %l5
    wr      %l5, %g0, %y
    ld      [%l4 + TF_PSR], %l0

    /* Patch %l0 with current CWP and ET=0, S=1. */
    rd      %psr, %g1
    and     %g1, 0x07, %g1              /* current CWP */
    andn    %l0, 0x3F, %l0              /* clear old CWP + ET */
    or      %l0, %g1, %l0
    or      %l0, 0x80, %l0              /* ensure S=1 before rett */

    /* If returning to user (PS==0), fill target user window (CWP+1) from [%i6] and set WIM=1<<((CWP+2)&7). */
    andcc   %l0, 0x40, %g0
    bnz     7f
    nop

    /* Set WIM = 1 << ((CWP + 2) & 7) so window CWP+1 is valid. */
    add     %g1, 2, %g2
    and     %g2, 0x07, %g2
    mov     1, %g3
    sll     %g3, %g2, %g3
    wr      %g3, %g0, %wim
    nop; nop; nop
    ba      8f
    nop

7:
    /* Returning to kernel (PS==1): if target window (CWP+1) was spilled into WIM, rotate WIM left and reload it. */
    add     %g1, 1, %g2
    and     %g2, 0x07, %g2
    mov     1, %g3
    sll     %g3, %g2, %g3
    rd      %wim, %g2
    andcc   %g2, %g3, %g0
    bz      9f
    nop
    sll     %g2, 1, %g3
    srl     %g2, 7, %g2
    or      %g2, %g3, %g2
    and     %g2, 0xFF, %g2
    wr      %g2, %g0, %wim
    nop; nop; nop

8:
    restore
    ld      [%sp + 0x00], %l0
    ld      [%sp + 0x04], %l1
    ld      [%sp + 0x08], %l2
    ld      [%sp + 0x0C], %l3
    ld      [%sp + 0x10], %l4
    ld      [%sp + 0x14], %l5
    ld      [%sp + 0x18], %l6
    ld      [%sp + 0x1C], %l7
    ld      [%sp + 0x20], %i0
    ld      [%sp + 0x24], %i1
    ld      [%sp + 0x28], %i2
    ld      [%sp + 0x2C], %i3
    ld      [%sp + 0x30], %i4
    ld      [%sp + 0x34], %i5
    ld      [%sp + 0x38], %i6
    ld      [%sp + 0x3C], %i7
    save
9:
    /* Restore globals %g1..%g7 last (after using %g1..%g3). */
    ld      [%l4 + TF_G + 0x04], %g1
    ld      [%l4 + TF_G + 0x08], %g2
    ld      [%l4 + TF_G + 0x0C], %g3
    ld      [%l4 + TF_G + 0x10], %g4
    ld      [%l4 + TF_G + 0x14], %g5
    ld      [%l4 + TF_G + 0x18], %g6
    ld      [%l4 + TF_G + 0x1C], %g7

    wr      %l0, %g0, %psr
    nop; nop; nop
    jmpl    %l1, %g0
    rett    %l2

/*
 * [[noreturn]] void hal_enter_user_mode_asm(const TrapFrame32* frame);
 * Enters user mode directly from a TrapFrame32 (used for initial task start).
 */
.global hal_enter_user_mode_asm
hal_enter_user_mode_asm:
    /* Disable traps (ET=0) and reset CWP=0, S=1, PS=0, PIL=0, EF=1. */
    mov     %o0, %g4                    /* frame pointer in %g4 */
    rd      %psr, %g1
    sethi   %hi(0xFF000000), %g2
    and     %g1, %g2, %g1
    sethi   %hi(0x00001080), %g2        /* EF=1, S=1, PS=0, ET=0, PIL=0, CWP=0 */
    or      %g2, %lo(0x00001080), %g2
    or      %g1, %g2, %g1
    wr      %g1, %g0, %psr
    nop; nop; nop

    /* WIM = 1 << 2 (window 1 is user window, window 2 is invalid). */
    mov     4, %g2
    wr      %g2, %g0, %wim
    nop; nop; nop

    ld      [%g4 + TF_O + 0x00], %i0
    ld      [%g4 + TF_O + 0x04], %i1
    ld      [%g4 + TF_O + 0x08], %i2
    ld      [%g4 + TF_O + 0x0C], %i3
    ld      [%g4 + TF_O + 0x10], %i4
    ld      [%g4 + TF_O + 0x14], %i5
    ld      [%g4 + TF_O + 0x18], %i6
    ld      [%g4 + TF_O + 0x1C], %i7

    ld      [%g4 + TF_PC], %l1
    ld      [%g4 + TF_NPC], %l2
    ld      [%g4 + TF_Y], %l5
    wr      %l5, %g0, %y

    /* Load user window (window 1) from [user_sp]. */
    restore
    ld      [%sp + 0x00], %l0
    ld      [%sp + 0x04], %l1
    ld      [%sp + 0x08], %l2
    ld      [%sp + 0x0C], %l3
    ld      [%sp + 0x10], %l4
    ld      [%sp + 0x14], %l5
    ld      [%sp + 0x18], %l6
    ld      [%sp + 0x1C], %l7
    ld      [%sp + 0x20], %i0
    ld      [%sp + 0x24], %i1
    ld      [%sp + 0x28], %i2
    ld      [%sp + 0x2C], %i3
    ld      [%sp + 0x30], %i4
    ld      [%sp + 0x34], %i5
    ld      [%sp + 0x38], %i6
    ld      [%sp + 0x3C], %i7
    save

    ld      [%g4 + TF_G + 0x04], %g1
    ld      [%g4 + TF_G + 0x08], %g2
    ld      [%g4 + TF_G + 0x0C], %g3
    ld      [%g4 + TF_G + 0x14], %g5
    ld      [%g4 + TF_G + 0x18], %g6
    ld      [%g4 + TF_G + 0x1C], %g7
    ld      [%g4 + TF_G + 0x10], %g4    /* restore %g4 last */

    jmpl    %l1, %g0
    rett    %l2
