// Vivante GC draws: shaders from the compiler, vertex fetch, PA/SE/RA/PE state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/vivante-gc/cg.h"
#include "drivers/vivante-gc/pipe.h"

namespace fb::viv {

// pipe_caps, pipe_fmt_caps, the shader hooks, pipe_draw and pipe_draw_supported
bool attach_draw(FbDev& fb, Device& d);

} // namespace fb::viv
