// S3 fixed-function texture stages: glTexEnv modes of one stage as the presets of the Savage and ViRGE engines see them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"

namespace fb::s3 {

using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;

// glTexEnv of an RGBA texture and its other base formats: the texture and the previous colour, each as a colour or
// alpha; GL_BLEND and GL_COMBINE are not in what the presets of the hardware show
struct Env {
    const abi::PipeTexEnv& e;
    uint32_t unit;
    enum Arg : uint8_t { kOther, kTex, kPrev };
    Arg arg(uint32_t s, uint32_t operand, PipeEnvOperand want) const {
        if (operand != static_cast<uint32_t>(want)) return kOther;
        const auto src = static_cast<PipeEnvSrc>(s);
        return src == PipeEnvSrc::kTexture || s == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + unit ? kTex
               : src == PipeEnvSrc::kPrimary || src == PipeEnvSrc::kPrevious                         ? kPrev
                                                                                                       : kOther;
    }
    Arg rgb(uint32_t i) const { return arg(e.src_rgb[i], e.operand_rgb[i], PipeEnvOperand::kColor); }
    Arg alpha(uint32_t i) const { return arg(e.src_a[i], e.operand_a[i], PipeEnvOperand::kAlpha); }
    PipeEnvOp op_rgb() const { return static_cast<PipeEnvOp>(e.op_rgb); }
    PipeEnvOp op_a() const { return static_cast<PipeEnvOp>(e.op_a); }
    bool pair(Arg a, Arg b) const { return (a == kTex && b == kPrev) || (a == kPrev && b == kTex); }

    enum Rgb : uint8_t { kRgbBad, kRgbTex, kRgbPrev, kRgbModulate, kRgbDecal, kRgbAdd };
    Rgb color() const {
        switch (op_rgb()) {
        case PipeEnvOp::kReplace: return rgb(0) == kTex ? kRgbTex : rgb(0) == kPrev ? kRgbPrev : kRgbBad;
        case PipeEnvOp::kModulate: return pair(rgb(0), rgb(1)) ? kRgbModulate : kRgbBad;
        case PipeEnvOp::kAdd: return pair(rgb(0), rgb(1)) ? kRgbAdd : kRgbBad;
        case PipeEnvOp::kInterpolate:
            return rgb(0) == kTex && rgb(1) == kPrev && arg(e.src_rgb[2], e.operand_rgb[2], PipeEnvOperand::kAlpha) == kTex ? kRgbDecal : kRgbBad;
        default: return kRgbBad;
        }
    }
    enum A : uint8_t { kABad, kATex, kAPrev, kAModulate, kAAdd };
    A alpha_op() const {
        switch (op_a()) {
        case PipeEnvOp::kReplace: return alpha(0) == kTex ? kATex : alpha(0) == kPrev ? kAPrev : kABad;
        case PipeEnvOp::kModulate: return pair(alpha(0), alpha(1)) ? kAModulate : kABad;
        case PipeEnvOp::kAdd: return pair(alpha(0), alpha(1)) ? kAAdd : kABad;
        default: return kABad;
        }
    }
};

} // namespace fb::s3
