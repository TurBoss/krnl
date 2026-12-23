/* i860 trap entry and exit, FP pipeline save and restore, TLB and cache control.
 * From René Rebe's Linux arch/i860/kernel/entry.S and arch/i860/mm/cache.S. */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

#include "i860.h"

#define GPR(n)	(FR_GPR + 4 * (n))
#define FPR(n)	(FR_FPR + 4 * (n))
#define PT_PSR	FR_PSR
#define PT_EPSR	FR_EPSR
#define PT_FIR	FR_FIR
#define PT_FSR	FR_FSR
#define PT_PIPE	FR_PIPE
#define ENTRY(name)	.globl name; .align 8; name:

	.text

/*
 * Copied to the trap vector at 0xffffff00. On entry U = IM = 0 and no
 * register is free, so r1, r2 and psr go to scratch words in the trap page.
 * The trap bits are cleared before the first bri, which would otherwise
 * be a trap return.
 */
	.align	8
ENTRY(i860_trap_vector)
	/* as the Stardent kernel: let the pipelines settle */
	nop
	nop
	nop
	nop
	nop
	nop
	nop
	nop
	st.l	%r1,SCR_R1(%r0)
	st.l	%r2,SCR_R2(%r0)
	ld.c	%psr,%r1
	st.l	%r1,SCR_PSR(%r0)
	/* KNF, DS, DIM stay in the saved psr: live, KNF would kill a kernel FP instruction */
	andnot	PSR_TRAPS | PSR_KNF | PSR_DS | PSR_DIM,%r1,%r1
	st.c	%r1,%psr
	and	PSR_PU,%r1,%r0
	bc	1f
	ld.l	SCR_KSP(%r0),%r2	/* from user mode: kernel stack */
1:	orh	[i860_trap_entry]@h,%r0,%r1
	or	[i860_trap_entry]@l,%r1,%r1
	bri	%r1
	nop
ENTRY(i860_trap_vector_end)

/* A trap from user mode saves into the task's context, one from the kernel below its stack pointer. */
ENTRY(i860_trap_entry)
	/* the first add below sets EPSR.OF, which belongs to the interrupted code */
	ld.c	%epsr,%r1
	andnot	15,%r2,%r2
	adds	-FR_SIZE,%r2,%r2
	st.l	%r3,GPR(3)(%r2)
	st.l	%r4,GPR(4)(%r2)
	st.l	%r5,GPR(5)(%r2)
	st.l	%r6,GPR(6)(%r2)
	st.l	%r7,GPR(7)(%r2)
	st.l	%r8,GPR(8)(%r2)
	st.l	%r9,GPR(9)(%r2)
	st.l	%r10,GPR(10)(%r2)
	st.l	%r11,GPR(11)(%r2)
	st.l	%r12,GPR(12)(%r2)
	st.l	%r13,GPR(13)(%r2)
	st.l	%r14,GPR(14)(%r2)
	st.l	%r15,GPR(15)(%r2)
	st.l	%r16,GPR(16)(%r2)
	st.l	%r17,GPR(17)(%r2)
	st.l	%r18,GPR(18)(%r2)
	st.l	%r19,GPR(19)(%r2)
	st.l	%r20,GPR(20)(%r2)
	st.l	%r21,GPR(21)(%r2)
	st.l	%r22,GPR(22)(%r2)
	st.l	%r23,GPR(23)(%r2)
	st.l	%r24,GPR(24)(%r2)
	st.l	%r25,GPR(25)(%r2)
	st.l	%r26,GPR(26)(%r2)
	st.l	%r27,GPR(27)(%r2)
	st.l	%r28,GPR(28)(%r2)
	st.l	%r29,GPR(29)(%r2)
	st.l	%r30,GPR(30)(%r2)
	st.l	%r31,GPR(31)(%r2)
	st.l	%r0,GPR(0)(%r2)
	ld.l	SCR_R1(%r0),%r4
	st.l	%r4,GPR(1)(%r2)
	ld.l	SCR_R2(%r0),%r4
	st.l	%r4,GPR(2)(%r2)
	ld.l	SCR_PSR(%r0),%r4
	st.l	%r4,PT_PSR(%r2)
	/* only the first read of fir after a trap returns the trap address */
	ld.c	%fir,%r4
	st.l	%r4,PT_FIR(%r2)
	st.l	%r1,PT_EPSR(%r2)
	ld.c	%fsr,%r4
	st.l	%r4,PT_FSR(%r2)
	/* kernel FP state: round to nearest, no FP traps, also for the saves here */
	st.c	%r0,%fsr
	fst.q	%f0,FPR(0)(%r2)
	fst.q	%f4,FPR(4)(%r2)
	fst.q	%f8,FPR(8)(%r2)
	fst.q	%f12,FPR(12)(%r2)
	fst.q	%f16,FPR(16)(%r2)
	fst.q	%f20,FPR(20)(%r2)
	fst.q	%f24,FPR(24)(%r2)
	fst.q	%f28,FPR(28)(%r2)
	/* the pipelines of user code, not for a system call, as SVR4 d0401ed0; also for
	   a pending result exception, whose value is in the last stages */
	st.l	%r0,PT_PIPE+PIPE_USED(%r2)
	ld.l	PT_PSR(%r2),%r5
	and	PSR_PU,%r5,%r0
	bc	1f
	and	PSR_IT,%r5,%r0
	bc	2f
	and	FSR_FTE,%r4,%r0
	bc	1f
	and	FSR_RESULT,%r4,%r0
	bc	1f
