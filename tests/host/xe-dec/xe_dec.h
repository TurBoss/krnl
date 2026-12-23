// Mesa batch decoder glue for the intel-xe host test (tests/host/xe-dec/dec.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Returns CPU bytes at a GPU address and how many are contiguous there, or NULL.
typedef const void* (*xe_dec_lookup)(void* user, bool ppgtt, uint64_t addr, uint32_t* size);
// Decoded text of a render batch (free() it), or NULL.
char* xe_dec_batch(const uint32_t* batch, uint32_t bytes, uint64_t addr, xe_dec_lookup fn, void* user);
// Decoded text of one genxml struct (e.g. RENDER_SURFACE_STATE) at p (free() it), or NULL.
char* xe_dec_struct(const char* name, const uint32_t* p);
// Generation of the following decodes: 120 (default) or 125
void xe_dec_set_verx10(unsigned verx10);
#ifdef __cplusplus
}
#endif
