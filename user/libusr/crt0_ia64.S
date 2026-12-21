/* IA-64 user-space ELF entry stub: loads __gp into r1 and calls _start(task_id).
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 * SPDX-License-Identifier: GPL-2.0-only
 */

    .section .text.ia64_crt0, "ax"
    .global _ia64_start
    .type _ia64_start, @function
    .proc _ia64_start
    .explicit
_ia64_start:
    /* Compute GP PC-relatively: r14 = ip (runtime 1b), r15 = @gprel(1b) = 1b - __gp -> r1 = r14 - r15 = __gp. */
1:
    mov r14 = ip
    movl r15 = @gprel(1b)
    ;;
    sub r1 = r14, r15
    ;;
    alloc r2 = ar.pfs, 0, 0, 1, 0
    ;;
    mov r32 = r8
    ;;
    br.call.sptk.many b0 = _start
    ;;
    break 0
    ;;
    .endp _ia64_start
    .size _ia64_start, . - _ia64_start
