/*
 * Host-side Gen12 EU decoder/validator built from Mesa 21.3.9 brw_disasm/brw_eu_validate.
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef BRWCHECK_H
#define BRWCHECK_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* devid: PCI device id (0x4905 = DG1, 0x9a49 = TGL); 0 on success */
int brwcheck_init(unsigned devid);

/* Mesa struct intel_device_info* of the initialized device (for brw_eu users) */
const void *brwcheck_devinfo(void);

/* Disassemble native and compacted code; returns instruction count, text NUL-terminated (truncated at cap) */
int brwcheck_disasm(const void *code, size_t bytes, char *out, size_t cap);

/* Disassemble the first instruction only; returns its size in bytes (16 native, 8 compacted), 0 on short input */
int brwcheck_disasm_one(const void *code, size_t bytes, char *out, size_t cap);

/* brw_validate_instructions; returns 1 if valid, 0 if not, annotated disassembly with errors in err */
int brwcheck_validate(const void *code, size_t bytes, char *err, size_t cap);

/* brw_try_compact_instruction: 16 bytes in, 8 bytes out; returns 1 if compactable */
int brwcheck_compact(const void *native16, void *out8);

/* brw_uncompact_instruction: 8 bytes in, 16 bytes out */
void brwcheck_uncompact(const void *compact8, void *out16);

#ifdef __cplusplus
}
#endif

#endif
