/* x86_64 IDT stubs, syscall/sysret, and ring-3 trap entry/exit */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

.section .text, "ax"
.code64

.global hal_gdt_flush
.global hal_enter_user_mode_asm
.global hal_resume_user_frame_asm
.global hal_irq0_entry
.global hal_irq1_entry
.global hal_irq2_entry
.global hal_irq3_entry
.global hal_irq4_entry
.global hal_irq5_entry
.global hal_irq6_entry
.global hal_irq7_entry
.global hal_irq8_entry
.global hal_irq9_entry
.global hal_irq10_entry
.global hal_irq11_entry
.global hal_irq12_entry
.global hal_irq13_entry
.global hal_irq14_entry
.global hal_irq15_entry
.global hal_irq16_entry
.global hal_irq17_entry
.global hal_irq18_entry
.global hal_irq19_entry
.global hal_irq20_entry
.global hal_irq21_entry
.global hal_irq22_entry
.global hal_irq23_entry
.global hal_irq32_entry
.global hal_irq33_entry
.global hal_irq34_entry
.global hal_irq35_entry
.global hal_irq36_entry
.global hal_irq37_entry
.global hal_irq38_entry
.global hal_irq39_entry
.global hal_irq40_entry
.global hal_irq41_entry
.global hal_irq42_entry
.global hal_irq43_entry
.global hal_irq44_entry
.global hal_irq45_entry
.global hal_irq46_entry
.global hal_irq47_entry
.global hal_irq48_entry
.global hal_irq49_entry
.global hal_irq50_entry
.global hal_irq51_entry
.global hal_irq52_entry
.global hal_irq53_entry
.global hal_irq54_entry
.global hal_irq55_entry
.global hal_irq56_entry
.global hal_irq57_entry
.global hal_irq58_entry
.global hal_irq59_entry
.global hal_irq60_entry
.global hal_irq61_entry
.global hal_irq62_entry
.global hal_irq63_entry
.global hal_ipi_entry
.global hal_lapic_timer_entry
.global hal_spurious_entry
.global hal_int80_entry
.global hal_syscall_entry
.global hal_exc_gp_entry
.global hal_exc_pf_entry
.global hal_exc_err_entry
.global hal_exc_default_entry
.global hal_ap_trampoline_start
.global hal_ap_trampoline_end
.global hal_rdmsr_safe
.global hal_rdmsr_insn
.global hal_rdmsr_fault

/*
 * MS x64 ABI (used by UEFI): args in rcx, rdx, r8, r9.
 * void hal_gdt_flush(uint64_t gdt_ptr_addr)
 */
hal_gdt_flush:
    lgdt (%rcx)
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    /* Far return to reload CS = 0x08 */
    pushq $0x08
    lea .Lgdt_done(%rip), %rax
    pushq %rax
    lretq
.Lgdt_done:
    ret

/*
 * void hal_enter_user_mode_asm(uint64_t entry, uint64_t user_sp, uint64_t arg0)
 *   rcx = entry
 *   rdx = user_sp
 *   r8  = arg0 (passed in rdi to SysV ELF user_main)
 */
hal_enter_user_mode_asm:
    cli
    mov $0x1B, %ax        /* Ring 3 data selector (0x18 | 3) */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    /* Keep %gs selector untouched; swapgs parks kernel GS in IA32_KERNEL_GS_BASE. */

    pushq $0x1B           /* SS */
    pushq %rdx            /* RSP */
    pushq $0x00000202     /* RFLAGS: IF=1, IOPL=0, reserved bit 1=1 */
    pushq $0x23           /* CS: Ring 3 64-bit code selector (0x20 | 3) */
    pushq %rcx            /* RIP */
    mov %r8, %rdi
    xor %rax, %rax
    xor %rbx, %rbx
    xor %rcx, %rcx
    xor %rdx, %rdx
    xor %rsi, %rsi
    xor %rbp, %rbp
    xor %r8, %r8
    xor %r9, %r9
    xor %r10, %r10
    xor %r11, %r11
    xor %r12, %r12
    xor %r13, %r13
    xor %r14, %r14
    xor %r15, %r15
    swapgs
    iretq

/*
 * Resume any saved TrapFrame64 (freshly initialized or preempted) onto the
 * per-CPU kernel trap stack and iretq to Ring 3 with full register state.
 * MS x64 ABI: rcx = const TrapFrame64* tf, rdx = uint64_t kstack_top.
 */
hal_resume_user_frame_asm:
    cli
    mov $0x1B, %ax        /* Ring 3 data selector (0x18 | 3) */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    /* Keep %gs untouched so kernel IA32_GS_BASE per-CPU pointer stays intact. */
    mov %rdx, %rsp
    sub $176, %rsp        /* sizeof(TrapFrame64) == 22 * 8 == 176 */
    mov %rcx, %rsi
    mov %rsp, %rdi
    mov $22, %rcx
    cld
    rep movsq
    jmp .Ltrap_iret

.macro IRQ_STUB num vec
hal_irq\num\()_entry:
    pushq $0
    pushq $\vec
    jmp hal_trap_common
