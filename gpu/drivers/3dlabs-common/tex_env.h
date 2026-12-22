// 3Dlabs drivers: matching the fixed-function texture environment of a unit against the classic modes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"

namespace fb::glint {

// Source src with operand of unit `unit` is s with o; the previous colour of unit 0 is the primary one
inline bool env_is(uint32_t src, uint32_t operand, abi::PipeEnvSrc s, abi::PipeEnvOperand o, uint32_t unit) {
    const bool tex = s == abi::PipeEnvSrc::kTexture;
    const bool hit = src == static_cast<uint32_t>(s) || (tex && src == static_cast<uint32_t>(abi::PipeEnvSrc::kTexture0) + unit) ||
                     (s == abi::PipeEnvSrc::kPrevious && !unit && src == static_cast<uint32_t>(abi::PipeEnvSrc::kPrimary));
    return hit && operand == static_cast<uint32_t>(o);
}

} // namespace fb::glint
