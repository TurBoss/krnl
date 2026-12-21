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
    void* tex_user;
    interp::TexFn tex_fn;
    void* interp_user;
    interp::InterpFn interp_fn;
    uint32_t* group_ptr;
};

// Compiles a shader Module into native machine code for the current CPU.
// Returns nullptr if the module uses features better handled by the interpreter
// (loops, barriers, memory/atomics, doubles, relative indexing, geometry/tess).
Compiled* compile(const Module& m, const uint32_t* cb_bases, const uint16_t* cb_bindings, uint32_t cb_count,
                  uint32_t vertices);
void destroy(Compiled* c);

// Executes a compiled shader for `ctx->ng` 4-lane groups.
// Updates `ctx->killed` with the bitmask of killed lanes.
void run(const Compiled* c, RunCtx* ctx);

} // namespace gpu::shader::jit
