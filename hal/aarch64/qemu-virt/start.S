.section .text.boot, "ax"
.global _start

/*
 * Entry from QEMU virt in EL1:
 *   x0 = physical address of Device Tree Blob (DTB)
 */
_start:
    /* Mask all exceptions during early bring-up */
    msr daifset, #0xf

    /* Set up EL1 boot stack (SP_EL1) */
    adrp x1, _stack_top
    add  x1, x1, :lo12:_stack_top
    mov  sp, x1

    /* Zero kernel .bss while preserving x0 (dtb_addr) */
    adrp x1, _bss_start
    add  x1, x1, :lo12:_bss_start
    adrp x2, _bss_end
    add  x2, x2, :lo12:_bss_end
1:
    cmp  x1, x2
    b.hs 2f
    str  xzr, [x1], #8
    b    1b
2:
    bl   hal_main

3:
    wfe
    b    3b
