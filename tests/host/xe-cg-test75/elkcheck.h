// Mesa's elk validator and disassembler for Gfx7.5 programs (host tests only)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#define ELKAPI __attribute__((visibility("default")))
ELKAPI int elkcheck_init(int devid); // verx10
ELKAPI int elkcheck_validate(const void* code, size_t bytes, char* err, size_t n);
ELKAPI void elkcheck_disasm(const void* code, size_t bytes, char* out, size_t n);
