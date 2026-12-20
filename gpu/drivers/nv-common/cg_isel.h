// Shared NVIDIA code-generator IR lowering scaffolding (operands, texture read masks, local arrays, CFG reconvergence)
// Shared by SM20 (Fermi) and G80 (Tesla) shader code generators.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include "drivers/nv-common/cg_lir.h"

namespace fb::nv_cg {

enum VKind : uint8_t { kVReg, kZero, kImm, kCb };

// Instruction operand: virtual register (tuple component), zero, 32-bit immediate or c[bank][byte offset]
struct Val {
    uint8_t k = kZero;
    uint8_t sub = 0;
    uint8_t bank = 0;
    bool neg = false, abs = false; // pending float modifiers
    uint32_t v = 0;
};

inline Val vr(uint32_t v, uint8_t sub = 0) {
    Val x;
    x.k = kVReg, x.v = v, x.sub = sub;
    return x;
}
inline Val imm(uint32_t bits) {
    Val x;
    x.k = bits ? kImm : kZero, x.v = bits;
    return x;
}
inline Val cbv(uint8_t bank, uint32_t off) {
    Val x;
    x.k = kCb, x.bank = bank, x.v = off;
    return x;
}
inline constexpr Val kZ{};

inline constexpr uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }

inline void swap_comm(Val& a, Val& b) {
    if (a.k != kVReg && b.k == kVReg) {
        const Val t = a;
        a = b, b = t;
    }
}

struct TexInfoBase {
    uint8_t nc;
    bool array, cube, shadow;
};

inline TexInfoBase tex_info_common(gpu::shader::TexTarget t) {
    using gpu::shader::TexTarget;
    switch (t) {
    case TexTarget::k1D: case TexTarget::kBuffer: return {1, false, false, false};
    case TexTarget::k2D: case TexTarget::k2DMS:
    case TexTarget::kRect: return {2, false, false, false};
    case TexTarget::k3D: return {3, false, false, false};
    case TexTarget::kCube: return {3, false, true, false};
    case TexTarget::k1DArray: return {1, true, false, false};
    case TexTarget::k2DArray: case TexTarget::k2DMSArray: return {2, true, false, false};
    case TexTarget::kCubeArray: return {3, true, true, false};
    case TexTarget::kShadow1D: return {1, false, false, true};
    case TexTarget::kShadow2D: return {2, false, false, true};
    case TexTarget::kShadowCube: return {3, false, true, true};
    case TexTarget::kShadow2DArray: return {2, true, false, true};
    case TexTarget::kShadow1DArray: return {1, true, false, true};
    case TexTarget::kShadowRect: return {2, false, false, true};
    case TexTarget::kShadowCubeArray: return {3, true, true, true};
    }
    return {2, false, false, false};
}

// Components of source s read by an instruction, before swizzling
inline uint8_t logical_read(const gpu::shader::Inst& in, int s) {
    using namespace gpu::shader;
    const uint8_t n = op_info(in.op).srcs;
    if (s >= n || in.src[s].file == File::kNone) return 0;
    switch (in.op) {
    case Op::kIf:
    case Op::kKill: return 1;
    case Op::kDp2: return 0x3;
    case Op::kDp3: return 0x7;
    case Op::kDp4: return 0xf;
    case Op::kLdG: case Op::kLdS: case Op::kAtomG: case Op::kAtomS: return 1;
    case Op::kStG: case Op::kStS: return s == 0 ? 1 : in.dst.mask;
    case Op::kLdImg: case Op::kStImg: case Op::kAtomImg: {
        if (s == 0) {
            const TexInfoBase t = tex_info_common(in.target);
            return static_cast<uint8_t>((1u << (t.nc + t.array)) - 1);
        }
        return in.op == Op::kStImg ? 0xf : 1;
    }
    default: break;
    }
    if (op_info(in.op).cls != OpClass::kTex) return in.dst.mask;
    const TexInfoBase t = tex_info_common(in.target);
    const unsigned crd = t.nc + t.array;
    switch (in.op) {
    case Op::kTxs: return 1;
    case Op::kTxf: return s == 0 ? static_cast<uint8_t>((1u << crd) - 1) : 1;
    case Op::kTxd: return static_cast<uint8_t>((1u << (s == 0 ? crd + t.shadow : t.nc)) - 1);
    case Op::kTxb:
    case Op::kTxl:
        if (s == 1) return 1;
        [[fallthrough]];
    default: return static_cast<uint8_t>(((1u << (crd + t.shadow)) - 1) | (in.op == Op::kTxp ? 8 : 0));
    }
}

inline uint8_t phys_read(const gpu::shader::Inst& in, int s) {
    const uint8_t l = logical_read(in, s);
    uint8_t m = 0;
    for (uint8_t c = 0; c < 4; ++c)
        if (l & (1u << c)) m |= static_cast<uint8_t>(1u << gpu::shader::swz_comp(in.src[s].swizzle, c));
    return m;
}

inline uint8_t popcount4(uint8_t m) { return static_cast<uint8_t>((m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1) + ((m >> 3) & 1)); }

// Applies pending float abs/neg modifiers: folds constants, otherwise loads c[] via `load_cb` and emits
// sign-bit logic via `emit_bitop(x, abs, neg, mask)`.
template <class LoadCb, class EmitBitOp>
inline Val apply_fmods(Val x, LoadCb&& load_cb, EmitBitOp&& emit_bitop) {
    if (!x.neg && !x.abs) return x;
    if (x.k == kZero || x.k == kImm) {
        uint32_t b = x.v;
        if (x.abs) b &= 0x7fffffffu;
        if (x.neg) b ^= 0x80000000u;
        return imm(b);
    }
    const bool n = x.neg, a = x.abs;
    x.neg = x.abs = false;
    if (x.k == kCb) x = load_cb(x);
    return emit_bitop(x, a, n, a && !n ? 0x7fffffffu : 0x80000000u);
}

// Tracks IR temp arrays promoted to local memory l[] (relative indexing) and aliasing checks.
struct LocalArrays {
    Vec<int32_t> tarr;    // IR temp -> local array index or -1
    Vec<uint32_t> abase;  // local array byte base (per Module::arrays entry, kNoV if in registers)
    Vec<uint8_t> acomp;   // per array: components used
    Vec<uint8_t> ashift;  // per array: log2 of element stride in l[]

    bool in_local(uint32_t t) const { return tarr[t] >= 0; }

    uint32_t local_off(const gpu::shader::Module& m, uint32_t index, uint8_t c, bool rel) const {
        const int32_t ai = tarr[index];
        const gpu::shader::TempArray& a = m.arrays[static_cast<uint32_t>(ai)];
        return abase[static_cast<uint32_t>(ai)] + (rel ? 0 : (index - a.first) << ashift[static_cast<uint32_t>(ai)]) + c * 4u;
    }

    bool aliases(const gpu::shader::Inst& in) const {
        using gpu::shader::File;
        using gpu::shader::kNoRel;
        const auto& d = in.dst;
        if (d.file != File::kTemp && d.file != File::kOutput) return false;
        for (const auto& s : in.src) {
            if (d.file == File::kTemp && s.rel != kNoRel &&
                (s.rel == d.index || (in_local(s.rel) && in_local(d.index) && tarr[s.rel] == tarr[d.index])))
                return true;
            if (s.file != d.file) continue;
            if (d.file == File::kOutput) {
                if (s.index == d.index) return true;
            } else if (s.index == d.index || (in_local(s.index) && in_local(d.index) && tarr[s.index] == tarr[d.index])) {
                return true;
            }
        }
        return false;
    }

    // Promotes arrays accessed with a relative index to l[]; elements take 4, 8 or 16 bytes (Mesa array packing).
    const char* analyze(const gpu::shader::Module& m, uint32_t& local_bytes, uint32_t max_local_bytes = 0) {
        using gpu::shader::File;
        using gpu::shader::kNoRel;
        if (!tarr.resize(m.temps) || !abase.resize(m.arrays.size()) || !acomp.resize(m.arrays.size()) ||
            !ashift.resize(m.arrays.size()))
            return "out of memory";
        for (int32_t& a : tarr) a = -1;
        for (uint32_t& b : abase) b = kNoV;
        for (uint8_t& c : acomp) c = 0;

        auto touch = [&](uint32_t index, uint8_t comps) {
            for (uint32_t a = 0; a < m.arrays.size(); ++a)
                if (index >= m.arrays[a].first && index - m.arrays[a].first < m.arrays[a].len) acomp[a] |= comps;
        };
        for (const gpu::shader::Inst& in : m.code) {
            if (in.dst.file == File::kTemp) touch(in.dst.index, in.dst.mask);
            for (int s = 0; s < 3; ++s)
                if (in.src[s].file == File::kTemp) touch(in.src[s].index, phys_read(in, s));
        }
        auto mark = [&](uint32_t index) {
            for (uint32_t a = 0; a < m.arrays.size(); ++a)
                if (index >= m.arrays[a].first && index - m.arrays[a].first < m.arrays[a].len && abase[a] == kNoV) {
                    ashift[a] = static_cast<uint8_t>(acomp[a] < 2 ? 2 : acomp[a] < 4 ? 3 : 4);
                    abase[a] = local_bytes;
                    local_bytes += m.arrays[a].len << ashift[a];
                }
        };
        for (const gpu::shader::Inst& in : m.code) {
            if (in.dst.file == File::kTemp && in.dst.rel != kNoRel) mark(in.dst.index);
            for (const auto& s : in.src)
                if (s.file == File::kTemp && s.rel != kNoRel) mark(s.index);
        }
        if (max_local_bytes && local_bytes > max_local_bytes) return "temp arrays exceed the 64 KiB l[] window";
        for (uint32_t a = 0; a < m.arrays.size(); ++a)
            if (abase[a] != kNoV)
                for (uint32_t t = m.arrays[a].first; t < m.arrays[a].first + m.arrays[a].len; ++t)
                    tarr[t] = static_cast<int32_t>(a);
        return nullptr;
    }
};

struct CfOpen {
    size_t at, els;
    uint32_t depth;
};

// Control-flow reconvergence analysis (SSY on SM20, joinat/join on G80) and optional loop continue tracking (PCNT).
// Reconverges only where both arms reach the merge point (nv50_ir_from_nir visit(nir_if)), depth <= 6.
inline const char* analyze_cf_reconverge(const gpu::shader::Module& m, Vec<uint8_t>& reconv, Vec<uint8_t>* pcnt = nullptr) {
    using gpu::shader::Op;
    Vec<CfOpen> st;
    auto terminated = [&](size_t from, size_t to) { // (from, to) exclusive
        for (size_t i = to; i-- > from + 1;) {
            if (m.code[i].op == Op::kNop) continue;
            const Op o = m.code[i].op;
            return o == Op::kBreak || o == Op::kCont || o == Op::kRet;
        }
        return false;
    };
    uint32_t if_depth = 0;
    for (size_t i = 0; i < m.code.size(); ++i) {
        switch (m.code[i].op) {
        case Op::kIf: st.push({i, 0, ++if_depth}); break;
        case Op::kLoop: st.push({i, 0, 0}); break;
        case Op::kElse: st.back().els = i; break;
        case Op::kEndIf: {
            const CfOpen o = st.back();
            st.pop(), --if_depth;
            const size_t then_end = o.els ? o.els : i;
            reconv[o.at] = !terminated(o.at, then_end) && !(o.els && terminated(o.els, i)) && o.depth <= 6;
            break;
        }
        case Op::kEndLoop: st.pop(); break;
        case Op::kCont:
            if (pcnt)
                for (size_t k = st.size(); k-- > 0;)
                    if (m.code[st[k].at].op == Op::kLoop) {
                        (*pcnt)[st[k].at] = 1;
                        break;
                    }
            break;
        default: break;
        }
    }
    return st.failed() ? "out of memory" : nullptr;
}

} // namespace fb::nv_cg
