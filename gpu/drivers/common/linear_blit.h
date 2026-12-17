// Raw 2D fills and non-overlapping copies for compute-capable pipe drivers.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/shader/ir.h"

namespace fb::linear_blit {

// One row of dwords per row of invocations, starting at the rectangle's
// first pixel. Buffer 0 is the destination, buffer 1 the optional source.
// Constant 0 is (width in dwords, destination byte pitch, source byte pitch, fill pattern).
constexpr uint32_t kThreads = 64;

inline bool build(gpu::shader::Module& m, bool copy) {
    using namespace gpu::shader;
    m.stage = Stage::kCompute;
    m.local_size[0] = kThreads;
    m.cbuf(0, 1);
    m.sbuf(0, true);
    if (copy) m.sbuf(1, false);
    const uint32_t id = m.input(Sem::kGlobalId);
    const Src x = isrc(id, swz_rep(0)), y = isrc(id, swz_rep(1));
    const auto param = [](uint8_t c) { return csrc(0, 0, swz_rep(c)); };
    const uint32_t col = m.temp(), row = m.temp(), value = m.temp();
    m.emit(Op::kULt, rdst(col, 1), x, param(0));
    m.emit(Op::kIf, {}, rsrc(col));
    m.emit(Op::kShl, rdst(col, 1), x, msrc(m.imm_u(2, 0, 0, 0)));
    const auto address = [&](uint8_t pitch) {
        m.emit(Op::kIMul, rdst(row, 1), y, param(pitch));
        m.emit(Op::kIAdd, rdst(row, 1), rsrc(row), rsrc(col));
        return rsrc(row);
    };
    if (copy) m.emit(Op::kLdG, rdst(value, 1), address(2)).unit = 1;
    Dst store{};
    store.mask = 1;
    m.emit(Op::kStG, store, address(1), copy ? rsrc(value) : param(3));
    m.emit(Op::kEndIf);
    return !m.failed();
}

} // namespace fb::linear_blit
