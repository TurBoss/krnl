// Native JIT compiler for GPU shader IR using librivr
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/interp.h"
#include "core/shader/ir.h"
#include <stdint.h>

namespace gpu::shader::jit {

struct Compiled;

struct RunCtx {
    interp::Reg* regs;
    const uint32_t* uni;
    uint32_t lanes;
    uint32_t killed;
    uint32_t ng;
    uint32_t quad;
    uint32_t in_base;
    uint32_t barriers;
    uint32_t barrier_id; // in/out: 0 at start, then nonzero: 1..N waiting at barrier N (barriers and votes counted), N + 1 completed
    uint32_t waiting;    // out: 1 if a group yielded at a barrier, 0 if all completed
    uint32_t loop_insts; // out: most instructions one group ran in loop iterations after the first, by the body sizes
    void* tex_user;
    interp::TexFn tex_fn;
    void* mem_user;
    interp::MemFn mem_fn;
    void* emit_user;
    interp::EmitFn emit_fn;
    void* interp_user;
    interp::InterpFn interp_fn;
    uint32_t* group_ptr;
    uint32_t* patch_words;
    const uint32_t* patch_vtx;
    uint32_t patch_outputs;
};

// Compiles a shader Module into native machine code for the current CPU.
Compiled* compile(const Module& m, const uint32_t* cb_bases, const uint16_t* cb_bindings, const uint32_t* cb_vec4s,
                  uint32_t cb_count, uint32_t vertices);
void destroy(Compiled* c);

// Registers after the outputs (kGroups each) that keep every group's control flow state between barriers
uint32_t state_regs(const Module& m);

// Executes a compiled shader for `ctx->ng` 4-lane groups. With barriers every group runs up to the next barrier its
// active lanes reach before the run returns; a resume continues each group with the state of its own barrier.
// Op::kVoteAny counts the active lanes of all groups of the run, as a SIMD thread of up to kRunLanes channels.
// Updates `ctx->killed`, `ctx->barrier_id`, and `ctx->waiting`.
void run(const Compiled* c, RunCtx* ctx);

} // namespace gpu::shader::jit