.endm

IRQ_STUB 0, 0x20
IRQ_STUB 1, 0x21
IRQ_STUB 2, 0x22
IRQ_STUB 3, 0x23
IRQ_STUB 4, 0x24
IRQ_STUB 5, 0x25
IRQ_STUB 6, 0x26
IRQ_STUB 7, 0x27
IRQ_STUB 8, 0x28
IRQ_STUB 9, 0x29
IRQ_STUB 10, 0x2A
IRQ_STUB 11, 0x2B
IRQ_STUB 12, 0x2C
IRQ_STUB 13, 0x2D
IRQ_STUB 14, 0x2E
IRQ_STUB 15, 0x2F
IRQ_STUB 16, 0x30
IRQ_STUB 17, 0x31
IRQ_STUB 18, 0x32
IRQ_STUB 19, 0x33
IRQ_STUB 20, 0x34
IRQ_STUB 21, 0x35
IRQ_STUB 22, 0x36
IRQ_STUB 23, 0x37

/* Dedicated PCIe MSI/MSI-X vectors 0x40..0x5F -> IrqId 32..63 */
IRQ_STUB 32, 0x40
IRQ_STUB 33, 0x41
IRQ_STUB 34, 0x42
IRQ_STUB 35, 0x43
IRQ_STUB 36, 0x44
IRQ_STUB 37, 0x45
IRQ_STUB 38, 0x46
IRQ_STUB 39, 0x47
IRQ_STUB 40, 0x48
IRQ_STUB 41, 0x49
IRQ_STUB 42, 0x4A
IRQ_STUB 43, 0x4B
IRQ_STUB 44, 0x4C
IRQ_STUB 45, 0x4D
IRQ_STUB 46, 0x4E
IRQ_STUB 47, 0x4F
IRQ_STUB 48, 0x50
IRQ_STUB 49, 0x51
IRQ_STUB 50, 0x52
IRQ_STUB 51, 0x53
IRQ_STUB 52, 0x54
IRQ_STUB 53, 0x55
IRQ_STUB 54, 0x56
IRQ_STUB 55, 0x57
IRQ_STUB 56, 0x58
IRQ_STUB 57, 0x59
IRQ_STUB 58, 0x5A
IRQ_STUB 59, 0x5B
IRQ_STUB 60, 0x5C
IRQ_STUB 61, 0x5D
IRQ_STUB 62, 0x5E
IRQ_STUB 63, 0x5F

hal_ipi_entry:
    pushq $0
    pushq $0xF0
    jmp hal_trap_common

hal_lapic_timer_entry:
    pushq $0
    pushq $0xF1
    jmp hal_trap_common

hal_spurious_entry:
    iretq

hal_int80_entry:
    pushq $0              /* dummy error code */
    pushq $0x80           /* vector 0x80 = legacy int $0x80 syscall */
    jmp hal_trap_common

/*
 * Fast-path x86_64 SYSCALL/SYSRET entry (IA32_LSTAR).
 * On entry from Ring 3:
 *   rcx = user RIP, r11 = user RFLAGS, rax = syscall num,
 *   rdi = arg0, rsi = arg1, rdx = arg2, rsp = user RSP, IF = 0 (FMASK).
 *   %gs:8 = per-CPU kernel trap stack top, %gs:16 = user_rsp_scratch.
 */
hal_syscall_entry:
    swapgs                /* switch to kernel IA32_GS_BASE (this Cpu record) */
    movq %rsp, %gs:16     /* save user RSP in Cpu::user_rsp_scratch */
    movq %gs:8, %rsp      /* switch to per-CPU kernel trap stack (16-byte aligned) */
    cld

    /* Construct exact TrapFrame64 layout matching hal_trap_common */
    pushq $0x1B           /* ss (Ring 3 data selector) */
    pushq %gs:16          /* rsp (user RSP) */
    pushq %r11            /* rflags */
    pushq $0x23           /* cs (Ring 3 64-bit code selector) */
    pushq %rcx            /* rip */
    pushq $0              /* error_code */
    pushq $0x80           /* vector */

    pushq %r15
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %r11
    pushq %r10
    pushq %r9
    pushq %r8
    pushq %rbp
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %rcx
    pushq %rbx
    pushq %rax

    /* MS x64 ABI: 1st arg in rcx + 32-byte shadow space; rsp is 16-byte aligned */
    mov %rsp, %rcx
    sub $32, %rsp
    call hal_trap_handler
    add $32, %rsp

    /* Use sysretq only if returning to the same syscall caller with CS=0x23 and canonical user RIP */
    test %rax, %rax
    jz .Ltrap_iret
    cmpq $0x23, 144(%rsp)
    jne .Ltrap_iret
    movq 136(%rsp), %rcx
    shrq $47, %rcx
    jnz .Ltrap_iret

    popq %rax
    popq %rbx
    addq $8, %rsp         /* skip rcx (sysretq loads RIP into rcx) */
    popq %rdx
    popq %rsi
    popq %rdi
    popq %rbp
    popq %r8
    popq %r9
    popq %r10
    addq $8, %rsp         /* skip r11 (sysretq loads RFLAGS into r11) */
    popq %r12
    popq %r13
    popq %r14
    popq %r15
    addq $16, %rsp        /* skip vector + error_code */
    popq %rcx             /* user RIP */
    addq $8, %rsp         /* skip cs */
    popq %r11             /* user RFLAGS */
    popq %rsp             /* user RSP */
    swapgs                /* restore user GS before returning to Ring 3 */
    sysretq

