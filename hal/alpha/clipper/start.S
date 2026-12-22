/* DEC Alpha Clipper (QEMU palcode-clipper) kernel boot entry */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

    .section .text.boot, "ax"
    .set noat
    .globl _start
    .type _start, @function
_start:
    /* Establish kernel $gp and register it with OSF/1 PALcode via wrkgp (0x37). */
    br      $27, 1f
1:
    ldgp    $gp, 0($27)
    mov     $gp, $16
    call_pal 0x37           /* wrkgp */

    /* Mask all interrupts (IPL = 7) during early bring-up. */
    lda     $16, 7($31)
    call_pal 0x35           /* swpipl */

    /* Load 64-bit addresses from PC-relative literal pool (no +/-32 KiB GP limit). */
    br      $8, .Lstart_after_lit
    .align 3
.Llit_base:
    .quad   _bss_start          /* 0 */
    .quad   _bss_end            /* 8 */
    .quad   _stack_top          /* 16 */
    .quad   alpha_entInt        /* 24 */
    .quad   alpha_entArith      /* 32 */
    .quad   alpha_entMM         /* 40 */
    .quad   alpha_entIF         /* 48 */
    .quad   alpha_entUna        /* 56 */
    .quad   alpha_entSys        /* 64 */
    .quad   hal_main            /* 72 */
.Lstart_after_lit:
    /* Align $8 up to 8 bytes (exact .Llit_base). */
    lda     $8, 7($8)
    bic     $8, 7, $8

    /* Zero .bss (8 bytes at a time). */
    ldq     $1, 0($8)
    ldq     $2, 8($8)
2:
    cmpult  $1, $2, $3
    beq     $3, 3f
    stq     $31, 0($1)
    lda     $1, 8($1)
    br      $31, 2b
3:

    /* Set up kernel boot stack. */
    ldq     $sp, 16($8)

    /* Install OSF/1 PALcode entry vectors via wrent (0x34): $16 = handler, $17 = index. */
    ldq     $16, 24($8)
    lda     $17, 0($31)
    call_pal 0x34
    ldq     $16, 32($8)
    lda     $17, 1($31)
    call_pal 0x34
    ldq     $16, 40($8)
    lda     $17, 2($31)
    call_pal 0x34
    ldq     $16, 48($8)
    lda     $17, 3($31)
    call_pal 0x34
    ldq     $16, 56($8)
    lda     $17, 4($31)
    call_pal 0x34
    ldq     $16, 64($8)
    lda     $17, 5($31)
    call_pal 0x34

    /* Jump to C++ HAL entry: hal_main() with $27 = procedure value (Alpha ABI). */
    ldq     $27, 72($8)
    jsr     $26, ($27), 0

4:
    call_pal 0x00           /* halt */
    br      $31, 4b
