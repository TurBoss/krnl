// Native layouts of Haswell and Sandy Bridge for cs_test.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "core/pipe.h"

struct Tiled75 {
    uint64_t bytes = 0;
    uint32_t pitch = 0, qpitch = 0;
    bool tiled = false, tiled_x = false;
    uint32_t texel = 0;
};
struct Pos75 {
    uint32_t x = 0, y = 0;
};
Tiled75 tiled75(bool snb, const gpu::pipe::Texture& t);
Pos75 pos75(bool snb, const gpu::pipe::Texture& t, uint32_t level, uint32_t slice);
