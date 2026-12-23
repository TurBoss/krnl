// NVIDIA Fermi (SM20) code buffer and program headers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "sm20.h"

namespace fb::nvf {

void CodeBuf::word(uint32_t v) {
    if (n_ >= cap_) {
        ok_ = false;
        return;
    }
    w_[n_++] = v;
}

void CodeBuf::put(Insn i) {
    if (i == kBadInsn) ok_ = false;
    word(static_cast<uint32_t>(i));
    word(static_cast<uint32_t>(i >> 32));
}

namespace {

inline constexpr size_t kMaxGeneric = 32; // a[0x80..0x27f]

constexpr uint16_t generic(unsigned slot, unsigned comp = 0) { return 0x80 + slot * 16 + comp * 4; }

void set_bit(Sph& h, unsigned base_word, unsigned bit) { h.w[base_word + bit / 32] |= 1u << (bit % 32); }

} // namespace

// nvc0_vp_gen_header (nvc0_program.c:284) + nvc0_vtgp_gen_header (:217)
bool sph_vp(Sph& h, const VpIo& io) {
    if (io.attr_in.n > kMaxGeneric || io.var_out.n > kMaxGeneric) return false;
    h = {};
    h.w[0] = 0x20061 | (1 << 10);
    h.w[4] = 0xff000;
    for (size_t i = 0; i < io.attr_in.n; ++i)
        for (unsigned c = 0; c < 4; ++c)
            if (io.attr_in.p[i] & (1u << c)) set_bit(h, 5, generic(i, c) / 4);
    for (unsigned c = 0; io.pos_out && c < 4; ++c) set_bit(h, 13, (0x70 + c * 4) / 4 - 0x10);
    for (size_t i = 0; i < io.var_out.n; ++i)
        for (unsigned c = 0; c < 4; ++c)
            if (io.var_out.p[i] & (1u << c)) set_bit(h, 13, generic(i, c) / 4 - 0x10);
    return true;
}

// nvc0_fp_gen_header (nvc0_program.c:438)
bool sph_fp(Sph& h, const FpIo& io) {
    if (io.var_in.n > kMaxGeneric) return false;
    h = {};
    h.w[0] = 0x20062 | (5 << 10) | (io.kills ? 0x8000 : 0) | (io.broadcast ? 0x4000 : 0);
    h.w[5] = 0x80000000 | (io.pos_z ? 1u << 30 : 0);
    if (io.depth_out) h.w[19] |= 0x2;
    for (size_t i = 0; i < io.var_in.n; ++i)
        for (unsigned c = 0; c < 4; ++c)
            if (io.var_in.p[i].mask & (1u << c)) {
                const unsigned a = generic(i, c) / 4 * 2;
                h.w[4 + a / 32] |= uint32_t(io.var_in.p[i].mode) << (a % 32);
            }
    for (unsigned rt = 0; rt < 8; ++rt)
        if (io.color_rts & (1u << rt)) h.w[18] |= 0xfu << (4 * rt);
    if (!io.color_rts && !io.depth_out) h.w[18] |= 0xf;
    return true;
}

} // namespace fb::nvf
