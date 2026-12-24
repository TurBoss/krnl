// Fragment programs of the R300 to R500 pixel shader (US): one instruction model for both encodings, the program of
// the fixed-function state, and the R300 and R500 instruction words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/fixed.h"
#include "core/vec.h"

namespace fb::r300::us {

// Operations of both units; kDp: the alpha unit takes the dot product of the RGB unit; from kSin on R500 only
enum Op : uint8_t { kMad, kDp3, kDp4, kMin, kMax, kCnd, kCmp, kFrc, kDp, kEx2, kLn2, kRcp, kRsq, kSin, kCos, kMdh, kMdv };
// Components an RGB input takes (rgb, rrr, ggg, bbb, aaa, gbr, brg; R500: any in Arg::sel); the alpha unit takes one of
// r, g, b, a
enum Swz : uint8_t { kRgb, kRrr, kGgg, kBbb, kAaa, kGbr, kBrg, kSwzAny };
enum Kind : uint8_t { kNone, kTemp, kConst, kSrcp, kZero, kHalf, kOne };
enum Mod : uint8_t { kNop, kNeg, kAbs, kNab };
// Presubtract of src0 (p0) and src1 (p1): 1 - 2 p0, p1 - p0, p1 + p0, 1 - p0
enum Pre : uint8_t { kBias, kSub, kAdd, kInv, kNoPre = 0xff };

struct Arg {
    Kind kind = kNone;
    uint8_t index = 0, swz = kRgb, mod = kNop;
    uint16_t sel = 0; // kSwzAny: three 3-bit R500 selects (r, g, b, a, 0, 0.5, 1) of an RGB input, one of an alpha input
};
inline Arg temp(uint32_t t, uint8_t swz = kRgb, uint8_t mod = kNop) { return {kTemp, static_cast<uint8_t>(t), swz, mod}; }
inline Arg cnst(uint32_t c, uint8_t swz = kRgb) { return {kConst, static_cast<uint8_t>(c), swz, kNop}; }
inline Arg inl(Kind k, uint8_t mod = kNop) { return {k, 0, kRgb, mod}; }
inline Arg srcp(uint8_t swz) { return {kSrcp, 0, swz, kNop}; }

// One unit's half of an instruction
struct Half {
    Op op = kMad;
    Arg a, b, c;
    uint8_t pre = kNoPre;
    Arg p0, p1;            // registers of the presubtract, in their unit's own components
    uint8_t dst = 0xff;    // temporary, 0xff: none
    bool out = false;      // to colour output `target`
    uint8_t omod = 0;      // *1, *2, *4, *8, /2, /4, /8
    bool clamp = false;
    uint8_t wmask = 7, omask = 7; // RGB components written to dst and to the output
    uint8_t target = 0;
    bool wout = false;    // alpha to the depth output
    bool compute = false; // no result written, the other unit takes it (dot products, SOP)
    bool used() const { return dst != 0xff || out || wout || compute; }
};
struct Alu {
    Half rgb, alpha;
};
enum TexOp : uint8_t { kTexLd = 1, kTexKill = 2, kTexProj = 3, kTexLodBias = 4 };
struct Tex {
    uint8_t op, unit, src, dst;
    bool unscaled = false; // R500: texel coordinates
};
// R300 indirection level: the texture and ALU instructions before these ends
struct Node {
    uint16_t tex_end, alu_end;
};

struct Program {
    gpu::Vec<Tex> tex;
    gpu::Vec<Alu> alu;
    gpu::Vec<float> consts; // four per constant
    gpu::Vec<Node> nodes;   // R300 indirection levels, none: one level
    uint32_t temps = 0;     // highest temporary + 1
    bool ok = true;         // false: out of memory
    void clear() { tex.clear(), alu.clear(), consts.clear(), nodes.clear(), temps = 0, ok = true; }
    uint32_t add_const(const float* v) {
        for (uint32_t i = 0; i < 4; ++i) ok &= consts.push(v[i]);
        return consts.size() / 4u - 1u;
    }
};

// Registers the rasterizer fills: colour 0 and 1, then the coordinates of texture unit u
constexpr uint32_t kPrimary = 0, kSecondary = 1, kCoord0 = 2;

// Input of the program of the fixed-function state
struct FixedIn {
    const gpu::pipe::Fixed* ff;
    uint32_t units;      // active texture units
    uint32_t proj;       // units sampled with the projective divide
    bool color_sum, fog;
    const float* fog_color;
    bool r500; // the R500 encoding, whose units read their own source tables
};
void fixed_program(const FixedIn& in, Program& p);

// Limits of an encoding
struct Limits {
    uint32_t alu, tex, temps, consts;
};
constexpr Limits kR300Limits{64, 32, 32, 32}, kR500Limits{512, 512, 128, 256};
inline bool fits(const Program& p, const Limits& l) {
    return p.ok && p.alu.size() <= l.alu && p.tex.size() <= l.tex && p.temps <= l.temps && p.consts.size() / 4u <= l.consts &&
           p.alu.size() + (l.alu == kR500Limits.alu ? p.tex.size() : 0u) <= l.alu;
}

// R300 and R400 words: TEX_INST, then RGB_ADDR, ALPHA_ADDR, RGB_INST, ALPHA_INST of each ALU instruction, with
// US_CONFIG, US_CODE_OFFSET and US_CODE_ADDR_0 to 3
struct R300Code {
    uint32_t tex[32], rgb_addr[64], alpha_addr[64], rgb_inst[64], alpha_inst[64];
    uint32_t ntex, nalu;
    uint32_t config, offset, addr[4];
};
bool encode_r300(const Program& p, R300Code& out);

// R500: six words per instruction, in the order of GA_US_VECTOR_DATA
bool encode_r500(const Program& p, gpu::Vec<uint32_t>& out);

// S16E7 of the R300 constants (r3xx US_ALU_CONST_R)
uint32_t float24(float f);

} // namespace fb::r300::us
