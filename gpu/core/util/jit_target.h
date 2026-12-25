// Host target of the software GPU's JIT compilations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "codegen/jit.h"
#include "codegen/target.h"

#include <memory>

namespace gpu {

// A new target for each compilation (a reused one keeps state), null without a JIT backend for the host
inline std::unique_ptr<Target> jit_host_target() {
    const char* name = hostTarget();
    std::unique_ptr<Target> T(name ? targetByName(name) : nullptr);
    if (!T) return T;
    enableHostExts(*T, false);
    return T;
}

} // namespace gpu
