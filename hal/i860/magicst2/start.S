/* Samsung MAGIC Station II (i860) kernel entry from the boot block: supervisor mode,
 * interrupts off, the firmware page tables (identity, uncached) still active.
 * From René Rebe's Linux arch/i860/kernel/head.S. */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

#include "i860.h"

	.section .text.start, "ax"
	.globl	_start
_start:
	st.c	%r0,%psr
	st.c	%r0,%fsr
	/* supervisor writes honour read-only pages */
	ld.c	%epsr,%r4
	or	EPSR_WP,%r4,%r4
	st.c	%r4,%epsr

	orh	[_stack_top]@h,%r0,%sp
	or	[_stack_top]@l,%sp,%sp
	mov	%r0,%fp

	orh	[_bss_start]@h,%r0,%r4
	or	[_bss_start]@l,%r4,%r4
	orh	[_bss_end]@h,%r0,%r5
	or	[_bss_end]@l,%r5,%r5
	br	2f
	nop
1:	st.l	%r0,0(%r4)
	addu	4,%r4,%r4
2:	subs	%r4,%r5,%r0		/* CC = r4 < r5 */
	bc	1b

	call	hal_main
	nop
3:	br	3b
	nop
