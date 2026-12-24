// AMD R600/R700: vertex and pixel shaders of fixed-function state, cached in VRAM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r600_internal.h"

namespace fb::r600 {

using namespace reg;
using isa::Program;
using isa::Src;
using abi::PipeEnvOp;
using abi::PipeEnvSrc;

namespace {

// PS registers: inputs, sampled texels per unit, the previous stage's colour, arguments, a temporary
constexpr uint32_t kPrimary = 0, kSecondary = 1, kCoord = 2, kTexel = 10, kPrev = 18, kArg = 19, kTmp = 22;

Src chan_of(Src s, uint32_t c) {
    s.chan = static_cast<uint8_t>(c);
    return s;
}

// The source register of a combiner argument
Src env_source(const FixedKey& k, uint32_t unit, uint32_t src, bool first) {
    if (src == static_cast<uint32_t>(PipeEnvSrc::kTexture)) return isa::gpr(kTexel + unit, 0);
    if (src == static_cast<uint32_t>(PipeEnvSrc::kConstant)) return isa::kconst(0, unit, 0);
    if (src == static_cast<uint32_t>(PipeEnvSrc::kPrimary)) return isa::gpr(kPrimary, 0);
    if (src == static_cast<uint32_t>(PipeEnvSrc::kPrevious)) return isa::gpr(first ? kPrimary : kPrev, 0);
    const uint32_t other = src - static_cast<uint32_t>(PipeEnvSrc::kTexture0);
    if (other < abi::kPipeFixedUnits && (k.units >> other & 1)) return isa::gpr(kTexel + other, 0);
    return isa::zero(); // ARB_texture_env_crossbar: a disabled unit's texture is undefined
}

uint32_t arity(PipeEnvOp op) {
    return op == PipeEnvOp::kReplace ? 1 : op == PipeEnvOp::kInterpolate ? 3 : 2;
}

// One texture environment stage (GL 1.5 3.13.3, ARB_texture_env_combine and _dot3) into kPrev
void env_stage(Program& p, const FixedKey& k, uint32_t unit, bool first) {
    const abi::PipeTexEnv& e = k.env[unit];
    const auto op_rgb = static_cast<PipeEnvOp>(e.op_rgb), op_a = static_cast<PipeEnvOp>(e.op_a);
    const bool dot = op_rgb == PipeEnvOp::kDot3Rgb || op_rgb == PipeEnvOp::kDot3Rgba;
    const uint32_t args = arity(op_rgb) > arity(op_a) ? arity(op_rgb) : arity(op_a);
    for (uint32_t j = 0; j < args; ++j)
        for (uint32_t c = 0; c < 4; ++c) {
            const bool alpha = c == 3;
            const PipeEnvOp op = alpha && op_rgb != PipeEnvOp::kDot3Rgba ? op_a : op_rgb;
            if (j >= arity(op)) continue;
            const uint32_t src = alpha ? e.src_a[j] : e.src_rgb[j], operand = alpha ? e.operand_a[j] : e.operand_rgb[j];
            const Src v = chan_of(env_source(k, unit, src, first), alpha || operand >= 2 ? 3 : c);
            if (operand & 1) p.op2(isa::kAdd, kArg + j, c, isa::one(), isa::neg(v));
            else p.mov(kArg + j, c, v);
        }
    const Src a[4] = {isa::gpr(kArg, 0), isa::gpr(kArg, 1), isa::gpr(kArg, 2), isa::gpr(kArg, 3)};
    if (dot) { // 4 * ((a.r - 0.5)(b.r - 0.5) + ...) in kTmp.w
        Src da[4], db[4];
        for (uint32_t c = 0; c < 3; ++c) {
            p.op2(isa::kAdd, kArg, c, a[c], isa::neg(isa::half()));
            p.op2(isa::kAdd, kArg + 1, c, isa::gpr(kArg + 1, c), isa::neg(isa::half()));
            da[c] = isa::gpr(kArg, c), db[c] = isa::gpr(kArg + 1, c);
        }
        da[3] = db[3] = isa::zero();
        p.dot4(kTmp, 3, da, db);
    }
    for (uint32_t c = 0; c < 4; ++c) {
        const bool alpha = c == 3;
        const PipeEnvOp op = alpha && op_rgb != PipeEnvOp::kDot3Rgba ? op_a : op_rgb;
        const Src x = isa::gpr(kArg, c), y = isa::gpr(kArg + 1, c), z = isa::gpr(kArg + 2, c);
        const uint32_t shift = alpha ? e.shift_a : e.shift_rgb;
        float scale = static_cast<float>(1u << (shift > 2 ? 2 : shift));
        switch (op) {
        case PipeEnvOp::kReplace: p.mov(kTmp, c, x); break;
        case PipeEnvOp::kModulate: p.op2(isa::kMulIeee, kTmp, c, x, y); break;
        case PipeEnvOp::kAdd: p.op2(isa::kAdd, kTmp, c, x, y); break;
        case PipeEnvOp::kAddSigned:
            p.op2(isa::kAdd, kTmp, c, x, y);
            p.op2(isa::kAdd, kTmp, c, isa::gpr(kTmp, c), isa::neg(isa::half()));
            break;
        case PipeEnvOp::kInterpolate:
            p.op2(isa::kAdd, kTmp, c, x, isa::neg(y));
            p.op3(isa::kMulAddIeee, kTmp, c, isa::gpr(kTmp, c), z, y);
            break;
        case PipeEnvOp::kSubtract: p.op2(isa::kAdd, kTmp, c, x, isa::neg(y)); break;
        default: // the dot products
            scale *= 4.0f;
            p.op2(isa::kMulIeee, kPrev, c, isa::gpr(kTmp, 3), isa::litf(scale), true);
            continue;
        }
        if (scale != 1.0f) p.op2(isa::kMulIeee, kPrev, c, isa::gpr(kTmp, c), isa::litf(scale), true);
        else p.mov(kPrev, c, isa::gpr(kTmp, c), true);
    }
}

} // namespace

// Fetches position, colours and the coordinates of each unit in mask; exports them as parameters 0, 1, 2...
bool fixed_vs(R600Dev* d, uint32_t mask, uint32_t& off, uint8_t& gprs) {
    for (const FixedVs& v : d->fixed_vs)
        if (v.mask == mask) return off = v.off, gprs = v.gprs, true;
    Program p(chip(d));
    isa::Fetch f;
    f.src = 0, f.resource = 0;
    f.dst = 1, f.format = kFmt32_32_32_32Float, f.num_format = 2, f.signed_comp = true, f.mega = 16, f.offset = 0;
    p.fetch(f, true);
    isa::Fetch c;
    c.src = 0, c.resource = 0, c.format = kFmt8_8_8_8, c.mega = 4;
    const uint8_t bgra[4] = {kSelZ, kSelY, kSelX, kSelW}; // 0xAARRGGBB in memory order B, G, R, A
    __builtin_memcpy(c.dst_sel, bgra, 4);
    c.dst = 2, c.offset = 16;
    p.fetch(c, true);
    c.dst = 3, c.offset = 20;
    p.fetch(c, true);
    uint32_t n = 0;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(mask >> u & 1)) continue;
        f.dst = static_cast<uint8_t>(4 + n++), f.offset = static_cast<uint16_t>(24 + 16 * u);
        p.fetch(f, true);
    }
    p.exp(isa::Export::kPos, 60, 1, 1, nullptr, true);
    p.exp(isa::Export::kParam, 0, 2, 2 + n, nullptr, true);
    FixedVs v;
    v.mask = mask;
    if (!store_program(d, p, v.off, v.gprs) || !d->fixed_vs.push(v)) return false;
    off = v.off, gprs = v.gprs;
    return true;
}