2:	call	i860_pipe_save
	nop
1:	mov	%r2,%r16
	ld.l	PT_PSR(%r2),%r5
	and	PSR_PU,%r5,%r0
	bc	3f
	orh	[_trap_stack_top]@h,%r0,%r2
	or	[_trap_stack_top]@l,%r2,%r2
3:	mov	%r0,%fp
	call	i860_trap_dispatch
	nop
	/* returns the frame to resume */

/* [[noreturn]] void i860_enter_frame(I860Frame* frame) */
	.globl	i860_enter_frame
i860_enter_frame:
	mov	%r16,%r2
	ld.c	%psr,%r4
	andnot	PSR_IM,%r4,%r4
	st.c	%r4,%psr
	ld.l	PT_PIPE+PIPE_USED(%r2),%r4
	bte	0,%r4,1f
	call	i860_pipe_restore
	nop
1:
	ld.l	PT_FSR(%r2),%r4
	/* U would load the first stages, whose status the restore has set */
	andnot	FSR_U,%r4,%r4
	/* not as a quad with f0: MAME drops a load to f0 as a whole, and no kernel stack unwinds back to f2/f3 */
	fld.d	FPR(2)(%r2),%f2
	fld.q	FPR(4)(%r2),%f4
	fld.q	FPR(8)(%r2),%f8
	fld.q	FPR(12)(%r2),%f12
	fld.q	FPR(16)(%r2),%f16
	fld.q	FPR(20)(%r2),%f20
	fld.q	FPR(24)(%r2),%f24
	fld.q	FPR(28)(%r2),%f28
	st.c	%r4,%fsr
	/* only OF: no add may follow up to the return */
	ld.l	PT_EPSR(%r2),%r4
	andh	EPSR_OF_H,%r4,%r4
	ld.c	%epsr,%r5
	andnoth	EPSR_OF_H,%r5,%r5
	or	%r4,%r5,%r5
	st.c	%r5,%epsr
	ld.l	GPR(3)(%r2),%r3
	ld.l	GPR(4)(%r2),%r4
	ld.l	GPR(5)(%r2),%r5
	ld.l	GPR(6)(%r2),%r6
	ld.l	GPR(7)(%r2),%r7
	ld.l	GPR(8)(%r2),%r8
	ld.l	GPR(9)(%r2),%r9
	ld.l	GPR(10)(%r2),%r10
	ld.l	GPR(11)(%r2),%r11
	ld.l	GPR(12)(%r2),%r12
	ld.l	GPR(13)(%r2),%r13
	ld.l	GPR(14)(%r2),%r14
	ld.l	GPR(15)(%r2),%r15
	ld.l	GPR(16)(%r2),%r16
	ld.l	GPR(17)(%r2),%r17
	ld.l	GPR(18)(%r2),%r18
	ld.l	GPR(19)(%r2),%r19
	ld.l	GPR(20)(%r2),%r20
	ld.l	GPR(21)(%r2),%r21
	ld.l	GPR(22)(%r2),%r22
	ld.l	GPR(23)(%r2),%r23
	ld.l	GPR(24)(%r2),%r24
	ld.l	GPR(25)(%r2),%r25
	ld.l	GPR(26)(%r2),%r26
	ld.l	GPR(27)(%r2),%r27
	ld.l	GPR(28)(%r2),%r28
	ld.l	GPR(29)(%r2),%r29
	ld.l	GPR(30)(%r2),%r30
	ld.l	GPR(31)(%r2),%r31
	/*
	 * With a trap bit set in psr, bri returns from the trap (U = PU,
	 * IM = PIM). Its delay slot still runs in supervisor mode and
	 * reloads r1 from the trap page.
	 */
	ld.l	PT_PSR(%r2),%r1
	or	PSR_IT,%r1,%r1
	st.c	%r1,%psr
	ld.l	GPR(1)(%r2),%r1
	st.l	%r1,SCR_EXIT(%r0)
	ld.l	PT_FIR(%r2),%r1
	ld.l	GPR(2)(%r2),%r2
	ld.l	SCR_EXIT(%r0),%r0
	bri	%r1
	ld.l	SCR_EXIT(%r0),%r1

