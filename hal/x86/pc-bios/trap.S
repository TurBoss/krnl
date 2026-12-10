.section .text, "ax"
.code32

.global hal_gdt_flush
.global hal_enter_user_mode_asm
.global hal_irq0_entry
.global hal_syscall_entry
.global hal_exc_gp_entry
.global hal_exc_pf_entry
.global hal_exc_default_entry

/* void hal_gdt_flush(uint32_t gdt_ptr_addr) */
hal_gdt_flush:
    mov 4(%esp), %eax
    lgdt (%eax)
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    ljmp $0x08, $.Lgdt_done
.Lgdt_done:
    ret

/* void hal_enter_user_mode_asm(uint32_t entry, uint32_t user_sp) */
hal_enter_user_mode_asm:
    mov 4(%esp), %eax     /* entry */
    mov 8(%esp), %ecx     /* user_sp */

    mov $0x23, %dx        /* Ring 3 data selector (0x20 | 3) */
    mov %dx, %ds
    mov %dx, %es
    mov %dx, %fs
    mov %dx, %gs

    pushl $0x23           /* SS */
    pushl %ecx            /* ESP */
    pushl $0x00000202     /* EFLAGS: IF=1, IOPL=0, reserved bit 1=1 */
    pushl $0x1B           /* CS: Ring 3 code selector (0x18 | 3) */
    pushl %eax            /* EIP */
    iret

/*
 * Common trap frame (pushed onto Ring-0 stack):
 *   gs, fs, es, ds
 *   edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax  (pusha)
 *   vector, error_code
 *   eip, cs, eflags, [user_esp, user_ss]          (pushed by CPU)
 */
hal_irq0_entry:
    pushl $0              /* dummy error code */
    pushl $0x20           /* vector 0x20 = PIT IRQ 0 */
    jmp hal_trap_common

hal_syscall_entry:
    pushl $0              /* dummy error code */
    pushl $0x80           /* vector 0x80 = syscall */
    jmp hal_trap_common

hal_exc_gp_entry:
    /* CPU already pushed error code */
    pushl $13             /* #GP */
    jmp hal_trap_common

hal_exc_pf_entry:
    /* CPU already pushed error code */
    pushl $14             /* #PF */
    jmp hal_trap_common

hal_exc_default_entry:
    pushl $0              /* dummy error code */
    pushl $0xFF           /* generic exception */
    jmp hal_trap_common

hal_trap_common:
    pusha
    push %ds
    push %es
    push %fs
    push %gs

    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs

    push %esp
    call hal_trap_handler
    add $4, %esp

    pop %gs
    pop %fs
    pop %es
    pop %ds
    popa
    add $8, %esp          /* pop vector + error_code */
    iret