// Texture stages, colour sum and fog of k; kcache bank 0: constants 0-7 of the units, 8 the fog colour
bool fixed_ps(R600Dev* d, const FixedKey& k, uint32_t& off, uint8_t& gprs) {
    for (const FixedPs& e : d->fixed_ps)
        if (!__builtin_memcmp(&e.key, &k, sizeof(k))) return off = e.off, gprs = e.gprs, true;
    Program p(chip(d));
    uint32_t n = 0;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(k.units >> u & 1)) continue;
        const uint32_t coord = kCoord + n++;
        const uint8_t kind = k.coord[u];
        if (kind != kCoordCube) { // s / q, t / q, r / q
            p.op1(isa::kRecipIeee, kTmp, 3, isa::gpr(coord, 3));
            for (uint32_t c = 0; c < (kind == kCoord3d ? 3u : 2u); ++c)
                p.op2(isa::kMulIeee, coord, c, isa::gpr(coord, c), isa::gpr(kTmp, 3));
        }
        if (kind == kCoord1d) p.mov(coord, 1, isa::half());
    }
    n = 0;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(k.units >> u & 1)) continue;
        isa::Fetch f;
        f.inst = isa::kTexSample, f.resource = static_cast<uint8_t>(u), f.sampler = static_cast<uint8_t>(u);
        f.src = static_cast<uint8_t>(kCoord + n++), f.dst = static_cast<uint8_t>(kTexel + u);
        const bool texels = k.coord[u] == kCoordRect || (k.unnormalized >> u & 1);
        for (bool& b : f.normalized) b = !texels;
        p.fetch(f, false);
    }
    bool first = true;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(k.units >> u & 1)) continue;
        env_stage(p, k, u, first);
        first = false;
    }
    const uint32_t out = first ? kPrimary : kPrev;
    if (k.sum)
        for (uint32_t c = 0; c < 3; ++c) p.op2(isa::kAdd, kPrev, c, isa::gpr(out, c), isa::gpr(kSecondary, c), true);
    if (k.sum && out != kPrev) p.mov(kPrev, 3, isa::gpr(out, 3));
    const uint32_t col = k.sum ? kPrev : out;
    if (k.fog) { // mix(fog, colour, f) with f in the secondary colour's alpha (tnl::Vertex)
        for (uint32_t c = 0; c < 3; ++c) p.op2(isa::kAdd, kTmp, c, isa::gpr(col, c), isa::neg(isa::kconst(0, 8, c)));
        for (uint32_t c = 0; c < 3; ++c)
            p.op3(isa::kMulAddIeee, kPrev, c, isa::gpr(kTmp, c), isa::gpr(kSecondary, 3), isa::kconst(0, 8, c));
        if (col != kPrev) p.mov(kPrev, 3, isa::gpr(col, 3));
    }
    p.exp(isa::Export::kPixel, 0, k.fog || k.sum ? kPrev : out);
    FixedPs e;
    e.key = k;
    if (!store_program(d, p, e.off, e.gprs) || !d->fixed_ps.push(e)) return false;
    off = e.off, gprs = e.gprs;
    return true;
}

} // namespace fb::r600
