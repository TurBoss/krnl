/* bootargs of /chosen, read through the Open Firmware client interface */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

/* For _start, with r5 = client interface: it only works in the translation and on the stack of the firmware. */
.macro OF_BOOTARGS
    cmplwi  %r5, 0
    beq     9f
    mr      %r31, %r5
    stwu    %r1, -64(%r1)
    lis     %r30, of_find_chosen@ha
    addi    %r30, %r30, of_find_chosen@l
    mr      %r3, %r30
    mtctr   %r31
    bctrl
    lwz     %r4, 16(%r30)
    cmpwi   %r4, -1
    beq     8f
    addi    %r3, %r30, of_get_bootargs - of_find_chosen
    stw     %r4, 12(%r3)
    mtctr   %r31
    bctrl
8:
    addi    %r1, %r1, 64
    mr      %r5, %r31
9:
.endm

.section .data
.balign 8
.globl hal_bootargs
hal_bootargs:
    .space 256
of_find_chosen:
    .long of_finddevice_name, 1, 1, of_chosen_name, -1
of_get_bootargs:
    .long of_getprop_name, 4, 1, 0, of_bootargs_name, hal_bootargs, 255, 0
of_finddevice_name: .asciz "finddevice"
of_getprop_name:    .asciz "getprop"
of_chosen_name:     .asciz "/chosen"
of_bootargs_name:   .asciz "bootargs"
