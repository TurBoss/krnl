// Broadcom V3D batches: the draws to one set of render targets, binned together and rendered at flush
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "drivers/bcm-v3d/arena.h"
#include "drivers/bcm-v3d/format.h"
#include "drivers/bcm-v3d/frame.h"

namespace fb::v3d {

constexpr uint32_t kMaxRts = 8; // 4 on 4.2, 8 on 7.1 (Mesa V3D_MAX_RENDER_TARGETS)
constexpr uint32_t max_rts(uint32_t ver) { return ver >= 71 ? 8u : 4u; }

// GPU address of a pipe memory offset: the display memory and hw_sys_take memory share one range from kVaBase on
inline uint32_t gpu_addr(uint64_t off) { return static_cast<uint32_t>(kVaBase + off); }

struct TargetKey {
    uint32_t addr = 0, pitch = 0, w = 0, h = 0;
    abi::PipeFmt fmt = abi::PipeFmt::kNone;
    uint8_t tiling = cl::kRaster; // MemFormat; pitch is the height in UIF blocks for UIF

    bool operator==(const TargetKey&) const = default;
};

struct Batch {
    bool open = false;
    TargetKey color_key[kMaxRts], zs_key;
    Attachment color[kMaxRts], zs;
    uint32_t rts = 0;
    Frame frame;
    FrameLayout layout;
    ClStream bcl;
    uint32_t draws = 0;
    uint32_t oq = 0; // occlusion counter the binning list counts into, 0: none
    // Early Z of the batch (Mesa v3d_update_job_ez): the direction of the first deciding draw holds for the frame
    enum Ez : uint8_t { kEzUndecided, kEzLtLe, kEzGtGe, kEzDisabled } ez = kEzUndecided, first_ez = kEzUndecided;
    bool ez_decided = false;
    bool cleared_color[kMaxRts] = {}, cleared_zs = false;
};

// Why a batch could not take the state: the targets have no V3D format or layout
bool batch_targets(uint32_t ver, const gpu::pipe::State& st, TargetKey* color, uint32_t& rts, TargetKey& zs);
// Opens a batch for the targets of st, flushing the open one if they differ
bool batch_use(Device& d, Queue& q, Arena& a, Batch& b, const gpu::pipe::State& st);
// A clear of whole targets before any draw becomes the tile buffer clear; false: it needs a draw
bool batch_clear(Device& d, Queue& q, Arena& a, Batch& b, const gpu::pipe::State& st, const gpu::pipe::Clear& c);
// Early Z of a draw with this depth/stencil state into the batch; fs_z: the shader writes depth or discards
bool batch_early_z(Batch& b, const gpu::pipe::State& st, bool fs_z);
// Called with the job's seq (0: the batch was dropped) whenever a batch is submitted
extern void (*g_batch_submitted)(uint64_t seq);
// Submits the open batch; seq gets its job, 0 if nothing was open
bool batch_flush(Device& d, Queue& q, Arena& a, Batch& b, uint64_t* seq = nullptr);

} // namespace fb::v3d
