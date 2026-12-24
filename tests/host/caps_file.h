// Host tests: a driver's caps as gl_glsl_test caps reads them (PipeCaps, the PipeFmt count, each format's kFmtCap word)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstdio>

#include "abi/drm.h"

template <class FmtCaps> bool write_caps_file(const char* path, const abi::PipeCaps& caps, FmtCaps&& fmt_caps) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const uint32_t n = static_cast<uint32_t>(abi::PipeFmt::kCount);
    bool ok = std::fwrite(&caps, sizeof(caps), 1, f) == 1 && std::fwrite(&n, 4, 1, f) == 1;
    for (uint32_t i = 0; ok && i < n; ++i) {
        const uint32_t v = fmt_caps(static_cast<abi::PipeFmt>(i));
        ok = std::fwrite(&v, 4, 1, f) == 1;
    }
    return !std::fclose(f) && ok;
}
