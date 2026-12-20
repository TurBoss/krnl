/* ARM EABI runtime helpers (32-bit/64-bit division and memory operations) */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

#if defined(__arm__)
.syntax unified
.arm
.text

/* uint32_t __aeabi_uidiv(uint32_t n, uint32_t d)
 * {r0=q, r1=r} __aeabi_uidivmod(uint32_t n, uint32_t d)
 */
.global __aeabi_uidiv
.global __aeabi_uidivmod
.type __aeabi_uidiv, %function
.type __aeabi_uidivmod, %function
__aeabi_uidiv:
__aeabi_uidivmod:
    cmp r1, #0
    moveq r0, #0
    moveq r1, #0
    bxeq lr
    cmp r0, r1
    movlo r1, r0
    movlo r0, #0
    bxlo lr
    /* Align divisor left to numerator's MSB */
    clz r2, r0
    clz r3, r1
    sub r3, r3, r2          /* shift = clz(d) - clz(n) >= 0 */
    mov r2, #1
    lsl r1, r1, r3
    lsl r2, r2, r3
    mov ip, #0              /* quotient */
1:
    cmp r0, r1
    subhs r0, r0, r1
    addhs ip, ip, r2
    lsr r1, r1, #1
    lsrs r2, r2, #1
    bne 1b
    mov r1, r0              /* remainder */
    mov r0, ip              /* quotient */
    bx lr

/* int32_t __aeabi_idiv(int32_t n, int32_t d)
 * {r0=q, r1=r} __aeabi_idivmod(int32_t n, int32_t d)
 */
.global __aeabi_idiv
.global __aeabi_idivmod
.type __aeabi_idiv, %function
.type __aeabi_idivmod, %function
__aeabi_idiv:
__aeabi_idivmod:
    push {r4, r5, lr}
    mov r4, r0              /* sign of remainder = sign of n */
    eor r5, r0, r1          /* sign of quotient  = sign of n ^ d */
    cmp r0, #0
    rsblt r0, r0, #0
    cmp r1, #0
    rsblt r1, r1, #0
    bl __aeabi_uidivmod
    cmp r5, #0
    rsblt r0, r0, #0
    cmp r4, #0
    rsblt r1, r1, #0
    pop {r4, r5, pc}

/* {r0:r1=q, r2:r3=r} __aeabi_uldivmod(uint64_t n, uint64_t d) */
.global __aeabi_uldivmod
.type __aeabi_uldivmod, %function
__aeabi_uldivmod:
    push {lr}
    sub sp, sp, #12
    add ip, sp, #4          /* &rem (8-byte aligned) */
    str ip, [sp, #0]        /* 5th arg: uint64_t* rem */
    bl __udivmoddi4
    ldr r2, [sp, #4]
    ldr r3, [sp, #8]
    add sp, sp, #12
    pop {pc}

/* {r0:r1=q, r2:r3=r} __aeabi_ldivmod(int64_t n, int64_t d) */
.global __aeabi_ldivmod
.type __aeabi_ldivmod, %function
__aeabi_ldivmod:
    push {lr}
    sub sp, sp, #12
    add ip, sp, #4
    str ip, [sp, #0]
    bl __divmoddi4
    ldr r2, [sp, #4]
    ldr r3, [sp, #8]
    add sp, sp, #12
    pop {pc}

/* ARM EABI memory helpers (separate sections for --gc-sections) */
.section .text.__aeabi_memcpy, "ax", %progbits
.global __aeabi_memcpy
.global __aeabi_memcpy4
.global __aeabi_memcpy8
__aeabi_memcpy:
__aeabi_memcpy4:
__aeabi_memcpy8:
    b memcpy

.section .text.__aeabi_memmove, "ax", %progbits
.global __aeabi_memmove
.global __aeabi_memmove4
.global __aeabi_memmove8
__aeabi_memmove:
__aeabi_memmove4:
__aeabi_memmove8:
    b memmove

/* __aeabi_memset(void* dst, size_t n, int c) -> memset(dst, c, n) */
.section .text.__aeabi_memset, "ax", %progbits
.global __aeabi_memset
.global __aeabi_memset4
.global __aeabi_memset8
__aeabi_memset:
__aeabi_memset4:
__aeabi_memset8:
    mov r3, r1
    mov r1, r2
    mov r2, r3
    b memset

/* __aeabi_memclr(void* dst, size_t n) -> memset(dst, 0, n) */
.section .text.__aeabi_memclr, "ax", %progbits
.global __aeabi_memclr
.global __aeabi_memclr4
.global __aeabi_memclr8
__aeabi_memclr:
__aeabi_memclr4:
__aeabi_memclr8:
    mov r2, r1
    mov r1, #0
    b memset

#endif
