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
    uint32_t barrier_id; // in/out: 0 at start, 1..N when yielded at barrier N
    uint32_t waiting;    // out: 1 if yielded at a barrier, 0 if completed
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

// Executes a compiled shader for `ctx->ng` 4-lane groups.
// Updates `ctx->killed`, `ctx->barrier_id`, and `ctx->waiting`.
void run(const Compiled* c, RunCtx* ctx);

} // namespace gpu::shader::jit
