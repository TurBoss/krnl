/* DEC Alpha OSF/1 integer division/remainder helpers (freestanding, no libgcc)
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Alpha calling convention for __divq/__divqu/__remq/__remqu/__divl/__divlu/__reml/__remlu:
 *   Inputs:  $24 ($t10) = dividend, $25 ($t11) = divisor, $23 ($t9) = return address
 *   Output:  $27 ($t12) = quotient or remainder
 *   Clobbers: NONE (all other registers, including $t0..$t8, must be preserved!)
 */

    .text
    .set noat
    .hidden __divqu, __remqu, __divq, __remq, __divlu, __remlu, __divl, __reml
    .hidden __clzdi2, __ctzdi2, __popcountdi2

/* Macro: save $0..$5 on stack, compute unsigned 64-bit divmod:
 *   $24 = dividend, $25 = divisor
 *   returns $0 = quotient, $1 = remainder
 */
.macro ALPHA_UDIVMOD64
    lda     $sp, -48($sp)
    stq     $0, 0($sp)
    stq     $1, 8($sp)
    stq     $2, 16($sp)
    stq     $3, 24($sp)
    stq     $4, 32($sp)
    stq     $5, 40($sp)

    clr     $0              /* quotient = 0 */
    clr     $1              /* remainder = 0 */
    beq     $25, 9f         /* div by 0 -> 0 */
    cmpult  $24, $25, $2
    bne     $2, 8f          /* dividend < divisor -> q=0, r=dividend */

    mov     $24, $2         /* n */
    lda     $3, 64($31)     /* bit counter = 64 */
1:
    /* shift top bit of n ($2) into remainder ($1) */
    srl     $2, 63, $4
    addq    $2, $2, $2
    addq    $1, $1, $1
    bis     $1, $4, $1
    addq    $0, $0, $0
    cmpult  $1, $25, $5
    bne     $5, 2f
    subq    $1, $25, $1
    bis     $0, 1, $0
2:
    subq    $3, 1, $3
    bne     $3, 1b
    br      $31, 9f
8:
    mov     $24, $1
9:
.endm

.macro ALPHA_RESTORE_RET reg
    mov     \reg, $27
    ldq     $0, 0($sp)
    ldq     $1, 8($sp)
    ldq     $2, 16($sp)
    ldq     $3, 24($sp)
    ldq     $4, 32($sp)
    ldq     $5, 40($sp)
    lda     $sp, 48($sp)
    ret     $31, ($23), 1
.endm

    .align 4
    .globl __divqu
    .type __divqu, @function
__divqu:
    ALPHA_UDIVMOD64
    ALPHA_RESTORE_RET $0

    .align 4
    .globl __remqu
    .type __remqu, @function
__remqu:
    ALPHA_UDIVMOD64
    ALPHA_RESTORE_RET $1

    .align 4
    .globl __divq
    .type __divq, @function
__divq:
    lda     $sp, -24($sp)
    stq     $24, 0($sp)
    stq     $25, 8($sp)
    stq     $23, 16($sp)
    xor     $24, $25, $27
    bge     $24, 1f
    subq    $31, $24, $24
1:
    bge     $25, 2f
    subq    $31, $25, $25
2:
    lda     $sp, -8($sp)
    stq     $27, 0($sp)
    bsr     $23, __divqu
    ldq     $24, 0($sp)
    lda     $sp, 8($sp)
    bge     $24, 3f
    subq    $31, $27, $27
3:
    ldq     $24, 0($sp)
    ldq     $25, 8($sp)
    ldq     $23, 16($sp)
    lda     $sp, 24($sp)
    ret     $31, ($23), 1

    .align 4
    .globl __remq
    .type __remq, @function
__remq:
    lda     $sp, -24($sp)
    stq     $24, 0($sp)
    stq     $25, 8($sp)
    stq     $23, 16($sp)
    bge     $24, 1f
    subq    $31, $24, $24
1:
    bge     $25, 2f
    subq    $31, $25, $25
2:
    bsr     $23, __remqu
    ldq     $24, 0($sp)
    bge     $24, 3f
    subq    $31, $27, $27
3:
    ldq     $25, 8($sp)
    ldq     $23, 16($sp)
    lda     $sp, 24($sp)
    ret     $31, ($23), 1

    .align 4
    .globl __divlu
    .type __divlu, @function
