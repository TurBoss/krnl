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
    movl r1 = __gp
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
