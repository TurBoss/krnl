/* Intel i860 control registers and the fixed kernel layout of the MAGIC Station II.
 * From René Rebe's Linux arch/i860/include/asm/i860.h. */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef HAL_I860_H
#define HAL_I860_H

/* psr */
#define PSR_BR		0x00000001
#define PSR_BW		0x00000002
#define PSR_CC		0x00000004
#define PSR_LCC		0x00000008
#define PSR_IM		0x00000010
#define PSR_PIM		0x00000020
#define PSR_U		0x00000040
#define PSR_PU		0x00000080
#define PSR_IT		0x00000100
#define PSR_IN		0x00000200
#define PSR_IAT		0x00000400
#define PSR_DAT		0x00000800
#define PSR_FT		0x00001000
#define PSR_DS		0x00002000
#define PSR_DIM		0x00004000
#define PSR_KNF		0x00008000
#define PSR_TRAPS	0x00001f00
#define PSR_SC		0x003e0000	/* shift count, set by shr, read by shrd */
#define PSR_PS		0x00c00000	/* pixel size */
#define PSR_PM		0xff000000	/* pixel mask */
/* the user state in psr: what a debugger may set */
#define PSR_USER	(PSR_CC | PSR_LCC | PSR_DS | PSR_DIM | PSR_KNF | PSR_SC | PSR_PS | PSR_PM)

/* epsr */
#define EPSR_TYPE	0x000000ff
#define EPSR_IL		0x00002000
#define EPSR_WP		0x00004000
#define EPSR_INT	0x00020000
#define EPSR_BE		0x00800000
#define EPSR_OF		0x01000000
#define EPSR_OF_H	0x0100		/* for andh */
#define EPSR_TYPE_XP	2

/* dirbase */
#define DIRBASE_ATE	0x00000001
#define DIRBASE_ITI	0x00000020
#define DIRBASE_CS8	0x00000080
#define DIRBASE_RB	0x00000300
#define DIRBASE_RC	0x00000c00
#define DIRBASE_RC_FLUSH 0x00000800
#define DIRBASE_DTB	0xfffff000

/* fsr */
#define FSR_FZ		0x00000001
#define FSR_TI		0x00000002
#define FSR_RM		0x0000000c
#define FSR_U		0x00000010
#define FSR_FTE		0x00000020
#define FSR_RESULT	0x0000ee00	/* M and A underflow, overflow, inexact */
#define FSR_SI		0x00000080
#define FSR_SE		0x00000100

/* page table entries */
#define PTE_P		0x001
#define PTE_W		0x002
#define PTE_U		0x004
#define PTE_WT		0x008
#define PTE_CD		0x010
#define PTE_A		0x020
#define PTE_D		0x040
#define PTE_ALIAS	0x200	/* software: uncached, as the frame is mapped more than once in the address space */

/*
 * The CPU enters every trap at virtual 0xffffff00 with no free register.
 * The last page holds the vector and scratch words that the entry code
 * reaches as negative offsets from r0.
 */
#define I860_TRAP_PAGE		0xfffff000
#define I860_TRAP_VECTOR	0xffffff00
#define I860_TRAP_VECTOR_MAX	0xb0
#define SCR_KSP		-4	/* end of the frame a trap from user mode is saved to */
#define SCR_PSR		-8
#define SCR_R2		-12
#define SCR_R1		-16
#define SCR_EXIT	-20

/* Firmware page tables, data, stack and code: kept for restarting through it. */
#define I860_FW_START		0xfffae000
/* holds the address of its warm restart and autoboot: POST and video init run again */
#define I860_FW_RESTART		0xfffe0058

/* DRAM is identity mapped: virtual = physical. */
#define I860_LOWMEM_BASE	0xfc000000

/* Physical 0x1c000000-0x1fffffff (82380, SCSI, FDC, LAN, RTC, UART, NVRAM) at this address */
#define I860_IO_PHYS		0x1c000000
#define I860_IO_SIZE		0x04000000
#define I860_IO_VIRT		0xf8000000

/* Trap frame, the head of hal::TaskContext: storage, then fpu */
#define FR_GPR		0
#define FR_PSR		128
#define FR_EPSR		132
#define FR_FIR		136
#define FR_FSR		140
#define FR_FPR		320
#define FR_PIPE		448
#define FR_SIZE		576

/* struct FpPipe */
#define PIPE_M		0
#define PIPE_A		24
#define PIPE_L		48
#define PIPE_G		72
#define PIPE_KR		80
#define PIPE_KI		88
#define PIPE_T		96
#define PIPE_MERGE	104
#define PIPE_FSR	112
#define PIPE_USED	124

#endif
