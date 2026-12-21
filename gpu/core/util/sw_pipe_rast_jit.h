// ISA-agnostic native JIT compiler for 3D software ROP (depth test + color blend/pack)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/util/sw_pipe_priv.h"

namespace gpu::sw::detail::jit_rop {

// Returns a cached (or freshly JIT-compiled) native RtFn specialized for
// (fmt, blend, full) on 8-bit 32bpp unorm render targets, or nullptr if unsupported.
RtFn lookup_rt(PipeFmt fmt, const pipe::Blend& b, bool full);

// Returns a cached (or freshly JIT-compiled) native DsFn specialized for
// (fmt, zfunc, write) on Z32Float / Z24UnormS8Uint depth-only targets, or nullptr if unsupported.
DsFn lookup_ds(PipeFmt fmt, PipeCompare zfunc, bool write);

} // namespace gpu::sw::detail::jit_rop
