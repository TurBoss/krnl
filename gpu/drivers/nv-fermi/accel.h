// NVIDIA GF100 3D context shared by the 2D hooks and 3D setup (accel.cc) and the programmable pipe (pipe.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "nvf.h"
#include "drivers/nv-common/gf100_3d.h"
#include "drivers/nv-common/seg_ring.h"

#include "usr/usr.h"

namespace fb::nvf {

inline constexpr uint32_t k3d = 0, kCp = 1, kM2mf = 2, k2d = 3;
inline constexpr uint32_t kTexEntries = 2048;
inline constexpr uint32_t kTexAccel = 1024; // TIC/TSC [kTexAccel, kTexEntries) for pipe.cc
inline constexpr uint64_t kCodeAccel = 256 * 1024;  // start of the pipe programs in the code segment
inline constexpr uint64_t kCodeSize = 2048 * 1024; // initial code segment, [kCodeAccel, size) for pipe programs
inline constexpr uint64_t kCodeMax = 8u << 20;     // code_grow() limit, as Mesa nvc0_program_upload
inline constexpr uint64_t kCodePad = 0x800;
inline constexpr uint32_t kTlsThreadMin = 2048; // initial l[] per thread (Mesa: 128 temps); tls_reserve() grows it
inline constexpr uint32_t kM2mfChunk = 2047;

static_assert(k3d == nv::gf100::k3d && k2d == nv::gf100::k2d);
using nv::gf100::fu;
using nv::gf100::hi;
using nv::gf100::lo;

inline uint32_t next_seq(const Device& d) { return d.chan.seq + 1; }
inline void wait_seq(Device& d, uint32_t seq) {
    if (seq && !fence_done(d, seq)) (void)fence_wait(d, seq);
}

using Ring = nv::SegRing<Device>; // streaming ring of the channel (nv-common/seg_ring.h)

struct PipeCtx;

struct Accel {
    Mem code, txc, cb, runout, tls, vab;
    uint32_t tls_thread = kTlsThreadMin; // l[] bytes per thread the TLS area holds
    gpu::RangeHeap code_heap; // [kCodeAccel, code.size - kCodePad) for pipe programs
    bool code_dirty = false;

    PipeCtx* pipe = nullptr;
    bool pipe_state = false; // 3D state currently programmed by pipe.cc
};

// accel.cc
void m2mf_push(Device& d, uint64_t vram, const void* src, uint32_t bytes);
// Grows the TLS area to hold `bytes` of l[] per thread; false if VRAM runs out.
bool code_grow(Device& d, uint64_t bytes); // doubles the code segment until bytes more fit
bool tls_reserve(Device& d, uint32_t bytes);
void emit_fixed_defaults(Pb& pb); // nv::gf100::emit_fixed_defaults
// compute.cc
void cp_setup(Device& d, Pb& pb); // COMPUTE object defaults; Pb needs kCpSetupWords
inline constexpr uint32_t kCpSetupWords = 0x100 + 64;

// pipe.cc
bool pipe_init(Device& d);
void pipe_hook(Device& d);
void pipe_leave(Device& d, Pb& pb); // restores the state hw_fill_rect expects; Pb needs kPipeLeaveWords
inline constexpr uint32_t kPipeLeaveWords = 192;

} // namespace fb::nvf