hal_exc_gp_entry:
    /* CPU pushed error code */
    pushq $13             /* #GP */
    jmp hal_trap_common

hal_exc_pf_entry:
    /* CPU pushed error code */
    pushq $14             /* #PF */
    jmp hal_trap_common

hal_exc_err_entry:
    /* CPU already pushed error code (vectors 8, 10, 11, 12, 17, 21) */
    pushq $0xFE
    jmp hal_trap_common

hal_exc_default_entry:
    pushq $0              /* dummy error code */
    pushq $0xFF           /* generic exception */
    jmp hal_trap_common

hal_trap_common:
    testb $3, 24(%rsp)    /* came from Ring 3? (CS.RPL != 0) */
    jz .Ltrap_from_kern
    swapgs                /* switch to kernel IA32_GS_BASE */
.Ltrap_from_kern:
    cld
    pushq %r15
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %r11
    pushq %r10
    pushq %r9
    pushq %r8
    pushq %rbp
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %rcx
    pushq %rbx
    pushq %rax

    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es

    /* MS x64 ABI: 1st arg in rcx + 32-byte shadow space; rsp is 16-byte aligned */
    mov %rsp, %rcx
    sub $32, %rsp
    call hal_trap_handler
    add $32, %rsp

.Ltrap_iret:
    popq %rax
    popq %rbx
    popq %rcx
    popq %rdx
    popq %rsi
    popq %rdi
    popq %rbp
    popq %r8
    popq %r9
    popq %r10
    popq %r11
    popq %r12
    popq %r13
    popq %r14
    popq %r15
    add $16, %rsp         /* pop vector + error_code */
    testb $3, 8(%rsp)     /* returning to Ring 3? (CS.RPL != 0) */
    jz .Ltrap_iret_kern
    swapgs                /* restore user GS before returning to Ring 3 */
.Ltrap_iret_kern:
    iretq

/*
 * int hal_rdmsr_safe(uint32_t msr, uint64_t* out), MS x64 ABI: ecx = msr, rdx = out.
 * A #GP at hal_rdmsr_insn resumes at hal_rdmsr_fault (hal_trap_handler fixup).
 */
hal_rdmsr_safe:
    mov %rdx, %r8
hal_rdmsr_insn:
    rdmsr
    mov %eax, (%r8)
    mov %edx, 4(%r8)
    xor %eax, %eax
    ret
hal_rdmsr_fault:
    mov $1, %eax
    ret

/*
 * 16-bit real mode -> 32-bit protected mode -> 64-bit long mode AP trampoline.
 * Copied to physical address 0x8000 (SIPI vector 0x08). Mailbox at 0x8F00.
 */
.code16
hal_ap_trampoline_start:
    cli
    cld
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    lgdtl 0x8F48
    mov %cr0, %eax
    or $0x1, %eax
    mov %eax, %cr0
    ljmpl $0x08, $(0x8000 + (.Lap_pm32 - hal_ap_trampoline_start))

.code32
.Lap_pm32:
    mov $0x18, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov %ax, %fs
    mov %ax, %gs

    mov %cr4, %eax
    or $0xA0, %eax        /* CR4.PAE | CR4.PGE */
    mov %eax, %cr4

    mov 0x8F00, %eax      /* CR3 (kernel PML4 < 4 GiB) */
    mov %eax, %cr3

    mov $0xC0000080, %ecx /* IA32_EFER */
    rdmsr
    or 0x8F20, %eax       /* LME | optional NXE */
    or $0x100, %eax       /* EFER.LME */
    wrmsr

    mov %cr0, %eax
    or $0x80000000, %eax  /* CR0.PG */
    mov %eax, %cr0

    ljmpl $0x10, $(0x8000 + (.Lap_lm64 - hal_ap_trampoline_start))

.code64
.Lap_lm64:
    mov $0x18, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov %ax, %fs
    mov %ax, %gs

    movabs $0x8F08, %rax
    mov (%rax), %rsp
    sub $32, %rsp         /* MS x64 shadow space */
    movabs $0x8F18, %rax
    mov (%rax), %rcx      /* 1st arg: secondary_kernel_main */
    movabs $0x8F50, %rax
    mov (%rax), %rdx      /* 2nd arg: this CPU's record */
    movabs $0x8F10, %rax
    mov (%rax), %rax      /* hal_secondary_main */
    movabs $0x8F58, %rbx
    movl $1, (%rbx)       /* the mailbox is free for the next CPU */
    call *%rax
.Lap_halt:
    cli
    hlt
    jmp .Lap_halt
hal_ap_trampoline_end:
