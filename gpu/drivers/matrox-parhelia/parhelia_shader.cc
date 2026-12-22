// Matrox Parhelia: Programmable VS (96-bit WARP ISA) & FS (Fragment Combiner) compilers
// Ported from René Rebe's Mesa Parhelia drivers (p3d_warp.c, parhelia_vs_compile.c, parhelia_fs_compile.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-parhelia/parhelia_internal.h"
#include "core/shader/ir.h"

namespace fb::parhelia {

namespace {

// ---------------------------------------------------------------------------
// 96-bit WARP instruction encoder (bit-exact port of p3d_warp.c)
// ---------------------------------------------------------------------------
constexpr uint8_t kWarpFileV = 0, kWarpFileR = 1, kWarpFileC = 3;
constexpr uint8_t kWarpDstR = 1, kWarpDstO = 2;

constexpr uint8_t kWarpOpWra  = 0x60u;
constexpr uint8_t kWarpOpMin  = 0x61u;
constexpr uint8_t kWarpOpMax  = 0x62u;
constexpr uint8_t kWarpOpAdd  = 0x71u;
constexpr uint8_t kWarpOpMul  = 0x75u;
constexpr uint8_t kWarpOpMad  = 0x76u;
constexpr uint8_t kWarpOpDp4  = 0x77u;
constexpr uint8_t kWarpOpDp3  = 0x78u;
constexpr uint8_t kWarpOpSmul = 0x89u;
constexpr uint8_t kWarpOpRsq  = 0x8Au;
constexpr uint8_t kWarpOpExp  = 0x91u;
constexpr uint8_t kWarpOpLog  = 0x92u;
constexpr uint8_t kWarpSopMov = 1u;
constexpr uint8_t kWarpSopFrc = 4u;
constexpr uint8_t kWarpSopFlr = 5u;

constexpr uint16_t warp_swz(uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    return static_cast<uint16_t>((x & 7u) | ((y & 7u) << 3) | ((z & 7u) << 6) | ((w & 7u) << 9));
}
constexpr uint16_t kWarpSwzId   = warp_swz(0, 1, 2, 3);
constexpr uint16_t kWarpSwzOne  = warp_swz(5, 5, 5, 5);

constexpr uint16_t ir_swz_to_warp(uint8_t s) {
    return warp_swz(gpu::shader::swz_comp(s, 0), gpu::shader::swz_comp(s, 1),
                    gpu::shader::swz_comp(s, 2), gpu::shader::swz_comp(s, 3));
}

struct WarpSrc {
    uint8_t  file = kWarpFileR;
    uint8_t  index = 0;
    uint8_t  neg = 0;
    uint16_t swizzle = kWarpSwzId;
};

struct WarpInst {
    uint8_t op = kWarpOpWra;
    uint8_t dst_file = kWarpDstR, dst_index = 0, dst_mask = 0;
    uint8_t nsrc = 0;
    WarpSrc src[3]{};
    uint8_t sop = 0;
    uint8_t sdst_file = kWarpDstR, sdst_index = 0, sdst_mask = 0;
    WarpSrc ssrc{};
};

void warp_swz_shared(uint32_t w[3], uint16_t swizzle, uint32_t owner_is_src2) {
    if (swizzle != kWarpSwzId) {
        w[1] = (w[1] & 0x3FFFFFFFu) | (static_cast<uint32_t>(swizzle & 3u) << 30);
        w[2] = (w[2] & (owner_is_src2 ? 0xFFFFFC00u : 0xFFBFFc00u)) |
               static_cast<uint32_t>(swizzle >> 2) |
               (owner_is_src2 ? 0x00400000u : 0u);
    } else if (((w[2] >> 22) & 1u) == owner_is_src2) {
        w[1] &= 0x3FFFFFFFu;
        w[2] = (w[2] & 0xFFFFFDA2u) | 0x1A2u;
    }
}

void warp_extend(uint32_t w[3], uint32_t index, uint32_t operand) {
    if (index < 16u) return;
    w[1] = (w[1] & 0xFFF03FFFu) | ((index & 0x70u) << 10) | (operand << 17);
}

void warp_encode(const WarpInst& in, uint32_t out[3]) {
    uint32_t w[3] = {0x00080200u, 0x00440000u, 0xB01A21A2u};
    w[2] = (w[2] & ~0x7F800000u) | (static_cast<uint32_t>(in.op) << 23);
    if (in.dst_mask) {
        w[0] = (w[0] & 0xFFF003FFu) |
               (static_cast<uint32_t>(in.dst_file & 3u) << 18) |
               (static_cast<uint32_t>(in.dst_index & 0xFu) << 14) |
               (static_cast<uint32_t>(in.dst_mask & 0xFu) << 10);
    }
    if (in.sop) {
        w[1] = (w[1] & ~0x1E00u) | (static_cast<uint32_t>(in.sop & 0xFu) << 9);
        w[0] = (w[0] & 0xFFFFFC00u) |
               (static_cast<uint32_t>(in.sdst_file & 3u) << 8) |
               (static_cast<uint32_t>(in.sdst_index & 0xFu) << 4) |
               static_cast<uint32_t>(in.sdst_mask & 0xFu);
    }
    for (uint32_t i = 0; i < in.nsrc && i < 3u; ++i) {
        const WarpSrc& s = in.src[i];
        if (i == 0u) {
            w[1] = (w[1] & 0xFFFFFE03u) |
                   (static_cast<uint32_t>(s.file & 3u) << 7) |
                   (static_cast<uint32_t>(s.neg ? 1u : 0u) << 6) |
                   (static_cast<uint32_t>(s.index & 0xFu) << 2);
            w[2] = (w[2] & ~0x003FFC00u) | (static_cast<uint32_t>(s.swizzle & 0xFFFu) << 10);
            warp_extend(w, s.index, 0u);
        } else if (i == 1u) {
            w[1] = (w[1] & ~3u) | static_cast<uint32_t>(s.file & 3u);
            w[0] = (w[0] & 0x07FFFFFFu) |
                   (static_cast<uint32_t>(s.neg ? 1u : 0u) << 31) |
                   (static_cast<uint32_t>(s.index & 0xFu) << 27);
            warp_swz_shared(w, s.swizzle, 0u);
            warp_extend(w, s.index, 1u);
        } else {
            w[0] = (w[0] & 0xF80FFFFFu) |
                   (static_cast<uint32_t>(s.file & 3u) << 25) |
                   (static_cast<uint32_t>(s.neg ? 1u : 0u) << 24) |
                   (static_cast<uint32_t>(s.index & 0xFu) << 20);
            warp_swz_shared(w, s.swizzle, 1u);
            warp_extend(w, s.index, 2u);
        }
    }
    if (in.sop && in.nsrc < 3u) {
        const WarpSrc& s = in.ssrc;
        w[0] = (w[0] & 0xF80FFFFFu) |
               (static_cast<uint32_t>(s.file & 3u) << 25) |
               (static_cast<uint32_t>(s.neg ? 1u : 0u) << 24) |
               (static_cast<uint32_t>(s.index & 0xFu) << 20);
        warp_swz_shared(w, s.swizzle, 1u);
        warp_extend(w, s.index, 2u);
    }
    out[0] = w[0];
    out[1] = w[1];
    out[2] = w[2];
}

// ---------------------------------------------------------------------------
// Compiled Parhelia shader object
// ---------------------------------------------------------------------------
constexpr uint32_t kMaxWarpInsns = 128u;
constexpr uint32_t kMaxLiterals  = 14u; // c[2..15] (c[0]=vp_scale, c[1]=vp_offset)
constexpr uint32_t kConstBase    = 16u; // cb[0] starts at c[16]

struct ParheliaShader {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;

    // Vertex shader (WARP 96-bit program)
    uint32_t warp_words[kMaxWarpInsns * 3u]{};
    uint32_t warp_insns = 0u;
    uint32_t literals[kMaxLiterals][4]{};
    uint32_t literal_count = 0u;
    uint32_t max_cb0_vec4 = 0u;
    uint32_t vs_in_count = 0u;
    uint8_t  vs_in_vreg[16]{};   // IR input index -> WARP v[reg]
    uint8_t  vs_out_oreg[16]{};  // IR output index -> WARP o[reg]
    uint32_t vs_texcoords = 0u;
    bool     vs_has_color = false;

    // Fragment shader (Combiner program)
    CombProgram comb{};
    uint32_t fs_tex_mask = 0u;
};

// Map IR temp index 0..11 -> WARP r0..r9, r12..r13 (skipping light accumulator r10/r11 and epilogue r14/r15)
int map_vs_temp(uint32_t t) {
    if (t < 10u) return static_cast<int>(t);
    if (t < 12u) return static_cast<int>(t + 2u);
    return -1;
}

bool emit_warp(ParheliaShader& sh, const WarpInst& in) {
    if (sh.warp_insns + 3u >= kMaxWarpInsns) return false;
    warp_encode(in, sh.warp_words + sh.warp_insns * 3u);
    ++sh.warp_insns;
    return true;
}

bool compile_vs(const gpu::shader::Module& ir, ParheliaShader& sh) {
    using namespace gpu::shader;
    if (ir.temps > 12u || ir.inputs.size() > 16u || ir.outputs.size() > 16u) return false;
    sh.stage = Stage::kVertex;
    sh.vs_in_count = static_cast<uint32_t>(ir.inputs.size());

    // Assign WARP input slots: pos -> v0, color -> v5, color1 -> v6, texcoord/generic -> v7+
    uint8_t next_tc = 7u;
    for (uint32_t i = 0; i < ir.inputs.size(); ++i) {
        const Io& io = ir.inputs[i];
        if (io.sem == Sem::kPosition || (io.sem == Sem::kGeneric && io.index == 0u)) {
            sh.vs_in_vreg[i] = 0u;
        } else if (io.sem == Sem::kColor && io.index == 0u) {
            sh.vs_in_vreg[i] = 5u;
        } else if (io.sem == Sem::kColor && io.index == 1u) {
            sh.vs_in_vreg[i] = 6u;
        } else if (io.sem == Sem::kGeneric && io.index == 1u) {
            sh.vs_in_vreg[i] = 5u;
        } else {
            sh.vs_in_vreg[i] = next_tc++;
        }
    }

    // Assign WARP output slots: position -> o0 (buffered in r14 for viewport epilogue),
    // color0 -> o1, color1/fog -> o2, texcoords/varyings -> o3..o6.
    uint8_t next_out_tc = 3u;
    int pos_out_idx = -1;
    for (uint32_t i = 0; i < ir.outputs.size(); ++i) {
        const Io& io = ir.outputs[i];
        if (io.sem == Sem::kPosition) {
            sh.vs_out_oreg[i] = 0u;
            pos_out_idx = static_cast<int>(i);
        } else if (io.sem == Sem::kColor && io.index == 0u) {
            sh.vs_out_oreg[i] = 1u;
            sh.vs_has_color = true;
        } else if ((io.sem == Sem::kColor && io.index == 1u) || io.sem == Sem::kFog) {
            sh.vs_out_oreg[i] = 2u;
        } else {
            sh.vs_out_oreg[i] = next_out_tc++;
            ++sh.vs_texcoords;
        }
    }
    if (pos_out_idx < 0) return false;

    auto resolve_src = [&](const Src& s, WarpSrc& out) -> bool {
        if (s.rel != kNoRel || s.abs) return false;
        out.neg = s.neg ? 1u : 0u;
        out.swizzle = ir_swz_to_warp(s.swizzle);
        switch (s.file) {
            case File::kTemp: {
                const int r = map_vs_temp(s.index);
                if (r < 0) return false;
                out.file = kWarpFileR;
                out.index = static_cast<uint8_t>(r);
                return true;
            }
            case File::kInput:
                if (s.index >= ir.inputs.size()) return false;
                out.file = kWarpFileV;
                out.index = sh.vs_in_vreg[s.index];
                return true;
            case File::kConst:
                if (s.buf != 0u || kConstBase + s.index > 127u) return false;
                out.file = kWarpFileC;
                out.index = static_cast<uint8_t>(kConstBase + s.index);
                if (s.index + 1u > sh.max_cb0_vec4) sh.max_cb0_vec4 = s.index + 1u;
                return true;
            case File::kImm: {
                if (s.index * 4u + 3u >= ir.imm.size()) return false;
                const uint32_t* v = &ir.imm[s.index * 4u];
                // Check if all 0.0 / 1.0 so we can use WARP swizzle literals for free!
                bool all_01 = true;
                uint32_t sw[4];
                for (uint32_t c = 0; c < 4u; ++c) {
                    const uint32_t lane = v[swz_comp(s.swizzle, static_cast<uint8_t>(c))];
                    if (lane == 0x00000000u) sw[c] = 4u;
                    else if (lane == 0x3F800000u) sw[c] = 5u;
                    else { all_01 = false; break; }
                }
                if (all_01) {
                    out.file = kWarpFileR;
                    out.index = 1u;
                    out.swizzle = warp_swz(sw[0], sw[1], sw[2], sw[3]);
                    return true;
                }
                uint32_t lit = 0u;
                for (; lit < sh.literal_count; ++lit) {
                    if (sh.literals[lit][0] == v[0] && sh.literals[lit][1] == v[1] &&
                        sh.literals[lit][2] == v[2] && sh.literals[lit][3] == v[3]) break;
                }
                if (lit == sh.literal_count) {
                    if (sh.literal_count >= kMaxLiterals) return false;
                    for (uint32_t c = 0; c < 4u; ++c) sh.literals[lit][c] = v[c];
                    ++sh.literal_count;
                }
                out.file = kWarpFileC;
                out.index = static_cast<uint8_t>(2u + lit);
                return true;
            }
            default:
                return false;
        }
    };

    auto resolve_dst = [&](const Dst& d, uint8_t& df, uint8_t& di, uint8_t& dm) -> bool {
        if (d.rel != kNoRel || d.sat) return false;
        dm = d.mask & 0xFu;
        if (d.file == File::kTemp) {
            const int r = map_vs_temp(d.index);
            if (r < 0) return false;
            df = kWarpDstR;
            di = static_cast<uint8_t>(r);
            return true;
        }
        if (d.file == File::kOutput) {
            if (d.index >= ir.outputs.size()) return false;
            if (static_cast<int>(d.index) == pos_out_idx) {
                // Stage clip-space position in r14 for viewport-transform epilogue.
                df = kWarpDstR;
                di = 14u;
            } else {
                df = kWarpDstO;
                di = sh.vs_out_oreg[d.index];
            }
            return true;
        }
        return false;
    };

    for (uint32_t i = 0; i < ir.code.size(); ++i) {
        const Inst& ins = ir.code[i];
        if (ins.op == Op::kNop || ins.op == Op::kRet) continue;
        uint8_t df = 0, di = 0, dm = 0;
        if (!resolve_dst(ins.dst, df, di, dm)) return false;

        WarpInst wi{};
        WarpSrc s0{}, s1{}, s2{};
        switch (ins.op) {
            case Op::kMov:
                if (!resolve_src(ins.src[0], s0)) return false;
                wi.op = kWarpOpWra;
                wi.sop = kWarpSopMov;
                wi.sdst_file = df; wi.sdst_index = di; wi.sdst_mask = dm;
                wi.ssrc = s0;
                break;
            case Op::kFloor:
            case Op::kFract:
                if (!resolve_src(ins.src[0], s0)) return false;
                wi.op = kWarpOpWra;
                wi.sop = (ins.op == Op::kFloor) ? kWarpSopFlr : kWarpSopFrc;
                wi.sdst_file = df; wi.sdst_index = di; wi.sdst_mask = dm;
                wi.ssrc = s0;
                break;
            case Op::kAdd:
            case Op::kMul:
            case Op::kDp3:
            case Op::kDp4:
            case Op::kMin:
            case Op::kMax:
                if (!resolve_src(ins.src[0], s0) || !resolve_src(ins.src[1], s1)) return false;
                wi.op = (ins.op == Op::kAdd) ? kWarpOpAdd
                      : (ins.op == Op::kMul) ? kWarpOpMul
                      : (ins.op == Op::kDp3) ? kWarpOpDp3
                      : (ins.op == Op::kDp4) ? kWarpOpDp4
                      : (ins.op == Op::kMin) ? kWarpOpMin : kWarpOpMax;
                wi.dst_file = df; wi.dst_index = di; wi.dst_mask = dm;
                wi.nsrc = 2u; wi.src[0] = s0; wi.src[1] = s1;
                break;
            case Op::kMad:
                if (!resolve_src(ins.src[0], s0) || !resolve_src(ins.src[1], s1) ||
                    !resolve_src(ins.src[2], s2)) return false;
                wi.op = kWarpOpMad;
                wi.dst_file = df; wi.dst_index = di; wi.dst_mask = dm;
                wi.nsrc = 3u; wi.src[0] = s0; wi.src[1] = s1; wi.src[2] = s2;
                break;
            case Op::kRcp:
            case Op::kRsq:
            case Op::kExp2:
            case Op::kLog2:
                if (!resolve_src(ins.src[0], s0)) return false;
                // Scalar ops read s0.w; replicate chosen component into .w.
                wi.op = (ins.op == Op::kRcp) ? kWarpOpSmul
                      : (ins.op == Op::kRsq) ? kWarpOpRsq
                      : (ins.op == Op::kExp2) ? kWarpOpExp : kWarpOpLog;
                wi.dst_file = df; wi.dst_index = di; wi.dst_mask = dm;
                wi.nsrc = 2u;
                wi.src[0] = s0;
                wi.src[1] = WarpSrc{kWarpFileR, 1u, 0u, kWarpSwzOne};
                break;
            default:
                return false;
        }
        if (!emit_warp(sh, wi)) return false;
    }

    // Perspective divide + viewport transform epilogue (parhelia_vs_compile.c):
    // 1. SMUL r15.xyz, r14.w, r14.xyz  (r15 = clip.xyz / clip.w), co-issue MOV o11, r14 (clip copy)
    {
        WarpInst ep{};
        ep.op = kWarpOpSmul;
        ep.dst_file = kWarpDstR; ep.dst_index = 15u; ep.dst_mask = 0x7u;
        ep.nsrc = 2u;
        ep.src[0] = WarpSrc{kWarpFileR, 14u, 0u, warp_swz(3, 3, 3, 3)};
        ep.src[1] = WarpSrc{kWarpFileR, 14u, 0u, kWarpSwzId};
        ep.sop = kWarpSopMov;
        ep.sdst_file = kWarpDstO; ep.sdst_index = 11u; ep.sdst_mask = 0xFu;
        ep.ssrc = WarpSrc{kWarpFileR, 14u, 0u, kWarpSwzId};
        if (!emit_warp(sh, ep)) return false;
    }
    // 2. SMUL r15.w, r14.w, 1.0  (1/w in r15.w)
    {
        WarpInst rhw{};
        rhw.op = kWarpOpSmul;
        rhw.dst_file = kWarpDstR; rhw.dst_index = 15u; rhw.dst_mask = 0x8u;
        rhw.nsrc = 2u;
        rhw.src[0] = WarpSrc{kWarpFileR, 14u, 0u, warp_swz(3, 3, 3, 3)};
        rhw.src[1] = WarpSrc{kWarpFileR, 1u, 0u, kWarpSwzOne};
        if (!emit_warp(sh, rhw)) return false;
    }
    // 3. MAD o0.xyz, r15.xyz, c[0].xyz, c[1].xyz  + co-issue MOV o0.w, r15.w
    {
        WarpInst vp{};
        vp.op = kWarpOpMad;
        vp.dst_file = kWarpDstO; vp.dst_index = 0u; vp.dst_mask = 0x7u;
        vp.nsrc = 3u;
        vp.src[0] = WarpSrc{kWarpFileR, 15u, 0u, kWarpSwzId};
        vp.src[1] = WarpSrc{kWarpFileC, 0u, 0u, kWarpSwzId};
        vp.src[2] = WarpSrc{kWarpFileC, 1u, 0u, kWarpSwzId};
        if (!emit_warp(sh, vp)) return false;

        WarpInst vw{};
        vw.op = kWarpOpWra;
        vw.sop = kWarpSopMov;
        vw.sdst_file = kWarpDstO; vw.sdst_index = 0u; vw.sdst_mask = 0x8u;
        vw.ssrc = WarpSrc{kWarpFileR, 15u, 0u, kWarpSwzId};
        if (!emit_warp(sh, vw)) return false;
    }
    // 4. END + padding word (canonical Parhelia WARP terminator)
    if (sh.warp_insns + 2u > kMaxWarpInsns) return false;
    uint32_t* endp = sh.warp_words + sh.warp_insns * 3u;
    endp[0] = 0x00000200u; endp[1] = 0x00040000u; endp[2] = 0x14C00000u;
    endp[3] = 0x00080200u; endp[4] = 0x00440000u; endp[5] = 0x301A21A2u;
    sh.warp_insns += 2u;
    return true;
}

// ---------------------------------------------------------------------------
// Fragment Shader -> Parhelia Combiner compiler
// ---------------------------------------------------------------------------
float u2f(uint32_t u) {
    float f = 0.0f;
    __builtin_memcpy(&f, &u, sizeof(f));
    return f;
}

bool imm_is_scalar(const gpu::shader::Module& ir, const gpu::shader::Src& s, float val) {
    if (s.file != gpu::shader::File::kImm || s.index * 4u + 3u >= ir.imm.size()) return false;
    for (uint32_t c = 0; c < 3u; ++c) {
        const float f = u2f(ir.imm[s.index * 4u + gpu::shader::swz_comp(s.swizzle, static_cast<uint8_t>(c))]);
        const float v = s.neg ? -f : f;
        if (v < val - 1e-5f || v > val + 1e-5f) return false;
    }
    return true;
}

bool compile_fs(const gpu::shader::Module& ir, ParheliaShader& sh) {
    using namespace gpu::shader;
    if (ir.temps > 8u) return false;
    sh.stage = Stage::kFragment;
    sh.comb = CombProgram{};
    sh.fs_tex_mask = 0u;

    uint8_t temp_reg[8]{4u, 5u, 4u, 5u, 4u, 5u, 4u, 5u};
    bool has_tex_temp[8]{};
    // Track simple algebraic expressions per temp for polynomial folding (1-x, x-0.5, 2x-1, a*b).
    struct ExprTrack {
        bool valid = false;
        uint8_t kind = 0; // 1=invert(1-x), 2=bias(x-0.5), 3=bx2(2x-1), 4=mul(a,b)
        CombSrc a{}, b{};
    };
    ExprTrack expr[8]{};

    auto map_src = [&](const Src& s, CombInst& ci, CombSrc& out) -> bool {
        if (s.rel != kNoRel || s.abs) return false;
        out.mod = s.neg ? 1u : 0u;
        const uint8_t c0 = swz_comp(s.swizzle, 0);
        const bool rep = (swz_comp(s.swizzle, 1) == c0 && swz_comp(s.swizzle, 2) == c0);
        out.rep = rep ? (c0 == 0 ? 3u : (c0 == 1 ? 2u : (c0 == 2 ? 1u : 4u))) : 0u;
        switch (s.file) {
            case File::kTemp:
                if (s.index >= 8u) return false;
                // Fold tracked source modifiers (invert, bias, bx2) directly into operand!
                if (expr[s.index].valid && expr[s.index].kind >= 1u && expr[s.index].kind <= 3u && !s.neg) {
                    out = expr[s.index].a;
                    out.mod = (expr[s.index].kind == 1u) ? 0xFu
                            : (expr[s.index].kind == 2u) ? 2u : 4u;
                    return true;
                }
                out.reg = temp_reg[s.index];
                return true;
            case File::kInput:
                if (s.index >= ir.inputs.size()) return false;
                out.reg = (ir.inputs[s.index].index == 0u) ? 0x10u : 0x11u;
                return true;
            case File::kImm: {
                if (s.index * 4u + 3u >= ir.imm.size()) return false;
                uint32_t slot = ci.has_const[0] ? 1u : 0u;
                if (ci.has_const[slot]) return false;
                ci.has_const[slot] = 1u;
                ci.const_is_cb[slot] = 0u;
                for (uint32_t c = 0; c < 4u; ++c) {
                    ci.constant[slot][c] = u2f(ir.imm[s.index * 4u + c]);
                }
                out.reg = static_cast<uint8_t>(0xEu + slot);
                return true;
            }
            case File::kConst: {
                if (s.buf != 0u) return false;
                uint32_t slot = ci.has_const[0] ? 1u : 0u;
                if (ci.has_const[slot]) return false;
                ci.has_const[slot] = 1u;
                ci.const_is_cb[slot] = 1u;
                ci.const_cb_idx[slot] = static_cast<uint16_t>(s.index);
                out.reg = static_cast<uint8_t>(0xEu + slot);
                return true;
            }
            default:
                return false;
        }
    };

    for (uint32_t i = 0; i < ir.code.size(); ++i) {
        const Inst& ins = ir.code[i];
        if (ins.op == Op::kNop || ins.op == Op::kRet) continue;
        if (ins.op == Op::kTex) {
            if (ins.unit >= 4u || ins.dst.file != File::kTemp || ins.dst.index >= 8u) return false;
            sh.fs_tex_mask |= (1u << ins.unit);
            temp_reg[ins.dst.index] = ins.unit;
            has_tex_temp[ins.dst.index] = true;
            expr[ins.dst.index].valid = false;
            continue;
        }

        // Peephole 1: fold Mul(prev_slot_dst, 2.0 / 4.0 / 0.5) into previous slot's result scale!
        if (ins.op == Op::kMul && sh.comb.count > 0u && ins.src[0].file == File::kTemp &&
            ins.src[0].index < 8u && !ins.src[0].neg) {
            uint8_t sc = 0u;
            if (imm_is_scalar(ir, ins.src[1], 2.0f)) sc = 1u;      // x2
            else if (imm_is_scalar(ir, ins.src[1], 4.0f)) sc = 2u; // x4
            else if (imm_is_scalar(ir, ins.src[1], 0.5f)) sc = 7u; // /2
            if (sc != 0u) {
                CombInst& prev = sh.comb.inst[sh.comb.count - 1u];
                const uint8_t src_reg = temp_reg[ins.src[0].index];
                const uint8_t dst_reg = (ins.dst.file == File::kOutput) ? 4u : src_reg;
                if (prev.rgb.used && prev.rgb.dst == src_reg && prev.rgb.scale == 0u) {
                    prev.rgb.scale = sc;
                    prev.rgb.dst = dst_reg;
                    if (ins.dst.sat) prev.rgb.sat = 1u;
                    if (prev.alpha.used && prev.alpha.dst == src_reg && prev.alpha.scale == 0u) {
                        prev.alpha.scale = sc;
                        prev.alpha.dst = dst_reg;
                        if (ins.dst.sat) prev.alpha.sat = 1u;
                    }
                    if (ins.dst.file == File::kTemp && ins.dst.index < 8u) temp_reg[ins.dst.index] = dst_reg;
                    continue;
                }
            }
        }

        // Peephole 2: recognize source modifiers 1-x, x-0.5, 2x-1 into temp without spending a slot!
        if (ins.dst.file == File::kTemp && ins.dst.index < 8u && !ins.dst.sat) {
            CombInst scratch{};
            CombSrc s0{};
            if (ins.op == Op::kAdd && imm_is_scalar(ir, ins.src[0], 1.0f) && ins.src[1].neg) {
                Src pos = ins.src[1]; pos.neg = false;
                if (map_src(pos, scratch, s0) && !scratch.has_const[0]) {
                    expr[ins.dst.index] = ExprTrack{true, 1u, s0, {}};
                    continue;
                }
            }
            if (ins.op == Op::kAdd && imm_is_scalar(ir, ins.src[1], -0.5f)) {
                if (map_src(ins.src[0], scratch, s0) && !scratch.has_const[0]) {
                    expr[ins.dst.index] = ExprTrack{true, 2u, s0, {}};
                    continue;
                }
            }
            if (ins.op == Op::kMad && imm_is_scalar(ir, ins.src[1], 2.0f) && imm_is_scalar(ir, ins.src[2], -1.0f)) {
                if (map_src(ins.src[0], scratch, s0) && !scratch.has_const[0]) {
                    expr[ins.dst.index] = ExprTrack{true, 3u, s0, {}};
                    continue;
                }
            }
        }

        // Co-issue check: if this is an alpha-only op and the previous slot only used RGB, share the slot!
        const bool want_rgb = (ins.dst.mask & 0x7u) != 0u;
        const bool want_a   = (ins.dst.mask & 0x8u) != 0u;
        bool coissue = false;
        if (!want_rgb && want_a && sh.comb.count > 0u && !sh.comb.inst[sh.comb.count - 1u].alpha.used) {
            coissue = true;
        }
        if (!coissue && sh.comb.count >= kCombQuantum) return false;
        CombInst& ci = coissue ? sh.comb.inst[sh.comb.count - 1u] : sh.comb.inst[sh.comb.count];
        if (!coissue) ci = CombInst{};

        uint8_t dst_reg = 4u;
        if (ins.dst.file == File::kOutput) {
            dst_reg = 4u;
        } else if (ins.dst.file == File::kTemp && ins.dst.index < 8u) {
            dst_reg = has_tex_temp[ins.dst.index] ? 4u : ((ins.dst.index & 1u) ? 5u : 4u);
            temp_reg[ins.dst.index] = dst_reg;
            has_tex_temp[ins.dst.index] = false;
            expr[ins.dst.index].valid = false;
        } else {
            return false;
        }

        // Peephole 3: LRP fusion: Add(Mul(a, t), Mul(b, 1-t)) -> LRP(a, b, t) (op 0x05)!
        if (ins.op == Op::kAdd && ins.src[0].file == File::kTemp && ins.src[1].file == File::kTemp &&
            ins.src[0].index < 8u && ins.src[1].index < 8u &&
            expr[ins.src[0].index].valid && expr[ins.src[0].index].kind == 4u &&
            expr[ins.src[1].index].valid && expr[ins.src[1].index].kind == 4u) {
            const auto& e0 = expr[ins.src[0].index];
            const auto& e1 = expr[ins.src[1].index];
            if (e1.b.mod == 0xFu && e1.b.reg == e0.b.reg) {
                CombHalf half{};
                half.used = 1u;
                half.op = 0x05u; // LRP: A*C + B*(1-C)
                half.dst = dst_reg;
                half.sat = ins.dst.sat ? 1u : 0u;
                half.src[0] = e0.a;
                half.src[1] = e1.a;
                half.src[2] = e0.b;
                if (want_rgb) ci.rgb = half;
                if (want_a)   ci.alpha = half;
                if (!coissue) ++sh.comb.count;
                continue;
            }
        }

        uint8_t comb_op = 0u;
        uint32_t nsrc = 0u;
        CombSrc s[3]{};
        switch (ins.op) {
            case Op::kMov: comb_op = 0x02u; nsrc = 1u; break;
            case Op::kMul: comb_op = 0x00u; nsrc = 2u; break;
            case Op::kAdd:
                if (ins.src[1].neg && !ins.src[0].neg) {
                    comb_op = 0x03u; nsrc = 2u; // SUB: A - B
                } else {
                    comb_op = 0x06u; nsrc = 2u; // ADD: A + B
                }
                break;
            case Op::kMad: comb_op = 0x04u; nsrc = 3u; break;
            case Op::kDp3: comb_op = 0x08u; nsrc = 2u; break;
            case Op::kDp4: comb_op = 0x10u; nsrc = 2u; break;
            case Op::kSel: comb_op = 0x3Eu; nsrc = 3u; break;
            default: return false;
        }
        for (uint32_t k = 0; k < nsrc; ++k) {
            Src src_k = ins.src[k];
            if (comb_op == 0x03u && k == 1u) src_k.neg = false;
            if (!map_src(src_k, ci, s[k])) return false;
        }
        // Track Mul(a, b) expression for downstream LRP fusion.
        if (ins.op == Op::kMul && ins.dst.file == File::kTemp && ins.dst.index < 8u) {
            expr[ins.dst.index] = ExprTrack{true, 4u, s[0], s[1]};
        }
        CombHalf half{};
        half.used = 1u;
        half.op = comb_op;
        half.dst = dst_reg;
        half.sat = ins.dst.sat ? 1u : 0u;
        if (ins.op == Op::kMul || ins.op == Op::kDp3 || ins.op == Op::kDp4) {
            half.src[0] = s[0]; half.src[2] = s[1];
        } else if (ins.op == Op::kMad) {
            half.src[0] = s[0]; half.src[2] = s[1]; half.src[1] = s[2];
        } else {
            for (uint32_t k = 0; k < nsrc; ++k) half.src[k] = s[k];
        }
        if (want_rgb) ci.rgb = half;
        if (want_a)   ci.alpha = half;
        if (!coissue) ++sh.comb.count;
    }

    sh.comb.tex_mask = sh.fs_tex_mask;
    return sh.comb.count > 0u;
}

uint32_t f2u_sh(float f) {
    uint32_t u = 0;
    __builtin_memcpy(&u, &f, sizeof(u));
    return u;
}

} // namespace

gpu::pipe::Shader* pipe_shader_create(FbDev*, const gpu::shader::Module& ir) {
    auto* sh = new ParheliaShader{};
    if (!sh) return nullptr;
    bool ok = false;
    if (ir.stage == gpu::shader::Stage::kVertex) {
        ok = compile_vs(ir, *sh);
    } else if (ir.stage == gpu::shader::Stage::kFragment) {
        ok = compile_fs(ir, *sh);
    }
    if (!ok) {
        delete sh;
        return nullptr;
    }
    return reinterpret_cast<gpu::pipe::Shader*>(sh);
}

void pipe_shader_destroy(FbDev*, gpu::pipe::Shader* sh) {
    delete reinterpret_cast<ParheliaShader*>(sh);
}

bool pipe_draw_supported(FbDev* self, const gpu::pipe::State& st, const gpu::pipe::Draw& draw) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || !d->engine_ok || !d->warp_ok || d->hung) return false;
    if (!st.vs || !st.fs || !st.color[0].valid()) return false;
    if (draw.prim != abi::PipePrim::kTriangles || draw.instances > 1u) return false;
    if (st.gs || st.tcs || st.tes) return false;
    return true;
}

bool pipe_draw(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Draw& draw) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!pipe_draw_supported(self, st, draw)) return false;
    if (draw.count < 3u) return true;

    const auto* vs = reinterpret_cast<const ParheliaShader*>(st.vs);
    const auto* fs = reinterpret_cast<const ParheliaShader*>(st.fs);

    // 1. Upload compiled WARP vertex shader to kWarpAddrShader (0x080).
    upload_warp_prog(*d, kWarpAddrShader, vs->warp_words, vs->warp_insns * 3u);

    if (!cs_begin(*d)) return false;

    // 2. Load viewport (c[0], c[1]), VS literals (c[2..]), and CB0 (c[16..]) via 0x41 blockload.
    const float vp_scale[4] = {
        st.vp.w * 0.5f,
        st.vp.h * 0.5f,
        (st.vp.zfar - st.vp.znear) * 0.5f,
        1.0f,
    };
    const float vp_off[4] = {
        st.vp.x + st.vp.w * 0.5f,
        st.vp.y + st.vp.h * 0.5f,
        (st.vp.zfar + st.vp.znear) * 0.5f,
        0.0f,
    };
    uint32_t vp_words[8];
    for (uint32_t i = 0; i < 4u; ++i) {
        vp_words[i] = f2u_sh(vp_scale[i]);
        vp_words[4u + i] = f2u_sh(vp_off[i]);
    }

    const Rw loader_setup[6] = {
        {kRStream0,   0u},
        {kRStride0,   4u},
        {kRPrimWord,  0x0002305Cu},
        {kRDescIndex, 0u},
        {kRDesc,      0x83C00000u},
        {kRDesc,      0u},
    };
    if (!cs_reglist(*d, loader_setup, 6u)) return false;
    const Rw bind_loader[1] = {{kRWarpEntry, kWarpAddrConstLoader}};
    if (!cs_bindpacket(*d, kWarpModeLoader, bind_loader, 1u, false)) return false;
    if (!cs_blockload(*d, 0u, vp_words, 2u)) return false;
    if (vs->literal_count > 0u) {
        if (!cs_blockload(*d, 2u, &vs->literals[0][0], vs->literal_count)) return false;
    }
    if (vs->max_cb0_vec4 > 0u && st.cb[0][0].cpu && st.cb[0][0].bytes >= vs->max_cb0_vec4 * 16u) {
        if (!cs_blockload(*d, kConstBase, reinterpret_cast<const uint32_t*>(st.cb[0][0].cpu),
                          vs->max_cb0_vec4)) {
            return false;
        }
    }
    const Rw end_loader[1] = {{kRPipeCtl, 0x0200200Cu}};
    if (!cs_bindpacket(*d, kWarpModeLoader, end_loader, 1u, false)) return false;

    // 3. Emit complete 3D state (blend, stencil, alpha, fog, scissor, surfaces, texture units).
    uint32_t units = 0u;
    for (uint32_t u = 0; u < 4u; ++u) {
        if (fs->fs_tex_mask & (1u << u)) units = u + 1u;
    }
    const bool faa = (st.color[0].samples > 1u);
    if (!emit_3d_state(*d, st, units, faa)) return false;

    const uint32_t n_in = vs->vs_in_count > 0u ? vs->vs_in_count : 1u;
    const uint32_t dw_per_vtx = n_in * 4u; // vec4 per VS input attribute

    Rw desc[18];
    size_t nd = 0;
    uint32_t attr_present = 1u;
    for (uint32_t i = 0; i < n_in && i < 16u; ++i) {
        const uint32_t kind = vs->vs_in_vreg[i] & 0xFu;
        const bool last = (i + 1u == n_in);
        desc[nd++] = {kRDesc, (last ? 0x80000000u : 0u) | 0x23C00000u | (kind << 16) | ((i * 4u) << 4)};
        if (kind == 5u) attr_present |= 0x2u;
        else if (kind == 6u) attr_present |= 0x4u;
        else if (kind >= 7u && kind <= 10u) attr_present |= (0x100u << (kind - 7u));
    }
    desc[nd++] = {kRDesc, 0u};

    const Rw vtx_rw[6] = {
        {kRAttrPresent, attr_present},
        {kRAttrMap0,    0x00287210u},
        {kRAttrMap1,    0x00006543u},
        {kRVtxCapHi,    0u},
        {kRVtxCap,      0x321000u / (dw_per_vtx * 4u)},
        {kRDescIndex,   0u},
    };
    if (!cs_reglist(*d, vtx_rw, 6u) || !cs_reglist(*d, desc, nd)) return false;

    const Rw bind_vs[3] = {
        {kRWarpEntry,  kWarpAddrShader},
        {kRWarpEntry2, kWarpAddrShader},
        {kRWarpPage,   2u},
    };
    if (!cs_bindpacket(*d, kWarpModeTri, bind_vs, 3u, true)) return false;

    // Emit pipe-merge slot 0 if textured, then resolve live FS UBO constants into CombProgram.
    if (units > 0u) {
        const Rw merge0[8] = {
            {kRCombRgb,    0x00004000u},
            {kRCombAlpha,  0x00004000u},
            {kRCombRgb1,   0x00000C00u},
            {kRCombAlpha1, 0x00000C00u},
            {0x1278u, 0u}, {0x127Cu, 0u}, {0x1280u, 0u}, {0x1284u, 0u},
        };
        if (!cs_reglist(*d, merge0, 8u)) return false;
    }
    CombProgram resolved = fs->comb;
    const auto& fs_cb0 = st.cb[1][0];
    if (fs_cb0.cpu && fs_cb0.bytes >= 16u) {
        for (uint32_t i = 0; i < resolved.count && i < kCombQuantum; ++i) {
            for (uint32_t slot = 0; slot < 2u; ++slot) {
                if (resolved.inst[i].has_const[slot] && resolved.inst[i].const_is_cb[slot]) {
                    const uint32_t off = uint32_t(resolved.inst[i].const_cb_idx[slot]) * 16u;
                    if (off + 16u <= fs_cb0.bytes) {
                        __builtin_memcpy(resolved.inst[i].constant[slot], fs_cb0.cpu + off, 16u);
                    }
                }
            }
        }
    }
    const uint32_t first_slot = (units > 0u) ? 1u : 0u;
    if (!emit_comb_program(*d, resolved, first_slot)) return false;

    // 4. Pack vertices (handling indexed & non-indexed, avoiding 9-vertex erratum).
    const Rw draw_arm[3] = {
        {kRPrimWord, 0x00063002u},
        {kRStream0,  3u},
        {kRStride0,  4u},
    };
    if (!cs_reglist(*d, draw_arm, 3u)) return false;

    const auto* vram_bytes = reinterpret_cast<const uint8_t*>(const_cast<const uint32_t*>(d->base.pixels));
    const uint32_t max_verts_buf = (kVtxBytes / 4u) / dw_per_vtx;
    uint32_t v = 0;
    while (v + 3u <= draw.count) {
        uint32_t chunk = draw.count - v;
        chunk -= chunk % 3u;
        if (chunk > 24u) chunk = 24u;
        if (chunk == 9u) chunk = 6u;
        if (d->vtx_len + chunk * dw_per_vtx > max_verts_buf * dw_per_vtx) {
            if (!cs_submit(*d, true) || !cs_begin(*d)) return false;
        }
        const uint32_t vstart_dw = d->vtx_len;
        uint32_t* out = d->vtx_cpu + vstart_dw;
        for (uint32_t i = 0; i < chunk; ++i) {
            uint32_t idx = draw.first + v + i;
            if (draw.indexed && st.ib.index_bytes && vram_bytes) {
                const uint64_t ib_off = st.ib.mem.vram + uint64_t(draw.first + v + i) * st.ib.index_bytes;
                if (ib_off + st.ib.index_bytes <= d->base.vram_bytes) {
                    if (st.ib.index_bytes == 2u) {
                        uint16_t u16 = 0;
                        __builtin_memcpy(&u16, vram_bytes + ib_off, 2u);
                        idx = static_cast<uint32_t>(static_cast<int32_t>(u16) + draw.base_vertex);
                    } else if (st.ib.index_bytes == 4u) {
                        uint32_t u32 = 0;
                        __builtin_memcpy(&u32, vram_bytes + ib_off, 4u);
                        idx = static_cast<uint32_t>(static_cast<int32_t>(u32) + draw.base_vertex);
                    }
                }
            }
            for (uint32_t a = 0; a < n_in; ++a) {
                uint32_t vec[4] = {0u, 0u, 0u, 0x3F800000u};
                if (a < st.nattrib && vram_bytes) {
                    const auto& at = st.attrib[a];
                    const auto& vb = st.vb[at.slot];
                    const uint64_t off = vb.mem.vram + uint64_t(idx) * vb.stride + at.offset;
                    const uint32_t ncomp = (at.fmt == gpu::pipe::PipeFmt::kR32G32B32A32Float) ? 4u
                                         : (at.fmt == gpu::pipe::PipeFmt::kR32G32B32Float) ? 3u
                                         : (at.fmt == gpu::pipe::PipeFmt::kR32G32Float) ? 2u : 1u;
                    if (off + ncomp * 4u <= d->base.vram_bytes) {
                        __builtin_memcpy(vec, vram_bytes + off, ncomp * 4u);
                    }
                }
                for (uint32_t c = 0; c < 4u; ++c) *out++ = abi::cpu_to_le32(vec[c]);
            }
        }
        d->vtx_len += chunk * dw_per_vtx;
        const uint32_t bus_start = d->vtx_bus + vstart_dw * 4u;
        const uint32_t bus_end   = d->vtx_bus + d->vtx_len * 4u;
        if (!cs_draw_vtx(*d, dw_per_vtx, bus_start, bus_end)) return false;
        v += chunk;
    }

    if (faa) {
        const uint32_t color_cpp = (st.color[0].fmt == gpu::pipe::PipeFmt::kB5G6R5Unorm) ? 2u : 4u;
        const uint32_t color_fmt = (color_cpp == 2u) ? kFmtRgb565 : kFmtArgb8888;
        if (!emit_faa_resolve(*d, static_cast<uint32_t>(st.color[0].mem.vram),
                              st.color[0].pitch / color_cpp, color_fmt)) {
            return false;
        }
    }

    return cs_submit(*d, false);
}

} // namespace fb::parhelia
