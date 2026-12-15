// Internal correctly rounded floating point <-> decimal conversion helpers for strtod/printf/scanf
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace libc_flt {

// Growable character buffer used by the formatted output code (inline storage, heap overflow).
struct FmtBuf {
    char*  p = inl;
    size_t len = 0;
    size_t cap = sizeof(inl);
    bool   oom = false;
    char   inl[128];

    FmtBuf() = default;
    FmtBuf(const FmtBuf&) = delete;
    FmtBuf& operator=(const FmtBuf&) = delete;
    ~FmtBuf();
    void push(char c);
    void push_n(char c, size_t n);
};

// Parses a C99 floating point subject sequence (decimal, hex float, inf/infinity, nan[(...)]) after
// optional leading white space and sign. Returns the IEEE-754 bits rounded to nearest-even for the
// requested format; *end receives the first unparsed character (the input start when no conversion).
// *range is set on overflow (result is +-inf) or underflow to zero/denormal with precision loss.
uint64_t parse_binary(const char* s, char** end, int mant_bits, int exp_bits, bool* range);

double parse_double(const char* s, char** end, bool* range);
float  parse_float(const char* s, char** end, bool* range);

// Formats v for printf conversion spec (one of e E f F g G a A). prec < 0 selects the default.
// Emits the sign (honouring plus/space) followed by the digits; padding is left to the caller.
// *prefix_len receives the number of leading sign/"0x" characters that zero padding must follow.
void format_double(FmtBuf& out, double v, char spec, int prec, bool alt, bool plus, bool space,
                   size_t* prefix_len);

} // namespace libc_flt
