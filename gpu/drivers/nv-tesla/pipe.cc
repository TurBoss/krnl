// NVIDIA Tesla programmable pipeline backend: not implemented yet, the gpu::pipe hooks stay unset (software GLSL)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "accel.h"

namespace fb::nvt {

bool pipe_init(Device&) { return true; }

void pipe_hook(Device&) {}

void pipe_leave(Device& d, Pb& pb) {
    emit_fixed_defaults(pb);
    d.accel->pipe_state = false;
}

} // namespace fb::nvt
