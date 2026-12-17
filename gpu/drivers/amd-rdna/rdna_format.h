// AMD RDNA image formats, T#/S# descriptors, colour target and blend encodings
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "drivers/amd-rdna/rdna_cg.h"
#include "core/pipe.h"

namespace fb::rdna {

// IMG_FORMAT per generation, CB_COLOR_INFO FORMAT/NUMBER_TYPE/COMP_SWAP
// (cb 0: not renderable) and DST_SEL of the logical R, G, B, A channels.
struct FormatInfo {
    abi::PipeFmt fmt;
    uint8_t img10, img11, cb, number, swap;
    uint16_t sel;
};
const FormatInfo* format_info(abi::PipeFmt fmt);
inline uint32_t img_format(Isa isa, const FormatInfo& f) { return isa == Isa::kGfx11 ? f.img11 : f.img10; }

// Single-level linear view of t at its base level, as the hardware's SW_LINEAR
// layout of that level. Returns the byte offset of the view within t.mem.
struct ImageView {
    uint32_t words[8]{};
    uint64_t offset = 0, bytes = 0;
};
bool image_descriptor(Isa isa, const gpu::pipe::Texture& t, uint64_t mc, ImageView& out, const char*& why);
// Byte offset of t's base level and whether a single-level linear view can represent it.
bool image_view(const gpu::pipe::Texture& t, uint64_t& offset, uint64_t& bytes, const char*& why);
bool sampler_descriptor(Isa isa, const gpu::pipe::TexBinding& b, uint32_t out[4], const char*& why);
// Typed V# of a vertex buffer: elements of fmt stride bytes apart from mc, bytes in total. The hardware converts
// the format, bounds the record index and supplies (0, 0, 0, 1) for absent components.
bool vertex_descriptor(Isa isa, abi::PipeFmt fmt, uint32_t stride, uint64_t mc, uint64_t bytes, uint32_t out[4], const char*& why);

// CB_BLENDn_CONTROL, or why the state is not representable
bool blend_control(const gpu::pipe::Blend& b, uint32_t& out, const char*& why);
uint32_t rop3(abi::PipeLogicOp op);

} // namespace fb::rdna
