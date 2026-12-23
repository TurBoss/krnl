// Broadcom V3D pipe hooks: memory, fences and the work of gpu-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/bcm-v3d/batch.h"

namespace fb {
struct FbDev;
}

namespace fb::v3d {

struct Pipe {
    Device* dev = nullptr;
    Queue queue;
    Arena arena;
    Batch batch;
    gpu::Vec<Bo> sys; // hw_sys_take memory
    gpu::Vec<uint8_t> view; // the CPU's linear rows of a tiled colour BO (color_cpu_begin)
};
extern Pipe g_pipe;

// Submits the open batch
bool flush(Device& d);
// Memory of passed jobs goes back
void reclaim(Device& d);
// The memory, fence and clear hooks; drawing comes with the shader compiler
void attach_memory(FbDev& fb, Device& d);

} // namespace fb::v3d