/*
 * The FP pipelines, as SVR4 d0401ed8 and d04022d8: three rounds pop the stages of the
 * multiplier, adder and load pipes, last stage first, the status of the next one shows in
 * fsr. r2 = pt_regs, FTE is clear, the FP registers are saved or get reloaded after this.
 */
	.section .rodata
	.align	16
i860_pipe_const:
	.long	0, 0, 0x3f800000, 0, 0, 0x3ff00000
	.previous

#define PIPE(f, n)	PT_PIPE + PIPE_##f + (n)

	.macro	PIPE_POP n
	pfmul.ss %f0,%f0,%f16
	fst.d	%f16,PIPE(M, 8 * \n)(%r2)
	pfadd.ss %f0,%f0,%f18
	fst.d	%f18,PIPE(A, 8 * \n)(%r2)
	pfld.d	0(%r16),%f20
	fst.d	%f20,PIPE(L, 8 * \n)(%r2)
	.endm

	.macro	PIPE_READ_FSR n
	ld.c	%fsr,%r17
	nop
	nop
	nop
	st.l	%r17,PIPE(FSR, 4 * \n)(%r2)
	.endm

	.text
ENTRY(i860_pipe_save)
	st.l	%r4,PIPE(FSR, 0)(%r2)
	orh	[i860_pipe_const]@h,%r0,%r16
	or	[i860_pipe_const]@l,%r16,%r16
	fld.d	16(%r16),%f4
	PIPE_POP 0
	PIPE_READ_FSR 1
	PIPE_POP 1
	PIPE_READ_FSR 2
	PIPE_POP 2
	pfiadd.dd %f0,%f0,%f16
	fst.d	%f16,PIPE(G, 0)(%r2)
	andnot	FSR_RM | FSR_FTE,%r17,%r31
	or	4,%r31,%r31
	st.c	%r31,%fsr
	r2p1.dd	%f0,%f4,%f0
	ld.c	%fsr,%r17
	nop
	nop
	nop
	i2p1.dd	%f0,%f4,%f0
	ld.c	%fsr,%r18
	nop
	nop
	nop
	pfmul.dd %f0,%f0,%f16
	and	FSR_SE,%r17,%r0
	bc.t	1f
	fst.d	%f16,PIPE(KR, 0)(%r2)
	fxfr	%f17,%r17
	andh	0x7ff0,%r17,%r0
	bc.t	1f
	fst.d	%f16,PIPE(KR, 0)(%r2)
	orh	0x7ff0,%r17,%r17
	ixfr	%r17,%f17
	fst.d	%f16,PIPE(KR, 0)(%r2)