__divlu:
    lda     $sp, -24($sp)
    stq     $24, 0($sp)
    stq     $25, 8($sp)
    stq     $23, 16($sp)
    zapnot  $24, 0x0f, $24
    zapnot  $25, 0x0f, $25
    bsr     $23, __divqu
    addl    $27, $31, $27
    ldq     $24, 0($sp)
    ldq     $25, 8($sp)
    ldq     $23, 16($sp)
    lda     $sp, 24($sp)
    ret     $31, ($23), 1

    .align 4
    .globl __remlu
    .type __remlu, @function
__remlu:
    lda     $sp, -24($sp)
    stq     $24, 0($sp)
    stq     $25, 8($sp)
    stq     $23, 16($sp)
    zapnot  $24, 0x0f, $24
    zapnot  $25, 0x0f, $25
    bsr     $23, __remqu
    addl    $27, $31, $27
    ldq     $24, 0($sp)
    ldq     $25, 8($sp)
    ldq     $23, 16($sp)
    lda     $sp, 24($sp)
    ret     $31, ($23), 1

    .align 4
    .globl __divl
    .type __divl, @function
__divl:
    lda     $sp, -24($sp)
    stq     $24, 0($sp)
    stq     $25, 8($sp)
    stq     $23, 16($sp)
    addl    $24, $31, $24
    addl    $25, $31, $25
    bsr     $23, __divq
    addl    $27, $31, $27
    ldq     $24, 0($sp)
    ldq     $25, 8($sp)
    ldq     $23, 16($sp)
    lda     $sp, 24($sp)
    ret     $31, ($23), 1

    .align 4
    .globl __reml
    .type __reml, @function
__reml:
    lda     $sp, -24($sp)
    stq     $24, 0($sp)
    stq     $25, 8($sp)
    stq     $23, 16($sp)
    addl    $24, $31, $24
    addl    $25, $31, $25
    bsr     $23, __remq
    addl    $27, $31, $27
    ldq     $24, 0($sp)
    ldq     $25, 8($sp)
    ldq     $23, 16($sp)
    lda     $sp, 24($sp)
    ret     $31, ($23), 1

/* EV56-compatible bit-count helpers (standard Alpha ABI: $16 -> $0, return via $26). */
    .align 4
    .globl __clzdi2
    .type __clzdi2, @function
__clzdi2:
    clr     $0
    bne     $16, 1f
    lda     $0, 64($31)
    ret     $31, ($26), 1
1:
    srl     $16, 32, $1
    bne     $1, 2f
    addq    $0, 32, $0
    sll     $16, 32, $16
2:
    srl     $16, 48, $1
    bne     $1, 3f
    addq    $0, 16, $0
    sll     $16, 16, $16
3:
    srl     $16, 56, $1
    bne     $1, 4f
    addq    $0, 8, $0
    sll     $16, 8, $16
4:
    srl     $16, 60, $1
    bne     $1, 5f
    addq    $0, 4, $0
    sll     $16, 4, $16
5:
    srl     $16, 62, $1
    bne     $1, 6f
    addq    $0, 2, $0
    sll     $16, 2, $16
6:
    srl     $16, 63, $1
    bne     $1, 7f
    addq    $0, 1, $0
7:
    ret     $31, ($26), 1

    .align 4
    .globl __ctzdi2
    .type __ctzdi2, @function
__ctzdi2:
    clr     $0
    bne     $16, 1f
    lda     $0, 64($31)
    ret     $31, ($26), 1
1:
    sll     $16, 32, $1
    bne     $1, 2f
    addq    $0, 32, $0
    srl     $16, 32, $16
2:
    sll     $16, 48, $1
    bne     $1, 3f
    addq    $0, 16, $0
    srl     $16, 16, $16
3:
    sll     $16, 56, $1
    bne     $1, 4f
    addq    $0, 8, $0
    srl     $16, 8, $16
4:
    sll     $16, 60, $1
    bne     $1, 5f
    addq    $0, 4, $0
    srl     $16, 4, $16
5:
    sll     $16, 62, $1
    bne     $1, 6f
    addq    $0, 2, $0
    srl     $16, 2, $16
6:
    sll     $16, 63, $1
    bne     $1, 7f
    addq    $0, 1, $0
7:
    ret     $31, ($26), 1

    .align 4
    .globl __popcountdi2
    .type __popcountdi2, @function
__popcountdi2:
    clr     $0
    beq     $16, 2f
1:
    subq    $16, 1, $1
    and     $16, $1, $16
    addq    $0, 1, $0
    bne     $16, 1b
2:
    ret     $31, ($26), 1
