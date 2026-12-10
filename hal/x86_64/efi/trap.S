.section .text, "ax"
.code64

.global hal_gdt_flush
.global hal_enter_user_mode_asm
.global hal_irq0_entry
.global hal_syscall_entry
.global hal_exc_gp_entry
.global hal_exc_pf_entry
.global hal_exc_default_entry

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
    mov $0x1B, %ax        /* Ring 3 data selector (0x18 | 3) */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs

    pushq $0x1B           /* SS */
    pushq %rdx            /* RSP */
    pushq $0x00000202     /* RFLAGS: IF=1, IOPL=0, reserved bit 1=1 */
    pushq $0x23           /* CS: Ring 3 64-bit code selector (0x20 | 3) */
    pushq %rcx            /* RIP */
    mov %r8, %rdi
    iretq

hal_irq0_entry:
    pushq $0              /* dummy error code */
    pushq $0x20           /* vector 0x20 = PIT IRQ 0 */
    jmp hal_trap_common

hal_syscall_entry:
    pushq $0              /* dummy error code */
    pushq $0x80           /* vector 0x80 = syscall */
    jmp hal_trap_common

hal_exc_gp_entry:
    /* CPU pushed error code */
    pushq $13             /* #GP */
    jmp hal_trap_common

hal_exc_pf_entry:
    /* CPU pushed error code */
    pushq $14             /* #PF */
    jmp hal_trap_common

hal_exc_default_entry:
    pushq $0              /* dummy error code */
    pushq $0xFF           /* generic exception */
    jmp hal_trap_common

hal_trap_common:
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
    iretq