1:	pfmul.dd %f0,%f0,%f16
	and	FSR_SE,%r18,%r0
	bc.t	2f
	fst.d	%f16,PIPE(KI, 0)(%r2)
	fxfr	%f17,%r18
	andh	0x7ff0,%r18,%r0
	bc.t	2f
	fst.d	%f16,PIPE(KI, 0)(%r2)
	orh	0x7ff0,%r18,%r18
	ixfr	%r18,%f17
	fst.d	%f16,PIPE(KI, 0)(%r2)
2:	m12tpm.dd %f0,%f0,%f0
	ld.c	%fsr,%r17
	nop
	nop
	nop
	m12tsm.dd %f0,%f0,%f0
	pfadd.dd %f0,%f0,%f0
	pfadd.dd %f0,%f0,%f16
	pfadd.dd %f0,%f0,%f18
	and	FSR_SE,%r17,%r0
	bc.t	4f
	fst.d	%f16,PIPE(T, 0)(%r2)
	fxfr	%f17,%r17
	andh	0x8000,%r17,%r0
	bc	3f
	fiadd.dd %f18,%f0,%f16
	fxfr	%f17,%r17
3:	andh	0x7ff0,%r17,%r0
	bc.t	4f
	fst.d	%f16,PIPE(T, 0)(%r2)
	orh	0x7ff0,%r17,%r17
	ixfr	%r17,%f17
	fst.d	%f16,PIPE(T, 0)(%r2)
4:	form	%f0,%f16
	fst.d	%f16,PIPE(MERGE, 0)(%r2)
	st.c	%r0,%fsr
	or	1,%r0,%r17
	bri	%r1
	st.l	%r17,PIPE(USED, 0)(%r2)

	/* a sign preserving add, r = the status of the round */
	.macro	PIPE_ADD n, r
	fld.d	PIPE(A, 8 * \n)(%r2),%f18
	andh	0x2000,\r,%r0
	bc	1f
	fxfr	%f19,%r31
	andh	0x8000,%r31,%r0
	bc.t	3f
	pfadd.dd %f18,%f0,%f0
	br	3f
	pfsub.dd %f18,%f0,%f0
1:	fxfr	%f18,%r31
	andh	0x8000,%r31,%r0
	bc.t	3f
	pfadd.ss %f18,%f0,%f0
	br	3f
	pfsub.ss %f18,%f0,%f0
3:
	.endm

	.macro	PIPE_LOAD n, r
	andh	0x0400,\r,%r0
	bc.t	4f
	pfld.l	PIPE(L, 8 * \n)(%r2),%f0
	pfld.d	PIPE(L, 8 * \n)(%r2),%f0
4:
	.endm

	.macro	PIPE_MUL n, r
	fld.d	PIPE(M, 8 * \n)(%r2),%f16
	andh	0x1000,\r,%r0
	bc.t	5f
	pfmul.ss %f16,%f12,%f0
	pfmul3.dd %f16,%f4,%f0
5:
	.endm

	.macro	PIPE_STATUS r
	or	FSR_U,\r,%r20
	andnot	FSR_FTE,%r20,%r20
	st.c	%r20,%fsr
	.endm

/* The registers are loaded after this. */
ENTRY(i860_pipe_restore)
	st.c	%r0,%fsr
	orh	[i860_pipe_const]@h,%r0,%r16
	or	[i860_pipe_const]@l,%r16,%r16
	fld.l	8(%r16),%f12
	fld.d	16(%r16),%f4
	fld.d	PIPE(T, 0)(%r2),%f16
	fld.d	PIPE(KR, 0)(%r2),%f18
	fld.d	PIPE(KI, 0)(%r2),%f20
	pfmul.dd %f4,%f16,%f0
	r2pt.dd	%f18,%f0,%f0
	i2apt.dd %f20,%f0,%f0
	ld.l	PIPE(MERGE, 0)(%r2),%r16
	ld.l	PIPE(MERGE, 4)(%r2),%r18
	shl	16,%r16,%r20
	ixfr	%r20,%f6
	shl	16,%r18,%r20
	ixfr	%r20,%f7
	ixfr	%r16,%f8
	ixfr	%r18,%f9
	faddz	%f0,%f6,%f0
	faddz	%f0,%f8,%f0
	ld.l	PIPE(FSR, 0)(%r2),%r16
	ld.l	PIPE(FSR, 4)(%r2),%r17
	ld.l	PIPE(FSR, 8)(%r2),%r18
	PIPE_ADD 0,%r16
	PIPE_LOAD 0,%r16
	PIPE_MUL 0,%r16
	PIPE_STATUS %r16
	PIPE_ADD 1,%r17
	PIPE_LOAD 1,%r17
	PIPE_MUL 1,%r17
	PIPE_STATUS %r17
	PIPE_ADD 2,%r18
	PIPE_LOAD 2,%r18
	PIPE_MUL 2,%r18
	fld.d	PIPE(G, 0)(%r2),%f28
	andh	0x0800,%r18,%r0
	bc.t	6f
	pfiadd.ss %f28,%f0,%f0
	pfiadd.dd %f28,%f0,%f0
6:	PIPE_STATUS %r18
	bri	%r1
	nop


/* void i860_set_pgd(pgd_t *pgd): new page directory, TLB invalidated */
ENTRY(i860_set_pgd)
	orh	[i860_current_pgd]@ha,%r0,%r31
	st.l	%r16,[i860_current_pgd]@l(%r31)
	ld.c	%dirbase,%r17
	and	0x00df,%r17,%r17	/* keep DPS/BL/LB, drop DTB, ITI, RB, RC */
	or	%r16,%r17,%r17
	or	DIRBASE_ITI | DIRBASE_ATE,%r17,%r17
	st.c	%r17,%dirbase
	nop
	nop
	nop
	nop
	nop
	nop
	bri	%r1
	nop

/* Invalidate the TLB and the instruction cache. */
ENTRY(i860_flush_tlb)
	ld.c	%psr,%r16
	andnot	PSR_IM,%r16,%r17
	st.c	%r17,%psr
	ld.c	%dirbase,%r17
	or	DIRBASE_ITI,%r17,%r17
	st.c	%r17,%dirbase
	nop
	nop
	nop
	nop
	nop
	nop
	st.c	%r16,%psr
	bri	%r1
	nop

/*
 * Write back and invalidate the whole data cache: for each way (RB) flush
 * the 128 lines with dirbase.RC = 2, after the Intel reference routine.
 * The ixfr before each flush is the firmware's workaround for the XR.
 * The XR has 2 ways, the XP 4.
 */
ENTRY(i860_flush_dcache_all)
	mov	%r1,%r28
	ld.c	%psr,%r29
	andnot	PSR_IM,%r29,%r30
	st.c	%r30,%psr
	ld.c	%epsr,%r27
	and	EPSR_TYPE,%r27,%r27
	or	2,%r0,%r26
	xor	EPSR_TYPE_XP,%r27,%r0
	bnc	1f
	or	4,%r0,%r26
1:	ld.c	%dirbase,%r25
	andnot	DIRBASE_RB | DIRBASE_RC | DIRBASE_ITI,%r25,%r25
	mov	%r0,%r24
2:	or	DIRBASE_RC_FLUSH,%r25,%r23
	or	%r24,%r23,%r23
	st.c	%r23,%dirbase
	orh	[i860_flush_area]@h,%r0,%r21
	or	[i860_flush_area]@l,%r21,%r21
	adds	-32,%r21,%r21
	or	127,%r0,%r20
	adds	-1,%r0,%r19
	ld.l	32(%r21),%r31
	shl	0,%r31,%r31
	bla	%r19,%r20,3f
	nop
3:	ixfr	%r0,%f0
	bla	%r19,%r20,3b
	flush	32(%r21)++
	ld.l	-512(%r21),%r0
	addu	0x100,%r24,%r24
	adds	-1,%r26,%r26
	btne	%r0,%r26,2b
	st.c	%r25,%dirbase
	st.c	%r29,%psr
	bri	%r28
	nop
