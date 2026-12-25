// PowerVR SGX535 Pipe Backend: HW T&L and Software-Clipped Geometry Submission
// Completely bus- and display-agnostic (shared across Intel Poulsbo, ARM, and MIPS SGX boards).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-sgx/pipe.h"
#include "core/shader/fmath.h"
#include "core/util/sw_pipe.h"

namespace pvr::sgx {
namespace {

namespace P = gpu::pipe;
namespace S = gpu::shader;

// Clip polygon in homogeneous clip space against one plane `dot(clip, plane) >= 0`.
struct ClipVert {
    float pos[4];       // clip-space x, y, z, w
    float attr[5][4];   // up to 5 vec4 attributes (color + up to 4 texcoords)
};

uint32_t clip_poly_plane(const ClipVert* in, uint32_t nin, ClipVert* out,
                         uint32_t plane, uint32_t nattr, bool half_z, const float clip_xy[4]) {
    if (nin == 0u) return 0u;
    auto dist = [plane, half_z, clip_xy](const ClipVert& v) -> float {
        switch (plane) {
            case 0u: return v.pos[0] - clip_xy[0] * v.pos[3];           // x >= min_nx * w
            case 1u: return clip_xy[1] * v.pos[3] - v.pos[0];           // x <= max_nx * w
            case 2u: return v.pos[1] - clip_xy[2] * v.pos[3];           // y >= min_ny * w
            case 3u: return clip_xy[3] * v.pos[3] - v.pos[1];           // y <= max_ny * w
            case 4u: return half_z ? v.pos[2] : (v.pos[2] + v.pos[3]);  // z >= 0 or -w
            default: return v.pos[3] - v.pos[2];                        // z <=  w
        }
    };

    uint32_t nout = 0u;
    ClipVert prev = in[nin - 1u];
    float dprev = dist(prev);
    for (uint32_t i = 0; i < nin; ++i) {
        const ClipVert& cur = in[i];
        const float dcur = dist(cur);
        const bool prev_in = dprev >= 0.0f;
        const bool cur_in  = dcur >= 0.0f;
        if (prev_in != cur_in) {
            const float denom = dprev - dcur;
            const float t = (denom != 0.0f) ? (dprev / denom) : 0.0f;
            ClipVert mid{};
            for (uint32_t k = 0; k < 4u; ++k) {
                mid.pos[k] = prev.pos[k] + t * (cur.pos[k] - prev.pos[k]);
            }
            for (uint32_t a = 0; a < nattr; ++a) {
                for (uint32_t k = 0; k < 4u; ++k) {
                    mid.attr[a][k] = prev.attr[a][k] + t * (cur.attr[a][k] - prev.attr[a][k]);
                }
            }
            if (nout < 12u) out[nout++] = mid;
        }
        if (cur_in && nout < 12u) {
            out[nout++] = cur;
        }
        prev = cur;
        dprev = dcur;
    }
    return nout;
}

inline bool supported_fast_attrib(abi::PipeFmt f) {
    return f == abi::PipeFmt::kR32G32Float || f == abi::PipeFmt::kR32G32B32Float ||
           f == abi::PipeFmt::kR32G32B32A32Float || f == abi::PipeFmt::kR8G8B8A8Unorm ||
           f == abi::PipeFmt::kB8G8R8A8Unorm;
}

inline void read_fast_attrib(const uint8_t* ptr, abi::PipeFmt f, float out[4]) {
    switch (f) {
        case abi::PipeFmt::kR32G32Float: {
            const auto* p = reinterpret_cast<const float*>(ptr);
            out[0] = p[0]; out[1] = p[1]; out[2] = 0.0f; out[3] = 1.0f;
            return;
        }
        case abi::PipeFmt::kR32G32B32Float: {
            const auto* p = reinterpret_cast<const float*>(ptr);
            out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = 1.0f;
            return;
        }
        case abi::PipeFmt::kR32G32B32A32Float: {
            const auto* p = reinterpret_cast<const float*>(ptr);
            out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = p[3];
            return;
        }
        case abi::PipeFmt::kR8G8B8A8Unorm:
            out[0] = ptr[0] * (1.0f / 255.0f);
            out[1] = ptr[1] * (1.0f / 255.0f);
            out[2] = ptr[2] * (1.0f / 255.0f);
            out[3] = ptr[3] * (1.0f / 255.0f);
            return;
        case abi::PipeFmt::kB8G8R8A8Unorm:
            out[0] = ptr[2] * (1.0f / 255.0f);
            out[1] = ptr[1] * (1.0f / 255.0f);
            out[2] = ptr[0] * (1.0f / 255.0f);
            out[3] = ptr[3] * (1.0f / 255.0f);
            return;
        default:
            out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
            return;
    }
}

} // namespace

bool Pipe::try_append_hwtcl_draw(const P::State& st, const P::Draw& draw,
                                 const CompiledFrag& cf, FrameDrawDesc& out_dd, uint32_t& out_idx_count) {
    namespace S = gpu::shader;
    out_idx_count = 0u;

    if (!st.vs_ir || !st.fs_ir || st.vs_ir->code.empty()) return false;
    // Unpacked F32 generic varyings in BASECOL require PRETRANSFORM=1 so MTE doesn't clamp/pack BASECOL.
    if (cf.color_unpacked_f32) return false;
    if (draw.prim < abi::PipePrim::kTriangles || draw.prim > abi::PipePrim::kPolygon) return false;
    if (draw.count < 3u || draw.instances > 1u) return false;
    if (st.rs.clip_mask != 0u || st.edge.on) return false;
    if ((st.rs.flags & (abi::kPipeRsOffsetFill | abi::kPipeRsDepthClamp | abi::kPipeRsClipHalfZ)) != 0u) return false;

    const bool flatshade = (st.rs.flags & abi::kPipeRsFlatShade) != 0u;
    const bool flat_first = (st.rs.flags & abi::kPipeRsFlatFirst) != 0u;

    // Check scissor: SGX535 MTE guardband does not clip X/Y to sub-rect viewports, so only
    // full-surface scissor is safe for HW T&L; sub-rect scissors use exact CPU clipping.
    const auto& c = st.color[0];
    if (st.scissor_en) {
        const bool full_sc = (st.scissor.x == 0u && st.scissor.y == 0u &&
                              st.scissor.w == c.width && st.scissor.h == c.height);
        if (!full_sc) return false;
    }

    // Front+Back cull discards all triangles cleanly.
    if (st.rs.cull == abi::PipeCull::kFrontAndBack) {
        out_idx_count = 0u;
        return true;
    }

    // 1. Lookup or compile USSE vertex shader in persistent vs_cache_.
    const auto& vs = *st.vs_ir;
    const uint32_t ir_sz = static_cast<uint32_t>(vs.code.size());
    uint32_t ir_sig = 2166136261u ^ ir_sz;
    for (uint32_t i = 0; i < ir_sz; ++i) {
        const auto& ins = vs.code[i];
        uint32_t w = static_cast<uint32_t>(ins.op)
                   | (static_cast<uint32_t>(ins.dst.file) << 8)
                   | (static_cast<uint32_t>(ins.dst.index & 0xFFu) << 12)
                   | (static_cast<uint32_t>(ins.dst.mask) << 20)
                   | (static_cast<uint32_t>(ins.src[0].file) << 24)
                   | (static_cast<uint32_t>(ins.src[0].index & 0xFu) << 28);
        ir_sig = (ir_sig ^ w) * 16777619u;
    }

    // Fast-path check: recognize simple MVP * pos + passthrough color/texcoords (with identity texture matrices)
    // to emit an ultra-compact ~46-instruction, 12-temp USSE vertex shader (4x-5x faster SGX535 TA!).
    auto is_identity_mat4 = [&](uint16_t cb_slot, uint16_t vec4_off) -> bool {
        if (cb_slot >= P::kMaxCbufs || !st.cb[0][cb_slot].cpu ||
            st.cb[0][cb_slot].bytes < (static_cast<uint32_t>(vec4_off) + 4u) * 16u) {
            return false;
        }
        const float* tm = reinterpret_cast<const float*>(st.cb[0][cb_slot].cpu) + static_cast<size_t>(vec4_off) * 4u;
        return tm[0] == 1.0f && tm[5] == 1.0f && tm[10] == 1.0f && tm[15] == 1.0f &&
               tm[1] == 0.0f && tm[2] == 0.0f && tm[3] == 0.0f && tm[4] == 0.0f &&
               tm[6] == 0.0f && tm[7] == 0.0f && tm[8] == 0.0f && tm[9] == 0.0f &&
               tm[11] == 0.0f && tm[12] == 0.0f && tm[13] == 0.0f && tm[14] == 0.0f;
    };
    const FastVsDesc* fvd = nullptr;
    for (uint32_t i = 0u; i < fast_vs_count_; ++i) {
        if (fast_vs_cache_[i].vs_ir == st.vs_ir && fast_vs_cache_[i].ir_code_size == ir_sz &&
            fast_vs_cache_[i].ir_sig == ir_sig) {
            fvd = &fast_vs_cache_[i];
            break;
        }
    }
    if (!fvd && vs.stage == S::Stage::kVertex && vs.images.empty() && vs.sbufs.empty() &&
        vs.temps <= 16u && vs.outputs.size() <= 8u) {
        FastVsDesc d{};
        d.vs_ir = st.vs_ir; d.ir_code_size = ir_sz; d.ir_sig = ir_sig;
        uint8_t temp_in[16]; uint8_t temp_stage[16]{}; uint16_t temp_cb[16]{}; uint16_t temp_mv[16]{};
        uint8_t temp_pin[16]{}; bool temp_sat[16]{};
        for (uint32_t i = 0; i < 16u; ++i) temp_in[i] = 0xFFu;
        uint8_t out_in[8]; bool out_sat[8]{}; bool out_has_mat[8]{}; uint16_t out_mat_cb[8]{}; uint16_t out_mat_vec4[8]{};
        for (uint32_t i = 0; i < 8u; ++i) out_in[i] = 0xFFu;
        auto is_rep_swz = [](uint8_t swz, uint8_t ch) -> bool {
            return S::swz_comp(swz, 0) == ch && S::swz_comp(swz, 1) == ch &&
                   S::swz_comp(swz, 2) == ch && S::swz_comp(swz, 3) == ch;
        };
        auto resolve_in = [&](const S::Src& s) -> uint8_t {
            if (s.neg || s.abs || s.rel != S::kNoRel) return 0xFFu;
            if (s.file == S::File::kInput && s.index < vs.inputs.size()) return static_cast<uint8_t>(s.index);
            if (s.file == S::File::kTemp && s.index < 16u) return temp_in[s.index];
            return 0xFFu;
        };
        bool ok = true, got_pos = false;
        for (size_t i = 0; i < vs.code.size() && ok; ++i) {
            const auto& ins = vs.code[i];
            if (ins.op == S::Op::kNop || ins.op == S::Op::kRet) continue;
            if (ins.dst.rel != S::kNoRel || ins.dst.mask != 0xFu) { ok = false; break; }
            if (ins.op == S::Op::kMul && ins.dst.file == S::File::kTemp && ins.dst.index < 16u && !ins.dst.sat) {
                const S::Src& cs = (ins.src[0].file == S::File::kConst) ? ins.src[0] : ins.src[1];
                const S::Src& ps = (ins.src[0].file == S::File::kConst) ? ins.src[1] : ins.src[0];
                const uint8_t pin = resolve_in(ps);
                if (cs.file == S::File::kConst && !cs.neg && !cs.abs && cs.rel == S::kNoRel &&
                    cs.swizzle == S::swz(0, 1, 2, 3) && pin != 0xFFu && is_rep_swz(ps.swizzle, 0u)) {
                    const uint32_t ti = ins.dst.index;
                    temp_stage[ti] = 1u; temp_cb[ti] = cs.buf; temp_mv[ti] = static_cast<uint16_t>(cs.index);
                    temp_pin[ti] = pin; temp_in[ti] = 0xFFu;
                    continue;
                }
                ok = false; break;
            }
            if (ins.op == S::Op::kMad && !ins.dst.sat) {
                const S::Src& cs = (ins.src[0].file == S::File::kConst) ? ins.src[0] : ins.src[1];
                const S::Src& ps = (ins.src[0].file == S::File::kConst) ? ins.src[1] : ins.src[0];
                const S::Src& ac = ins.src[2];
                const uint8_t pin = resolve_in(ps);
                if (cs.file == S::File::kConst && !cs.neg && !cs.abs && cs.rel == S::kNoRel &&
                    cs.swizzle == S::swz(0, 1, 2, 3) && pin != 0xFFu &&
                    ac.file == S::File::kTemp && ac.index < 16u && !ac.neg && !ac.abs &&
                    ac.swizzle == S::swz(0, 1, 2, 3)) {
                    const uint32_t ai = ac.index;
                    const uint8_t stg = temp_stage[ai];
                    if (stg >= 1u && stg <= 3u && cs.buf == temp_cb[ai] &&
                        cs.index == static_cast<uint32_t>(temp_mv[ai]) + stg &&
                        pin == temp_pin[ai] && is_rep_swz(ps.swizzle, stg)) {
                        if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                            const uint32_t ti = ins.dst.index;
                            temp_stage[ti] = static_cast<uint8_t>(stg + 1u);
                            temp_cb[ti] = temp_cb[ai]; temp_mv[ti] = temp_mv[ai];
                            temp_pin[ti] = pin; temp_in[ti] = 0xFFu;
                            continue;
                        }
                        if (stg == 3u && ins.dst.file == S::File::kOutput && ins.dst.index < vs.outputs.size()) {
                            const uint32_t oi = ins.dst.index;
                            if (vs.outputs[oi].sem == S::Sem::kPosition) {
                                d.mvp_cb = temp_cb[ai]; d.mvp_vec4 = temp_mv[ai];
                                d.pos_loc = vs.inputs[pin].index; got_pos = true;
                                continue;
                            }
                            if (oi < 8u) {
                                out_in[oi] = vs.inputs[pin].index; out_has_mat[oi] = true;
                                out_mat_cb[oi] = temp_cb[ai]; out_mat_vec4[oi] = temp_mv[ai];
                                continue;
                            }
                        }
                    }
                }
                ok = false; break;
            }
            if (ins.op == S::Op::kMov) {
                const S::Src& s = ins.src[0];
                if (!s.neg && !s.abs && s.rel == S::kNoRel && s.swizzle == S::swz(0, 1, 2, 3)) {
                    if (ins.dst.file == S::File::kOutput && ins.dst.index < vs.outputs.size()) {
                        const uint32_t oi = ins.dst.index;
                        if (s.file == S::File::kTemp && s.index < 16u && temp_stage[s.index] == 4u) {
                            if (vs.outputs[oi].sem == S::Sem::kPosition) {
                                d.mvp_cb = temp_cb[s.index]; d.mvp_vec4 = temp_mv[s.index];
                                d.pos_loc = vs.inputs[temp_pin[s.index]].index; got_pos = true;
                                continue;
                            }
                            if (oi < 8u) {
                                out_in[oi] = vs.inputs[temp_pin[s.index]].index; out_has_mat[oi] = true;
                                out_mat_cb[oi] = temp_cb[s.index]; out_mat_vec4[oi] = temp_mv[s.index];
                                continue;
                            }
                        }
                        const uint8_t in_i = resolve_in(s);
                        if (in_i != 0xFFu && oi < 8u) {
                            out_in[oi] = vs.inputs[in_i].index;
                            out_sat[oi] = ins.dst.sat || (s.file == S::File::kTemp && temp_sat[s.index]);
                            continue;
                        }
                    } else if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                        const uint8_t in_i = resolve_in(s);
                        if (in_i != 0xFFu) {
                            temp_in[ins.dst.index] = in_i; temp_stage[ins.dst.index] = 0u;
                            temp_sat[ins.dst.index] = ins.dst.sat || (s.file == S::File::kTemp && temp_sat[s.index]);
                            continue;
                        }
                    }
                }
                ok = false; break;
            }
            if (ins.op == S::Op::kMin || ins.op == S::Op::kMax) {
                const uint32_t want_bits = (ins.op == S::Op::kMax) ? 0x00000000u : 0x3F800000u;
                auto is_imm_val = [&](const S::Src& s) -> bool {
                    if (s.file != S::File::kImm || s.neg || s.abs || s.rel != S::kNoRel) return false;
                    for (uint32_t k = 0; k < 4u; ++k) {
                        const size_t idx = static_cast<size_t>(s.index) * 4u + S::swz_comp(s.swizzle, k);
                        if (idx >= vs.imm.size() || vs.imm[idx] != want_bits) return false;
                    }
                    return true;
                };
                const S::Src& vs0 = is_imm_val(ins.src[0]) ? ins.src[1] : ins.src[0];
                const S::Src& vs1 = is_imm_val(ins.src[0]) ? ins.src[0] : ins.src[1];
                const uint8_t in_i = resolve_in(vs0);
                if (is_imm_val(vs1) && in_i != 0xFFu && vs0.swizzle == S::swz(0, 1, 2, 3)) {
                    if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                        temp_in[ins.dst.index] = in_i; temp_sat[ins.dst.index] = true; continue;
                    }
                    if (ins.dst.file == S::File::kOutput && ins.dst.index < 8u) {
                        out_in[ins.dst.index] = vs.inputs[in_i].index; out_sat[ins.dst.index] = true; continue;
                    }
                }
                ok = false; break;
            }
            ok = false; break;
        }
        if (ok && got_pos) {
            d.valid = true;
            for (size_t o = 0; o < vs.outputs.size() && o < 8u; ++o) {
                if (vs.outputs[o].sem == S::Sem::kPosition) continue;
                d.outs[d.nout].sem      = static_cast<uint8_t>(vs.outputs[o].sem);
                d.outs[d.nout].index    = vs.outputs[o].index;
                d.outs[d.nout].in_loc   = out_in[o];
                d.outs[d.nout].sat      = out_sat[o];
                d.outs[d.nout].has_mat  = out_has_mat[o];
                d.outs[d.nout].mat_cb   = out_mat_cb[o];
                d.outs[d.nout].mat_vec4 = out_mat_vec4[o];
                ++d.nout;
            }
        }
        const uint32_t slot = (fast_vs_count_ < kFastVsCacheSize) ? fast_vs_count_++ : (kFastVsCacheSize - 1u);
        fast_vs_cache_[slot] = d;
        fvd = &fast_vs_cache_[slot];
    }

    bool use_fast_mvp = false;
    uint8_t fm_pos_in = 0u, fm_col_in = 0u, fm_tex_in[kMaxFragTexUnits]{};
    bool fm_has_col = false, fm_col_sat = false;
    if (fvd && fvd->valid) {
        auto find_in_idx = [&](uint8_t loc, uint8_t& out_idx) -> bool {
            for (size_t i = 0; i < vs.inputs.size(); ++i) {
                if (vs.inputs[i].index == loc) { out_idx = static_cast<uint8_t>(i); return true; }
            }
            return false;
        };
        bool ok = find_in_idx(fvd->pos_loc, fm_pos_in);
        if (ok && cf.uses_color) {
            if (cf.color_input >= st.fs_ir->inputs.size()) {
                ok = false;
            } else {
                const auto& fi = st.fs_ir->inputs[cf.color_input];
                bool found = false;
                for (uint32_t o = 0u; o < fvd->nout; ++o) {
                    if (fvd->outs[o].sem == static_cast<uint8_t>(fi.sem) && fvd->outs[o].index == fi.index) {
                        if (fvd->outs[o].has_mat && !is_identity_mat4(fvd->outs[o].mat_cb, fvd->outs[o].mat_vec4)) {
                            ok = false;
                        } else if (fvd->outs[o].in_loc != 0xFFu) {
                            fm_has_col = true;
                            fm_col_sat = fvd->outs[o].sat;
                            ok = find_in_idx(fvd->outs[o].in_loc, fm_col_in);
                        }
                        found = true;
                        break;
                    }
                }
                if (!found) ok = false;
            }
        }
        for (uint32_t t = 0u; t < cf.ntex && ok; ++t) {
            if (cf.tex_input[t] >= st.fs_ir->inputs.size()) { ok = false; break; }
            const auto& fi = st.fs_ir->inputs[cf.tex_input[t]];
            bool found = false;
            for (uint32_t o = 0u; o < fvd->nout; ++o) {
                if (fvd->outs[o].sem == static_cast<uint8_t>(fi.sem) && fvd->outs[o].index == fi.index) {
                    if (fvd->outs[o].has_mat && !is_identity_mat4(fvd->outs[o].mat_cb, fvd->outs[o].mat_vec4)) {
                        ok = false;
                    } else if (fvd->outs[o].in_loc == 0xFFu || !find_in_idx(fvd->outs[o].in_loc, fm_tex_in[t])) {
                        ok = false;
                    }
                    found = true;
                    break;
                }
            }
            if (!found) ok = false;
        }
        use_fast_mvp = ok;
    }

    uint32_t fs_sig = (cf.uses_color ? 1u : 0u) | (cf.color_unpacked_f32 ? 2u : 0u) |
                      (use_fast_mvp ? 4u : 0u) | (cf.ntex << 4);
    if (cf.uses_color && cf.color_input < st.fs_ir->inputs.size()) {
        const auto& fi = st.fs_ir->inputs[cf.color_input];
        fs_sig ^= (static_cast<uint32_t>(fi.sem) << 8) | (static_cast<uint32_t>(fi.index) << 16);
    }
    for (uint32_t t = 0u; t < cf.ntex; ++t) {
        if (cf.tex_input[t] < st.fs_ir->inputs.size()) {
            const auto& fi = st.fs_ir->inputs[cf.tex_input[t]];
            fs_sig = (fs_sig * 16777619u) ^ (static_cast<uint32_t>(fi.sem) | (static_cast<uint32_t>(fi.index) << 8));
        }
    }

    const VertCacheEntry* vce = nullptr;
    for (uint32_t i = 0u; i < vs_cache_count_; ++i) {
        const auto& e = vs_cache_[i];
        if (e.vs_ir == st.vs_ir && e.ir_code_size == ir_sz && e.ir_sig == ir_sig && e.fs_layout_sig == fs_sig) {
            vce = &e;
            break;
        }
    }
    if (!vce) {
        VertCacheEntry ne{};
        ne.vs_ir         = st.vs_ir;
        ne.ir_code_size  = ir_sz;
        ne.ir_sig        = ir_sig;
        ne.fs_layout_sig = fs_sig;
        uint32_t vfail = 0u;
        ne.valid = use_fast_mvp
            ? build_vert_mvp(fvd->mvp_cb, fvd->mvp_vec4, fm_pos_in, fm_has_col, fm_col_in, fm_col_sat,
                             cf.ntex, fm_tex_in, cf.color_unpacked_f32, ne.cv)
            : compile_vertex_ir(vs, *st.fs_ir, cf, ne.cv, &vfail);
        if (!ne.valid && !prof_tcl_bail_) prof_tcl_bail_ = 0x80000000u | vfail;
        const uint32_t slot = (vs_cache_count_ < kVertCacheSize) ? vs_cache_count_++ : (kVertCacheSize - 1u);
        vs_cache_[slot] = ne;
        vce = &vs_cache_[slot];
    }
    if (!vce->valid) return false;
    if (use_fast_mvp) ++prof_mvp_hits_;
    else ++prof_mvp_misses_;
    const CompiledVert& cv = vce->cv;

    // 2. Bind vertex attribute streams for each used VS input.
    struct AttrBind {
        const uint8_t* base = nullptr;
        uint32_t stride = 0u;
        uint64_t size = 0u;
        uint32_t elem_bytes = 0u;
        abi::PipeFmt fmt = abi::PipeFmt::kNone;
        float def[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    };
    AttrBind binds[kMaxVertInputs]{};
    for (uint32_t k = 0u; k < cv.ninputs; ++k) {
        const uint8_t loc = vs.inputs[cv.in_idx[k]].index;
        auto& ab = binds[k];
        if (loc < P::kMaxAttribs) {
            for (uint32_t j = 0u; j < 4u; ++j) {
                ab.def[j] = __builtin_bit_cast(float, st.attrib_value[loc][j]);
            }
        }
        for (uint32_t a = 0u; a < st.nattrib; ++a) {
            if (st.attrib[a].location != loc) continue;
            const uint8_t slot = st.attrib[a].slot;
            if (slot >= P::kMaxVertexBuffers) return false;
            const auto& vb = st.vb[slot];
            if (vb.divisor != 0u || !vb.mem.vram || !supported_fast_attrib(st.attrib[a].fmt)) return false;
            const uint32_t eb = P::fmt_info(st.attrib[a].fmt).bytes;
            if (st.attrib[a].offset + eb > vb.mem.size) return false;
            ab.base       = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(vb.mem.vram)) + st.attrib[a].offset;
            ab.stride     = vb.stride;
            ab.size       = vb.mem.size - st.attrib[a].offset;
            ab.elem_bytes = eb;
            ab.fmt        = st.attrib[a].fmt;
            break;
        }
    }

    // 3. Validate index buffer (if indexed) and compute output triangle index count.
    const uint8_t* ib_ptr = nullptr;
    if (draw.indexed) {
        if (!st.ib.mem.vram || (st.ib.index_bytes != 2u && st.ib.index_bytes != 4u) ||
            static_cast<uint64_t>(draw.first + draw.count) * st.ib.index_bytes > st.ib.mem.size) {
            return false;
        }
        ib_ptr = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(st.ib.mem.vram)) +
                 static_cast<size_t>(draw.first) * st.ib.index_bytes;
    }
    auto fetch_idx = [&](uint32_t i) -> uint32_t {
        if (!draw.indexed) return draw.first + i;
        const uint32_t raw = (st.ib.index_bytes == 2u)
            ? static_cast<uint32_t>(reinterpret_cast<const uint16_t*>(ib_ptr)[i])
            : reinterpret_cast<const uint32_t*>(ib_ptr)[i];
        return static_cast<uint32_t>(static_cast<int32_t>(raw) + draw.base_vertex);
    };

    const uint32_t cnt = draw.count;
    uint32_t ntris = 0u;
    if (draw.prim == abi::PipePrim::kTriangles)           ntris = cnt / 3u;
    else if (draw.prim == abi::PipePrim::kTriangleStrip)  ntris = (cnt >= 3u) ? (cnt - 2u) : 0u;
    else if (draw.prim == abi::PipePrim::kTriangleFan ||
             draw.prim == abi::PipePrim::kPolygon)        ntris = (cnt >= 3u) ? (cnt - 2u) : 0u;
    else if (draw.prim == abi::PipePrim::kQuads)          ntris = (cnt / 4u) * 2u;
    else if (draw.prim == abi::PipePrim::kQuadStrip)      ntris = (cnt >= 4u) ? (((cnt - 2u) / 2u) * 2u) : 0u;
    if (ntris == 0u) {
        out_idx_count = 0u;
        return true;
    }
    const uint32_t idx_count = ntris * 3u;

    // 4. Determine vertex range to stream (reuse contiguous vertices for indexed draws!).
    bool reuse_indexed = false;
    uint32_t v_min = 0u, nverts = 0u;
    if (!draw.indexed) {
        if (cnt > 65535u) return false;
        reuse_indexed = true;
        v_min = draw.first;
        nverts = cnt;
    } else {
        uint32_t mn = 0xFFFFFFFFu, mx = 0u;
        for (uint32_t i = 0u; i < cnt; ++i) {
            const uint32_t vi = fetch_idx(i);
            if (vi < mn) mn = vi;
            if (vi > mx) mx = vi;
        }
        const uint64_t span = static_cast<uint64_t>(mx) - static_cast<uint64_t>(mn) + 1u;
        if (span <= 65535u && span <= static_cast<uint64_t>(cnt) * 2u) {
            reuse_indexed = true;
            v_min = mn;
            nverts = static_cast<uint32_t>(span);
        } else {
            if (cnt > 65535u) return false;
            nverts = cnt;
        }
    }

    const uint32_t vtx_in_floats = cv.vtx_in_floats;
    const uint32_t vtx_off = (vtx_cursor_ + 15u) & ~15u;
    const uint32_t idx_off = (idx_cursor_ + 3u) & ~3u;
    const uint32_t vtx_need = nverts * vtx_in_floats * sizeof(float);
    const uint32_t idx_need = idx_count * sizeof(uint16_t);
    if (vtx_off + vtx_need > kVtxIdxOff || idx_off + idx_need > kVtxBytes) return false;

    // 5. Upload & patch per-draw USSE vertex shader copy into [kUsseVtxPoolOff..kUsseBytes),
    //    reusing identical (vce, uniforms) within the same pass to keep SGX535 USSE i-cache hot!
    const uint32_t* cbuf_ptrs[P::kMaxCbufs]{};
    uint32_t        cbuf_dwords[P::kMaxCbufs]{};
    for (uint32_t b = 0u; b < P::kMaxCbufs; ++b) {
        cbuf_ptrs[b]   = reinterpret_cast<const uint32_t*>(st.cb[0][b].cpu);
        cbuf_dwords[b] = st.cb[0][b].bytes / 4u;
    }
    uint64_t uni_hash = 14695981039346656037ULL ^ cv.nlimms;
    for (uint32_t i = 0u; i < cv.nlimms; ++i) {
        const LimRef& r = cv.limms[i];
        uint32_t bits = 0u;
        if (r.cb_buf < P::kMaxCbufs && cbuf_ptrs[r.cb_buf] && r.cb_dword < cbuf_dwords[r.cb_buf]) {
            bits = cbuf_ptrs[r.cb_buf][r.cb_dword];
        }
        uni_hash = (uni_hash ^ bits) * 1099511628211ULL;
    }
    uint32_t vtx_usse_off = 0u;
    uint32_t vtx_usse_size = 0u;
    for (uint32_t i = 0u; i < vtx_dedup_count_; ++i) {
        if (vtx_dedup_[i].vce == vce && vtx_dedup_[i].uni_hash == uni_hash) {
            vtx_usse_off  = vtx_dedup_[i].off;
            vtx_usse_size = vtx_dedup_[i].size;
            break;
        }
    }
    if (!vtx_usse_off) {
        vtx_usse_off = frame_upload_vert(dev_->usse_buf(), vtx_usse_cursor_,
                                         cv.code, cv.ninsns, vtx_usse_size);
        if (!vtx_usse_off) return false;
        patch_vertex_uniforms(dev_->usse_buf(), vtx_usse_off, cv, cbuf_ptrs, cbuf_dwords, P::kMaxCbufs);
        if (vtx_dedup_count_ < kVtxDedupSize) {
            vtx_dedup_[vtx_dedup_count_++] = VtxDedupEntry{vce, uni_hash, vtx_usse_off, vtx_usse_size};
        }
    }

    // 6. Stream object-space vertices into vtx_buf_.
    auto* vdst = reinterpret_cast<float*>(dev_->vtx_buf() + vtx_off);
    auto write_vert = [&](uint32_t dst_i, uint32_t src_vi) {
        float* o = vdst + dst_i * vtx_in_floats;
        uint32_t written = 0u;
        for (uint32_t k = 0u; k < cv.ninputs; ++k) {
            const auto& ab = binds[k];
            float tmp[4];
            if (!ab.base) {
                tmp[0] = ab.def[0]; tmp[1] = ab.def[1]; tmp[2] = ab.def[2]; tmp[3] = ab.def[3];
            } else {
                const uint64_t off = static_cast<uint64_t>(src_vi) * ab.stride;
                if (off + ab.elem_bytes <= ab.size) {
                    read_fast_attrib(ab.base + off, ab.fmt, tmp);
                } else {
                    tmp[0] = ab.def[0]; tmp[1] = ab.def[1]; tmp[2] = ab.def[2]; tmp[3] = ab.def[3];
                }
            }
            const uint32_t pa_off = cv.in_pa_off[k];
            const uint32_t nc = cv.in_ncomp[k];
            for (uint32_t j = 0u; j < nc; ++j) o[pa_off + j] = tmp[j];
            if (pa_off + nc > written) written = pa_off + nc;
        }
        for (uint32_t pad = written; pad < vtx_in_floats; ++pad) o[pad] = 0.0f;
    };

    if (reuse_indexed) {
        for (uint32_t i = 0u; i < nverts; ++i) write_vert(i, v_min + i);
    } else {
        for (uint32_t i = 0u; i < nverts; ++i) write_vert(i, fetch_idx(i));
    }

    // 7. Emit 16-bit triangle index list (preserving winding & provoking vertex corner).
    auto* idst = reinterpret_cast<uint16_t*>(dev_->vtx_buf() + idx_off);
    auto map_i = [&](uint32_t i) -> uint16_t {
        if (!draw.indexed) return static_cast<uint16_t>(i);
        return reuse_indexed ? static_cast<uint16_t>(fetch_idx(i) - v_min) : static_cast<uint16_t>(i);
    };
    uint32_t oi = 0u;
    if (draw.prim == abi::PipePrim::kTriangles) {
        for (uint32_t i = 0u; i + 2u < cnt; i += 3u) {
            idst[oi++] = map_i(i);
            idst[oi++] = map_i(i + 1u);
            idst[oi++] = map_i(i + 2u);
        }
    } else if (draw.prim == abi::PipePrim::kTriangleStrip) {
        for (uint32_t i = 2u; i < cnt; ++i) {
            const uint16_t i0 = map_i(i - 2u), i1 = map_i(i - 1u), i2 = map_i(i);
            if ((i & 1u) == 0u) {
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i2;
            } else if (flatshade && flat_first) {
                // Keep provoking vertex i0 at corner 0 with identical winding to (i1, i0, i2).
                idst[oi++] = i0; idst[oi++] = i2; idst[oi++] = i1;
            } else {
                idst[oi++] = i1; idst[oi++] = i0; idst[oi++] = i2;
            }
        }
    } else if (draw.prim == abi::PipePrim::kTriangleFan) {
        const uint16_t i0 = map_i(0u);
        for (uint32_t i = 2u; i < cnt; ++i) {
            const uint16_t i1 = map_i(i - 1u), i2 = map_i(i);
            if (flatshade && flat_first) {
                idst[oi++] = i1; idst[oi++] = i2; idst[oi++] = i0;
            } else {
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i2;
            }
        }
    } else if (draw.prim == abi::PipePrim::kPolygon) {
        // OpenGL provoking vertex for GL_POLYGON is always vertex 0.
        const uint16_t i0 = map_i(0u);
        for (uint32_t i = 2u; i < cnt; ++i) {
            const uint16_t i1 = map_i(i - 1u), i2 = map_i(i);
            if (flatshade && !flat_first) {
                idst[oi++] = i1; idst[oi++] = i2; idst[oi++] = i0;
            } else {
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i2;
            }
        }
    } else if (draw.prim == abi::PipePrim::kQuads) {
        for (uint32_t i = 0u; i + 3u < cnt; i += 4u) {
            const uint16_t i0 = map_i(i), i1 = map_i(i + 1u), i2 = map_i(i + 2u), i3 = map_i(i + 3u);
            if (flatshade && !flat_first) {
                // Both triangles preserve winding and place provoking vertex i3 at corner 2.
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i3;
                idst[oi++] = i1; idst[oi++] = i2; idst[oi++] = i3;
            } else {
                // Both triangles preserve winding and place provoking vertex i0 at corner 0.
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i2;
                idst[oi++] = i0; idst[oi++] = i2; idst[oi++] = i3;
            }
        }
    } else if (draw.prim == abi::PipePrim::kQuadStrip) {
        for (uint32_t i = 0u; i + 3u < cnt; i += 2u) {
            const uint16_t i0 = map_i(i), i1 = map_i(i + 1u), i2 = map_i(i + 2u), i3 = map_i(i + 3u);
            if (flatshade && !flat_first) {
                // Both triangles preserve (i0->i1->i3->i2) winding and place provoking vertex i3 at corner 2.
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i3;
                idst[oi++] = i2; idst[oi++] = i0; idst[oi++] = i3;
            } else {
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i3;
                idst[oi++] = i0; idst[oi++] = i3; idst[oi++] = i2;
            }
        }
    }

    vtx_cursor_ = vtx_off + vtx_need;
    idx_cursor_ = idx_off + idx_need;

    out_dd.hw_tcl        = true;
    out_dd.vtx_byte_off  = vtx_off;
    out_dd.vtx_in_floats = vtx_in_floats;
    out_dd.vtx_floats    = cv.vtx_out_floats;
    out_dd.idx_byte_off  = idx_off;
    out_dd.idx_count     = oi;
    out_dd.prim_type     = 0u; // TRIS
    out_dd.vtx_usse_off  = vtx_usse_off;
    out_dd.vtx_usse_size = vtx_usse_size;
    out_dd.vtx_ntemps    = cv.ntemps;
    out_dd.vp_trans[0]   = st.vp.x + st.vp.w * 0.5f;
    out_dd.vp_scale[0]   = st.vp.w * 0.5f;
    out_dd.vp_trans[1]   = st.vp.y + st.vp.h * 0.5f;
    out_dd.vp_scale[1]   = st.vp.h * 0.5f;
    out_dd.vp_trans[2]   = (st.vp.znear + st.vp.zfar) * 0.5f;
    out_dd.vp_scale[2]   = (st.vp.zfar - st.vp.znear) * 0.5f;
    out_idx_count        = oi;
    return true;
}

bool Pipe::append_clipped_geom(const P::State& st, const P::Draw& draw,
                               const CompiledFrag& cf, uint32_t& out_vtx_off, uint32_t& out_idx_off,
                               uint32_t& out_idx_count, uint32_t& out_vtx_floats, bool& out_cpu_flat) {
    out_cpu_flat = false;
    const uint32_t ntex = cf.ntex;
    const uint32_t vtx_floats = record_floats(8u + 3u * (ntex ? ntex : 1u));
    const uint32_t vtx_bytes_each = vtx_floats * 4u;

    // Fast path: color-only triangle draws without sub-rect scissor or polygon offset (e.g. glgears!)
    // use krnl's shared prepare_triangles() with a persistent RasterBatch to avoid per-draw kMap/kUnmap syscalls.
    const bool sub_scissor = st.scissor_en &&
        (st.scissor.x != 0u || st.scissor.y != 0u ||
         st.scissor.w != st.color[0].width || st.scissor.h != st.color[0].height);
    const bool poly_offset = (st.rs.flags & abi::kPipeRsOffsetFill) != 0u;
    if (!sub_scissor && !poly_offset && draw.prim >= abi::PipePrim::kTriangles &&
        ntex == 0u && cf.uses_color && gpu::sw::can_prepare_triangles(st, draw)) {
        out_cpu_flat = true;
        tri_batch_.input = cf.color_input;
        tri_batch_.limit = 32768u;
        if (!gpu::sw::prepare_triangles(st, draw, tri_batch_)) return false;
        const uint32_t nverts = static_cast<uint32_t>(tri_batch_.vertices.size());
        if (nverts == 0u) {
            out_idx_count = 0u;
            return true;
        }
        const uint32_t vtx_off = (vtx_cursor_ + 15u) & ~15u;
        const uint32_t idx_off = (idx_cursor_ + 3u) & ~3u;
        const uint32_t vtx_need = nverts * vtx_bytes_each;
        const uint32_t idx_need = nverts * sizeof(uint16_t);
        if (vtx_off + vtx_need > kVtxIdxOff || idx_off + idx_need > kVtxBytes) return false;

        auto* vdst = reinterpret_cast<float*>(dev_->vtx_buf() + vtx_off);
        auto* idst = reinterpret_cast<uint16_t*>(dev_->vtx_buf() + idx_off);
        for (uint32_t i = 0; i < nverts; ++i) {
            const auto& v = tri_batch_.vertices[i];
            float* o = vdst + i * vtx_floats;
            o[0] = v.x;
            o[1] = v.y;
            o[2] = v.z;
            o[3] = v.inv_w;
            // SGX535 MTE/PBE expects (R, G, B, A) directly for both kFmt8888 (BGRA) and kFmtBgr8888 (RGBA).
            o[4] = v.value[0]; o[5] = v.value[1]; o[6] = v.value[2]; o[7] = v.value[3];
            o[8] = 0.0f; o[9] = 0.0f; o[10] = 1.0f;
            for (uint32_t pad = 11u; pad < vtx_floats; ++pad) o[pad] = 0.0f;
            idst[i] = static_cast<uint16_t>(i);
        }
        out_vtx_off    = vtx_off;
        out_idx_off    = idx_off;
        out_idx_count  = nverts;
        out_vtx_floats = vtx_floats;
        vtx_cursor_    = vtx_off + vtx_need;
        idx_cursor_    = idx_off + idx_need;
        return true;
    }

    // General path: textured, multi-varying, line, point, and polygon-offset draws via prepare_geometry().
    uint8_t params[5]{};
    uint32_t nparams = 0u;
    int col_param = -1;
    int tex_param[kMaxFragTexUnits] = { -1, -1, -1, -1 };
    if (cf.uses_color) {
        col_param = static_cast<int>(nparams);
        params[nparams++] = static_cast<uint8_t>(cf.color_input);
    }
    for (uint32_t t = 0; t < ntex; ++t) {
        tex_param[t] = static_cast<int>(nparams);
        params[nparams++] = static_cast<uint8_t>(cf.tex_input[t]);
    }

    const auto& vp = st.vp;
    const bool half_z = (st.rs.flags & abi::kPipeRsClipHalfZ) != 0u;
    const bool ccw = (st.rs.flags & abi::kPipeRsFrontCcw) != 0u;
    const auto cull = st.rs.cull;

    // Tighten homogeneous X/Y clip planes to the pixel-exact scissor rectangle (if enabled).
    float clip_xy[4] = { -1.0f, 1.0f, -1.0f, 1.0f };
    if (sub_scissor) {
        if (st.scissor.w == 0u || st.scissor.h == 0u || vp.w == 0.0f || vp.h == 0.0f) {
            out_idx_count = 0u;
            return true;
        }
        float nx0 = 2.0f * (static_cast<float>(st.scissor.x) - vp.x) / vp.w - 1.0f;
        float nx1 = 2.0f * (static_cast<float>(st.scissor.x + st.scissor.w) - vp.x) / vp.w - 1.0f;
        if (nx0 > nx1) { float tmp = nx0; nx0 = nx1; nx1 = tmp; }
        if (nx0 > clip_xy[0]) clip_xy[0] = nx0;
        if (nx1 < clip_xy[1]) clip_xy[1] = nx1;

        float ny0 = 2.0f * (static_cast<float>(st.scissor.y) - vp.y) / vp.h - 1.0f;
        float ny1 = 2.0f * (static_cast<float>(st.scissor.y + st.scissor.h) - vp.y) / vp.h - 1.0f;
        if (ny0 > ny1) { float tmp = ny0; ny0 = ny1; ny1 = tmp; }
        if (ny0 > clip_xy[2]) clip_xy[2] = ny0;
        if (ny1 < clip_xy[3]) clip_xy[3] = ny1;

        if (clip_xy[0] >= clip_xy[1] || clip_xy[2] >= clip_xy[3]) {
            out_idx_count = 0u;
            return true;
        }
    }

    const uint32_t vtx_off = (vtx_cursor_ + 15u) & ~15u;
    const uint32_t idx_off = (idx_cursor_ + 3u) & ~3u;
    uint32_t nv = 0u;

    auto emit_screen_tri = [&](const float sx[3], const float sy[3], const float sz[3], const float iw[3],
                               const ClipVert* const tv[3], const float (*override_uv)[2] = nullptr,
                               bool override_col_uv = false) -> bool {
        if (vtx_off + (nv + 3u) * vtx_bytes_each > kVtxIdxOff ||
            idx_off + (nv + 3u) * sizeof(uint16_t) > kVtxBytes ||
            nv + 3u > 65535u) {
            return false;
        }
        auto* vdst = reinterpret_cast<float*>(dev_->vtx_buf() + vtx_off);
        auto* idst = reinterpret_cast<uint16_t*>(dev_->vtx_buf() + idx_off);
        for (uint32_t j = 0; j < 3u; ++j) {
            float* o = vdst + (nv + j) * vtx_floats;
            o[0] = sx[j]; o[1] = sy[j]; o[2] = sz[j]; o[3] = iw[j];
            if (override_col_uv && override_uv) {
                o[4] = override_uv[j][0]; o[5] = override_uv[j][1]; o[6] = 0.0f; o[7] = 1.0f;
            } else if (col_param >= 0) {
                const float* col = tv[j]->attr[col_param];
                o[4] = col[0]; o[5] = col[1]; o[6] = col[2]; o[7] = col[3];
            } else {
                o[4] = 1.0f; o[5] = 1.0f; o[6] = 1.0f; o[7] = 1.0f;
            }
            for (uint32_t t = 0; t < ntex; ++t) {
                if (override_uv) {
                    o[8u + t * 3u + 0u] = override_uv[j][0];
                    o[8u + t * 3u + 1u] = override_uv[j][1];
                    o[8u + t * 3u + 2u] = 1.0f;
                } else {
                    const float* uv = tv[j]->attr[tex_param[t]];
                    const float inv_q = (uv[3] != 0.0f && uv[3] != 1.0f) ? (1.0f / uv[3]) : 1.0f;
                    o[8u + t * 3u + 0u] = uv[0] * inv_q;
                    o[8u + t * 3u + 1u] = uv[1] * inv_q;
                    o[8u + t * 3u + 2u] = 1.0f;
                }
            }
            const uint32_t written = 8u + 3u * ntex;
            for (uint32_t pad = written; pad < vtx_floats; ++pad) o[pad] = 0.0f;
            idst[nv + j] = static_cast<uint16_t>(nv + j);
        }
        nv += 3u;
        return true;
    };

    auto vert_outcode = [&](const ClipVert& v) -> uint32_t {
        const float x = v.pos[0], y = v.pos[1], z = v.pos[2], w = v.pos[3];
        uint32_t oc = 0u;
        if (x < clip_xy[0] * w) oc |= 1u << 0;
        if (x > clip_xy[1] * w) oc |= 1u << 1;
        if (y < clip_xy[2] * w) oc |= 1u << 2;
        if (y > clip_xy[3] * w) oc |= 1u << 3;
        if (half_z ? (z < 0.0f) : (z < -w)) oc |= 1u << 4;
        if (z > w) oc |= 1u << 5;
        if (!(w > 0.0f)) oc |= 1u << 6;
        return oc;
    };

    auto project_and_emit_tri = [&](const ClipVert* const tv[3]) -> bool {
        float sx[3], sy[3], sz[3], iw[3];
        for (uint32_t j = 0; j < 3u; ++j) {
            const float w = tv[j]->pos[3];
            if (!(w > 0.0f) || !gpu::fmath::isfinite(w)) return true;
            iw[j] = 1.0f / w;
            const float nx = tv[j]->pos[0] * iw[j];
            const float ny = tv[j]->pos[1] * iw[j];
            const float nz = tv[j]->pos[2] * iw[j];
            sx[j] = vp.x + (nx + 1.0f) * vp.w * 0.5f;
            sy[j] = vp.y + (ny + 1.0f) * vp.h * 0.5f;
            sz[j] = half_z ? (vp.znear + nz * (vp.zfar - vp.znear))
                           : (vp.znear + (nz + 1.0f) * 0.5f * (vp.zfar - vp.znear));
        }
        const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]);
        if (cull != abi::PipeCull::kNone) {
            const bool front = ccw ? (area < 0.0f) : (area > 0.0f);
            if (cull == abi::PipeCull::kFrontAndBack) return true;
            if (cull == abi::PipeCull::kBack && !front) return true;
            if (cull == abi::PipeCull::kFront && front) return true;
        }
        if (poly_offset && area != 0.0f) {
            const float inv_area = 1.0f / area;
            const float dzdx = ((sz[1] - sz[0]) * (sy[2] - sy[0]) - (sz[2] - sz[0]) * (sy[1] - sy[0])) * inv_area;
            const float dzdy = ((sx[1] - sx[0]) * (sz[2] - sz[0]) - (sx[2] - sx[0]) * (sz[1] - sz[0])) * inv_area;
            const float adx = dzdx < 0.0f ? -dzdx : dzdx;
            const float ady = dzdy < 0.0f ? -dzdy : dzdy;
            const float m = adx > ady ? adx : ady;
            float bias = m * st.rs.offset_factor + st.rs.offset_units * dev_->core().depth_unit;
            if (st.rs.offset_clamp > 0.0f && bias > st.rs.offset_clamp) bias = st.rs.offset_clamp;
            if (st.rs.offset_clamp < 0.0f && bias < st.rs.offset_clamp) bias = st.rs.offset_clamp;
            for (uint32_t j = 0; j < 3u; ++j) {
                sz[j] += bias;
                if (sz[j] < 0.0f) sz[j] = 0.0f;
                if (sz[j] > 1.0f) sz[j] = 1.0f;
            }
        }
        return emit_screen_tri(sx, sy, sz, iw, tv);
    };

    auto emit_tri = [&](const ClipVert& a, const ClipVert& b, const ClipVert& c) -> bool {
        const uint32_t oc0 = vert_outcode(a);
        const uint32_t oc1 = vert_outcode(b);
        const uint32_t oc2 = vert_outcode(c);
        // Trivial reject: all 3 vertices outside the same frustum/scissor plane.
        if ((oc0 & oc1 & oc2) != 0u) return true;
        // Trivial accept (95%+ of visible triangles): skip all 6 Sutherland-Hodgman clip passes!
        if ((oc0 | oc1 | oc2) == 0u) {
            const ClipVert* tv[3] = { &a, &b, &c };
            return project_and_emit_tri(tv);
        }

        ClipVert buf0[12], buf1[12];
        buf0[0] = a; buf0[1] = b; buf0[2] = c;
        uint32_t n = 3u;
        for (uint32_t pl = 0; pl < 6u; ++pl) {
            n = clip_poly_plane((pl & 1u) ? buf1 : buf0, n, (pl & 1u) ? buf0 : buf1, pl, nparams, half_z, clip_xy);
            if (n < 3u) return true;
        }
        const ClipVert* poly = buf0;

        // Fan-triangulate the clipped polygon into SGX screen-space vertices.
        for (uint32_t k = 1u; k + 1u < n; ++k) {
            const ClipVert* tv[3] = { &poly[0], &poly[k], &poly[k + 1u] };
            if (!project_and_emit_tri(tv)) return false;
        }
        return true;
    };

    auto clip_dist = [&](const ClipVert& v, uint32_t plane) -> float {
        switch (plane) {
            case 0u: return v.pos[0] - clip_xy[0] * v.pos[3];
            case 1u: return clip_xy[1] * v.pos[3] - v.pos[0];
            case 2u: return v.pos[1] - clip_xy[2] * v.pos[3];
            case 3u: return clip_xy[3] * v.pos[3] - v.pos[1];
            case 4u: return half_z ? v.pos[2] : (v.pos[2] + v.pos[3]);
            default: return v.pos[3] - v.pos[2];
        }
    };

    auto emit_line = [&](ClipVert a, ClipVert b) -> bool {
        // Under GL_FLAT, preserve the provoking vertex's color BEFORE frustum clipping
        // so clipped line endpoints never get linearly interpolated colors.
        if ((st.rs.flags & abi::kPipeRsFlatShade) != 0u && col_param >= 0) {
            const ClipVert& pv = ((st.rs.flags & abi::kPipeRsFlatFirst) != 0u) ? a : b;
            for (uint32_t k = 0; k < 4u; ++k) {
                a.attr[col_param][k] = pv.attr[col_param][k];
                b.attr[col_param][k] = pv.attr[col_param][k];
            }
        }
        for (uint32_t pl = 0; pl < 6u; ++pl) {
            const float da = clip_dist(a, pl);
            const float db = clip_dist(b, pl);
            if (da < 0.0f && db < 0.0f) return true;
            if (da < 0.0f || db < 0.0f) {
                const float denom = da - db;
                const float t = (denom != 0.0f) ? (da / denom) : 0.0f;
                ClipVert mid{};
                for (uint32_t k = 0; k < 4u; ++k) mid.pos[k] = a.pos[k] + t * (b.pos[k] - a.pos[k]);
                for (uint32_t attr = 0; attr < nparams; ++attr) {
                    for (uint32_t k = 0; k < 4u; ++k) {
                        mid.attr[attr][k] = a.attr[attr][k] + t * (b.attr[attr][k] - a.attr[attr][k]);
                    }
                }
                if (da < 0.0f) a = mid; else b = mid;
            }
        }
        if (!(a.pos[3] > 0.0f) || !(b.pos[3] > 0.0f)) return true;
        const float iwa = 1.0f / a.pos[3], iwb = 1.0f / b.pos[3];
        const float ax = vp.x + (a.pos[0] * iwa + 1.0f) * vp.w * 0.5f;
        const float ay = vp.y + (a.pos[1] * iwa + 1.0f) * vp.h * 0.5f;
        const float az = half_z ? (vp.znear + (a.pos[2] * iwa) * (vp.zfar - vp.znear))
                                : (vp.znear + (a.pos[2] * iwa + 1.0f) * 0.5f * (vp.zfar - vp.znear));
        const float bx = vp.x + (b.pos[0] * iwb + 1.0f) * vp.w * 0.5f;
        const float by = vp.y + (b.pos[1] * iwb + 1.0f) * vp.h * 0.5f;
        const float bz = half_z ? (vp.znear + (b.pos[2] * iwb) * (vp.zfar - vp.znear))
                                : (vp.znear + (b.pos[2] * iwb + 1.0f) * 0.5f * (vp.zfar - vp.znear));
        float dx = bx - ax, dy = by - ay;
        const float len2 = dx * dx + dy * dy;
        if (len2 < 1e-8f) return true;
        const float inv_len = 1.0f / gpu::fmath::sqrt(len2);
        const float ux = dx * inv_len, uy = dy * inv_len;
        const float half_w = 0.5f * (st.rs.line_width > 1.0f ? st.rs.line_width : 1.0f);
        // OpenGL diamond-exit rule: shift endpoints by -0.5*dir so the start pixel center
        // is covered and the end pixel center is excluded.
        const float ax0 = ax - ux * 0.5f, ay0 = ay - uy * 0.5f;
        const float bx0 = bx - ux * 0.5f, by0 = by - uy * 0.5f;
        const float nx = -uy * half_w;
        const float ny =  ux * half_w;
        const float qx[4] = { ax0 + nx, bx0 + nx, bx0 - nx, ax0 - nx };
        const float qy[4] = { ay0 + ny, by0 + ny, by0 - ny, ay0 - ny };
        const float qz[4] = { az, bz, bz, az };
        const float qw[4] = { iwa, iwb, iwb, iwa };
        const ClipVert* qv[4] = { &a, &b, &b, &a };
        const float sx0[3] = { qx[0], qx[1], qx[2] }, sy0[3] = { qy[0], qy[1], qy[2] };
        const float sz0[3] = { qz[0], qz[1], qz[2] }, iw0[3] = { qw[0], qw[1], qw[2] };
        const ClipVert* tv0[3] = { qv[0], qv[1], qv[2] };
        const float sx1[3] = { qx[0], qx[2], qx[3] }, sy1[3] = { qy[0], qy[2], qy[3] };
        const float sz1[3] = { qz[0], qz[2], qz[3] }, iw1[3] = { qw[0], qw[2], qw[3] };
        const ClipVert* tv1[3] = { qv[0], qv[2], qv[3] };
        return emit_screen_tri(sx0, sy0, sz0, iw0, tv0) && emit_screen_tri(sx1, sy1, sz1, iw1, tv1);
    };

    auto emit_point = [&](const ClipVert& p) -> bool {
        for (uint32_t pl = 0; pl < 6u; ++pl) {
            if (clip_dist(p, pl) < 0.0f) return true;
        }
        if (!(p.pos[3] > 0.0f) || !gpu::fmath::isfinite(p.pos[3])) return true;
        const float iw = 1.0f / p.pos[3];
        const float px = vp.x + (p.pos[0] * iw + 1.0f) * vp.w * 0.5f;
        const float py = vp.y + (p.pos[1] * iw + 1.0f) * vp.h * 0.5f;
        const float pz = half_z ? (vp.znear + (p.pos[2] * iw) * (vp.zfar - vp.znear))
                                : (vp.znear + (p.pos[2] * iw + 1.0f) * 0.5f * (vp.zfar - vp.znear));
        const float half = 0.5f * (st.rs.point_size > 1.0f ? st.rs.point_size : 1.0f);
        const float sx0[3] = { px - half, px + half, px + half };
        const float sy0[3] = { py - half, py - half, py + half };
        const float sx1[3] = { px - half, px + half, px - half };
        const float sy1[3] = { py - half, py + half, py + half };
        const float sz[3]  = { pz, pz, pz };
        const float iwv[3] = { iw, iw, iw };
        const ClipVert* tv[3] = { &p, &p, &p };
        const bool col_is_ptcoord = (col_param >= 0 && cf.color_input < st.fs_ir->inputs.size() &&
                                     st.fs_ir->inputs[cf.color_input].sem == S::Sem::kPointCoord);
        if (((st.rs.flags & abi::kPipeRsPointSprite) != 0u && ntex > 0u) || col_is_ptcoord) {
            const bool lower = (st.rs.flags & abi::kPipeRsPointSpriteLowerLeft) != 0u;
            const float t0 = lower ? 1.0f : 0.0f;
            const float t1 = lower ? 0.0f : 1.0f;
            const float uv0[3][2] = { {0.0f, t0}, {1.0f, t0}, {1.0f, t1} };
            const float uv1[3][2] = { {0.0f, t0}, {1.0f, t1}, {0.0f, t1} };
            return emit_screen_tri(sx0, sy0, sz, iwv, tv, uv0, col_is_ptcoord) &&
                   emit_screen_tri(sx1, sy1, sz, iwv, tv, uv1, col_is_ptcoord);
        }
        return emit_screen_tri(sx0, sy0, sz, iwv, tv) && emit_screen_tri(sx1, sy1, sz, iwv, tv);
    };

    // Fast C++ MVP vertex transform path: bypasses SwPipe's scalar bytecode VM for simple
    // fixed-function `gl_Position = MVP * gl_Vertex` + attribute passthrough shaders (5x-8x faster!).
    if (draw.prim >= abi::PipePrim::kTriangles && draw.prim <= abi::PipePrim::kPolygon &&
        draw.count >= 3u && st.vs_ir && !st.edge.on &&
        (!(st.rs.flags & abi::kPipeRsFlatShade) || draw.prim == abi::PipePrim::kTriangles) &&
        (!draw.indexed || (!st.ib.restart && (st.ib.index_bytes == 2u || st.ib.index_bytes == 4u)))) {
        const uint32_t vs_sz = static_cast<uint32_t>(st.vs_ir->code.size());
        uint32_t vs_sig = 2166136261u;
        auto vs_mix = [&](uint32_t v) { vs_sig = (vs_sig ^ v) * 16777619u; };
        vs_mix(st.vs_ir->temps);
        vs_mix(static_cast<uint32_t>(st.vs_ir->inputs.size()));
        vs_mix(static_cast<uint32_t>(st.vs_ir->outputs.size()));
        for (const auto& io : st.vs_ir->inputs) vs_mix((static_cast<uint32_t>(io.sem) << 16) | io.index);
        for (const auto& io : st.vs_ir->outputs) vs_mix((static_cast<uint32_t>(io.sem) << 16) | io.index);
        for (uint32_t imm : st.vs_ir->imm) vs_mix(imm);
        for (const auto& ins : st.vs_ir->code) {
            vs_mix((static_cast<uint32_t>(ins.op) << 24) | (static_cast<uint32_t>(ins.dst.file) << 16) |
                   (ins.dst.index << 4) | ins.dst.mask);
            vs_mix((static_cast<uint32_t>(ins.src[0].file) << 24) | (ins.src[0].index << 8) | ins.src[0].swizzle);
        }
        FastVsDesc* fvd = nullptr;
        for (uint32_t i = 0u; i < fast_vs_count_; ++i) {
            if (fast_vs_cache_[i].vs_ir == st.vs_ir && fast_vs_cache_[i].ir_code_size == vs_sz &&
                fast_vs_cache_[i].ir_sig == vs_sig) {
                fvd = &fast_vs_cache_[i];
                break;
            }
        }
        if (!fvd) {
            FastVsDesc d{};
            d.vs_ir = st.vs_ir;
            d.ir_code_size = vs_sz;
            d.ir_sig = vs_sig;
            const auto& vs = *st.vs_ir;
            if (vs.stage == S::Stage::kVertex && vs.images.empty() && vs.sbufs.empty() &&
                vs.temps <= 16u && vs.outputs.size() <= 8u) {
                uint8_t temp_in[16];
                uint8_t temp_stage[16]{};
                uint16_t temp_cb[16]{};
                uint16_t temp_mv[16]{};
                uint8_t temp_pin[16]{};
                bool temp_sat[16]{};
                for (uint32_t i = 0; i < 16u; ++i) temp_in[i] = 0xFFu;
                bool ok = true;
                bool got_pos = false;
                uint8_t out_in[8];
                bool out_sat[8]{};
                bool out_has_mat[8]{};
                uint16_t out_mat_cb[8]{};
                uint16_t out_mat_vec4[8]{};
                for (uint32_t i = 0; i < 8u; ++i) out_in[i] = 0xFFu;
                auto is_rep_swz = [](uint8_t swz, uint8_t ch) -> bool {
                    return S::swz_comp(swz, 0) == ch && S::swz_comp(swz, 1) == ch &&
                           S::swz_comp(swz, 2) == ch && S::swz_comp(swz, 3) == ch;
                };
                auto resolve_in = [&](const S::Src& s) -> uint8_t {
                    if (s.neg || s.abs || s.rel != S::kNoRel) return 0xFFu;
                    if (s.file == S::File::kInput && s.index < vs.inputs.size()) {
                        return static_cast<uint8_t>(s.index);
                    }
                    if (s.file == S::File::kTemp && s.index < 16u) return temp_in[s.index];
                    return 0xFFu;
                };
                for (size_t i = 0; i < vs.code.size() && ok; ++i) {
                    const auto& ins = vs.code[i];
                    if (ins.op == S::Op::kNop || ins.op == S::Op::kRet) continue;
                    if (ins.dst.rel != S::kNoRel || ins.dst.mask != 0xFu) { ok = false; break; }
                    if (ins.op == S::Op::kMul && ins.dst.file == S::File::kTemp && ins.dst.index < 16u && !ins.dst.sat) {
                        // Stage 1: MUL r, cb[b][m+0], pos.xxxx
                        const S::Src& cs = (ins.src[0].file == S::File::kConst) ? ins.src[0] : ins.src[1];
                        const S::Src& ps = (ins.src[0].file == S::File::kConst) ? ins.src[1] : ins.src[0];
                        const uint8_t pin = resolve_in(ps);
                        if (cs.file == S::File::kConst && !cs.neg && !cs.abs && cs.rel == S::kNoRel &&
                            cs.swizzle == S::swz(0, 1, 2, 3) && pin != 0xFFu && is_rep_swz(ps.swizzle, 0u)) {
                            const uint32_t ti = ins.dst.index;
                            temp_stage[ti] = 1u;
                            temp_cb[ti]    = cs.buf;
                            temp_mv[ti]    = static_cast<uint16_t>(cs.index);
                            temp_pin[ti]   = pin;
                            temp_in[ti]    = 0xFFu;
                            continue;
                        }
                        ok = false; break;
                    }
                    if (ins.op == S::Op::kMad && !ins.dst.sat) {
                        // Stages 2..4: MAD dst, cb[b][m+k], pos.k, r
                        const S::Src& cs = (ins.src[0].file == S::File::kConst) ? ins.src[0] : ins.src[1];
                        const S::Src& ps = (ins.src[0].file == S::File::kConst) ? ins.src[1] : ins.src[0];
                        const S::Src& ac = ins.src[2];
                        const uint8_t pin = resolve_in(ps);
                        if (cs.file == S::File::kConst && !cs.neg && !cs.abs && cs.rel == S::kNoRel &&
                            cs.swizzle == S::swz(0, 1, 2, 3) && pin != 0xFFu &&
                            ac.file == S::File::kTemp && ac.index < 16u && !ac.neg && !ac.abs &&
                            ac.swizzle == S::swz(0, 1, 2, 3)) {
                            const uint32_t ai = ac.index;
                            const uint8_t stg = temp_stage[ai];
                            if (stg >= 1u && stg <= 3u && cs.buf == temp_cb[ai] &&
                                cs.index == static_cast<uint32_t>(temp_mv[ai]) + stg &&
                                pin == temp_pin[ai] && is_rep_swz(ps.swizzle, stg)) {
                                if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                                    const uint32_t ti = ins.dst.index;
                                    temp_stage[ti] = static_cast<uint8_t>(stg + 1u);
                                    temp_cb[ti]    = temp_cb[ai];
                                    temp_mv[ti]    = temp_mv[ai];
                                    temp_pin[ti]   = pin;
                                    temp_in[ti]    = 0xFFu;
                                    continue;
                                }
                                if (stg == 3u && ins.dst.file == S::File::kOutput &&
                                    ins.dst.index < vs.outputs.size()) {
                                    const uint32_t oi = ins.dst.index;
                                    if (vs.outputs[oi].sem == S::Sem::kPosition) {
                                        d.mvp_cb   = temp_cb[ai];
                                        d.mvp_vec4 = temp_mv[ai];
                                        d.pos_loc  = vs.inputs[pin].index;
                                        got_pos    = true;
                                        continue;
                                    }
                                    if (oi < 8u) {
                                        out_in[oi]       = vs.inputs[pin].index;
                                        out_has_mat[oi]  = true;
                                        out_mat_cb[oi]   = temp_cb[ai];
                                        out_mat_vec4[oi] = temp_mv[ai];
                                        continue;
                                    }
                                }
                            }
                        }
                        ok = false; break;
                    }
                    if (ins.op == S::Op::kMov) {
                        const S::Src& s = ins.src[0];
                        if (s.swizzle == S::swz(0, 1, 2, 3) && !s.neg && !s.abs && s.rel == S::kNoRel) {
                            if (ins.dst.file == S::File::kOutput && ins.dst.index < vs.outputs.size()) {
                                const uint32_t oi = ins.dst.index;
                                if (s.file == S::File::kTemp && s.index < 16u && temp_stage[s.index] == 4u) {
                                    if (vs.outputs[oi].sem == S::Sem::kPosition) {
                                        d.mvp_cb   = temp_cb[s.index];
                                        d.mvp_vec4 = temp_mv[s.index];
                                        d.pos_loc  = vs.inputs[temp_pin[s.index]].index;
                                        got_pos    = true;
                                        continue;
                                    }
                                    if (oi < 8u) {
                                        out_in[oi]       = vs.inputs[temp_pin[s.index]].index;
                                        out_has_mat[oi]  = true;
                                        out_mat_cb[oi]   = temp_cb[s.index];
                                        out_mat_vec4[oi] = temp_mv[s.index];
                                        continue;
                                    }
                                }
                                const uint8_t in_i = resolve_in(s);
                                if (in_i != 0xFFu && oi < 8u) {
                                    out_in[oi]  = vs.inputs[in_i].index;
                                    out_sat[oi] = ins.dst.sat || (s.file == S::File::kTemp && temp_sat[s.index]);
                                    continue;
                                }
                            } else if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                                const uint8_t in_i = resolve_in(s);
                                if (in_i != 0xFFu) {
                                    temp_in[ins.dst.index]    = in_i;
                                    temp_stage[ins.dst.index] = 0u;
                                    temp_sat[ins.dst.index]   = ins.dst.sat || (s.file == S::File::kTemp && temp_sat[s.index]);
                                    continue;
                                }
                            }
                        }
                        ok = false; break;
                    }
                    if (ins.op == S::Op::kMin || ins.op == S::Op::kMax) {
                        // Allow clamp(in, 0.0, 1.0) on color passthrough
                        const S::Src& s0 = ins.src[0];
                        const S::Src& s1 = ins.src[1];
                        const S::Src& vs_src = (s0.file == S::File::kImm) ? s1 : s0;
                        const S::Src& im_src = (s0.file == S::File::kImm) ? s0 : s1;
                        const uint8_t in_i = resolve_in(vs_src);
                        if (in_i != 0xFFu && vs_src.swizzle == S::swz(0, 1, 2, 3) && im_src.file == S::File::kImm) {
                            const uint8_t sw0 = S::swz_comp(im_src.swizzle, 0);
                            const uint32_t bits = (static_cast<size_t>(im_src.index) * 4u + sw0 < vs.imm.size())
                                                  ? vs.imm[static_cast<size_t>(im_src.index) * 4u + sw0] : 1u;
                            if ((ins.op == S::Op::kMax && bits == 0x00000000u) ||
                                (ins.op == S::Op::kMin && bits == 0x3F800000u)) {
                                if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                                    temp_in[ins.dst.index] = in_i;
                                    temp_sat[ins.dst.index] = true;
                                    continue;
                                }
                                if (ins.dst.file == S::File::kOutput && ins.dst.index < 8u) {
                                    out_in[ins.dst.index] = vs.inputs[in_i].index;
                                    out_sat[ins.dst.index] = true;
                                    continue;
                                }
                            }
                        }
                        ok = false; break;
                    }
                    ok = false;
                }
                if (ok && got_pos) {
                    d.valid = true;
                    d.nout = 0u;
                    for (uint32_t o = 0; o < vs.outputs.size() && d.nout < 8u; ++o) {
                        if (vs.outputs[o].sem == S::Sem::kPosition) continue;
                        d.outs[d.nout].sem      = static_cast<uint8_t>(vs.outputs[o].sem);
                        d.outs[d.nout].index    = static_cast<uint8_t>(vs.outputs[o].index);
                        d.outs[d.nout].in_loc   = out_in[o];
                        d.outs[d.nout].sat      = out_sat[o];
                        d.outs[d.nout].has_mat  = out_has_mat[o];
                        d.outs[d.nout].mat_cb   = out_mat_cb[o];
                        d.outs[d.nout].mat_vec4 = out_mat_vec4[o];
                        ++d.nout;
                    }
                }
            }
            const uint32_t slot = (fast_vs_count_ < kFastVsCacheSize) ? fast_vs_count_++ : (kFastVsCacheSize - 1u);
            fast_vs_cache_[slot] = d;
            fvd = &fast_vs_cache_[slot];
        }

        if (fvd->valid && fvd->mvp_cb < P::kMaxCbufs) {
            const auto& cb = st.cb[0][fvd->mvp_cb];
            if (cb.cpu && cb.bytes >= (static_cast<uint32_t>(fvd->mvp_vec4) + 4u) * 16u) {
                struct AttrBind {
                    const uint8_t* base = nullptr;
                    uint32_t stride = 0u;
                    uint64_t size = 0u;
                    uint32_t elem_bytes = 0u;
                    abi::PipeFmt fmt = abi::PipeFmt::kNone;
                    float def[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                    bool sat = false;
                    const float* mat = nullptr; // non-null if non-identity texture matrix
                };
                auto bind_loc = [&](uint8_t loc, bool sat, AttrBind& ab) -> bool {
                    ab = {};
                    ab.sat = sat;
                    if (loc < P::kMaxAttribs) {
                        for (uint32_t k = 0; k < 4u; ++k) {
                            ab.def[k] = __builtin_bit_cast(float, st.attrib_value[loc][k]);
                        }
                    }
                    if (loc == 0xFFu) return true;
                    for (uint32_t a = 0; a < st.nattrib; ++a) {
                        if (st.attrib[a].location != loc) continue;
                        const uint8_t slot = st.attrib[a].slot;
                        if (slot >= P::kMaxVertexBuffers) return false;
                        const auto& vb = st.vb[slot];
                        if (vb.divisor != 0u || !vb.mem.vram || !supported_fast_attrib(st.attrib[a].fmt)) return false;
                        const uint32_t eb = P::fmt_info(st.attrib[a].fmt).bytes;
                        if (st.attrib[a].offset + eb > vb.mem.size) return false;
                        ab.base       = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(vb.mem.vram)) + st.attrib[a].offset;
                        ab.stride     = vb.stride;
                        ab.size       = vb.mem.size - st.attrib[a].offset;
                        ab.elem_bytes = eb;
                        ab.fmt        = st.attrib[a].fmt;
                        return true;
                    }
                    return true; // Unbound attribute uses st.attrib_value[loc]
                };
                AttrBind pos_ab{};
                AttrBind par_ab[5]{};
                bool bind_ok = bind_loc(fvd->pos_loc, false, pos_ab);
                for (uint32_t p = 0; p < nparams && bind_ok; ++p) {
                    const uint32_t fi = params[p];
                    if (fi >= st.fs_ir->inputs.size()) { bind_ok = false; break; }
                    const auto& fin = st.fs_ir->inputs[fi];
                    uint8_t in_loc = 0xFFu;
                    bool sat = false;
                    const float* tmat = nullptr;
                    for (uint32_t o = 0; o < fvd->nout; ++o) {
                        if (fvd->outs[o].sem == static_cast<uint8_t>(fin.sem) &&
                            fvd->outs[o].index == static_cast<uint8_t>(fin.index)) {
                            in_loc = fvd->outs[o].in_loc;
                            sat    = fvd->outs[o].sat;
                            if (fvd->outs[o].has_mat) {
                                const uint16_t mcb = fvd->outs[o].mat_cb;
                                const uint32_t mv4 = fvd->outs[o].mat_vec4;
                                if (mcb >= P::kMaxCbufs || !st.cb[0][mcb].cpu ||
                                    st.cb[0][mcb].bytes < (mv4 + 4u) * 16u) {
                                    bind_ok = false;
                                } else {
                                    const float* tm = reinterpret_cast<const float*>(st.cb[0][mcb].cpu) +
                                                      static_cast<size_t>(mv4) * 4u;
                                    // Skip 16 multiplies if the texture matrix is identity!
                                    const bool is_id = (tm[0] == 1.0f && tm[5] == 1.0f && tm[10] == 1.0f && tm[15] == 1.0f &&
                                                        tm[1] == 0.0f && tm[2] == 0.0f && tm[3] == 0.0f && tm[4] == 0.0f &&
                                                        tm[6] == 0.0f && tm[7] == 0.0f && tm[8] == 0.0f && tm[9] == 0.0f &&
                                                        tm[11] == 0.0f && tm[12] == 0.0f && tm[13] == 0.0f && tm[14] == 0.0f);
                                    if (!is_id) tmat = tm;
                                }
                            }
                            break;
                        }
                    }
                    if (bind_ok) {
                        bind_ok = bind_loc(in_loc, sat, par_ab[p]);
                        par_ab[p].mat = tmat;
                    }
                }
                const uint8_t* ib_ptr = nullptr;
                if (draw.indexed) {
                    if (!st.ib.mem.vram ||
                        static_cast<uint64_t>(draw.first + draw.count) * st.ib.index_bytes > st.ib.mem.size) {
                        bind_ok = false;
                    } else {
                        ib_ptr = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(st.ib.mem.vram)) +
                                 static_cast<size_t>(draw.first) * st.ib.index_bytes;
                    }
                }
                if (bind_ok) {
                    const float* m = reinterpret_cast<const float*>(cb.cpu) + static_cast<size_t>(fvd->mvp_vec4) * 4u;
                    auto fetch_idx = [&](uint32_t i) -> uint32_t {
                        if (!draw.indexed) return draw.first + i;
                        const uint32_t raw = (st.ib.index_bytes == 2u)
                            ? static_cast<uint32_t>(reinterpret_cast<const uint16_t*>(ib_ptr)[i])
                            : reinterpret_cast<const uint32_t*>(ib_ptr)[i];
                        return static_cast<uint32_t>(static_cast<int32_t>(raw) + draw.base_vertex);
                    };
                    auto fetch_attr = [](const AttrBind& ab, uint32_t vi, float out[4]) {
                        if (!ab.base) {
                            out[0] = ab.def[0]; out[1] = ab.def[1]; out[2] = ab.def[2]; out[3] = ab.def[3];
                        } else {
                            const uint64_t off = static_cast<uint64_t>(vi) * ab.stride;
                            if (off + ab.elem_bytes <= ab.size) {
                                read_fast_attrib(ab.base + off, ab.fmt, out);
                            } else {
                                out[0] = ab.def[0]; out[1] = ab.def[1]; out[2] = ab.def[2]; out[3] = ab.def[3];
                            }
                        }
                        if (ab.mat) {
                            const float* tm = ab.mat;
                            const float x = out[0], y = out[1], z = out[2], w = out[3];
                            out[0] = tm[0] * x + tm[4] * y + tm[8]  * z + tm[12] * w;
                            out[1] = tm[1] * x + tm[5] * y + tm[9]  * z + tm[13] * w;
                            out[2] = tm[2] * x + tm[6] * y + tm[10] * z + tm[14] * w;
                            out[3] = tm[3] * x + tm[7] * y + tm[11] * z + tm[15] * w;
                        }
                        if (ab.sat) {
                            for (uint32_t k = 0; k < 4u; ++k) {
                                if (out[k] < 0.0f) out[k] = 0.0f;
                                if (out[k] > 1.0f) out[k] = 1.0f;
                            }
                        }
                    };
                    auto xform_vert = [&](uint32_t vi) -> ClipVert {
                        ClipVert cv{};
                        float p[4];
                        fetch_attr(pos_ab, vi, p);
                        cv.pos[0] = m[0] * p[0] + m[4] * p[1] + m[8]  * p[2] + m[12] * p[3];
                        cv.pos[1] = m[1] * p[0] + m[5] * p[1] + m[9]  * p[2] + m[13] * p[3];
                        cv.pos[2] = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14] * p[3];
                        cv.pos[3] = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15] * p[3];
                        for (uint32_t a = 0; a < nparams; ++a) {
                            fetch_attr(par_ab[a], vi, cv.attr[a]);
                        }
                        return cv;
                    };
                    bool ok = true;
                    const uint32_t cnt = draw.count;
                    if (draw.prim == abi::PipePrim::kTriangles) {
                        for (uint32_t i = 0; i + 2u < cnt && ok; i += 3u) {
                            ok = emit_tri(xform_vert(fetch_idx(i)), xform_vert(fetch_idx(i + 1u)), xform_vert(fetch_idx(i + 2u)));
                        }
                    } else if (draw.prim == abi::PipePrim::kTriangleStrip) {
                        ClipVert v0 = xform_vert(fetch_idx(0u));
                        ClipVert v1 = xform_vert(fetch_idx(1u));
                        for (uint32_t i = 2u; i < cnt && ok; ++i) {
                            ClipVert v2 = xform_vert(fetch_idx(i));
                            ok = (i & 1u) ? emit_tri(v1, v0, v2) : emit_tri(v0, v1, v2);
                            v0 = v1; v1 = v2;
                        }
                    } else if (draw.prim == abi::PipePrim::kTriangleFan || draw.prim == abi::PipePrim::kPolygon) {
                        ClipVert v0 = xform_vert(fetch_idx(0u));
                        ClipVert v1 = xform_vert(fetch_idx(1u));
                        for (uint32_t i = 2u; i < cnt && ok; ++i) {
                            ClipVert v2 = xform_vert(fetch_idx(i));
                            ok = emit_tri(v0, v1, v2);
                            v1 = v2;
                        }
                    } else if (draw.prim == abi::PipePrim::kQuads) {
                        for (uint32_t i = 0; i + 3u < cnt && ok; i += 4u) {
                            ClipVert q0 = xform_vert(fetch_idx(i));
                            ClipVert q1 = xform_vert(fetch_idx(i + 1u));
                            ClipVert q2 = xform_vert(fetch_idx(i + 2u));
                            ClipVert q3 = xform_vert(fetch_idx(i + 3u));
                            ok = emit_tri(q0, q1, q2) && emit_tri(q0, q2, q3);
                        }
                    } else if (draw.prim == abi::PipePrim::kQuadStrip) {
                        if (cnt >= 4u) {
                            ClipVert p0 = xform_vert(fetch_idx(0u));
                            ClipVert p1 = xform_vert(fetch_idx(1u));
                            for (uint32_t i = 2u; i + 1u < cnt && ok; i += 2u) {
                                ClipVert p2 = xform_vert(fetch_idx(i));
                                ClipVert p3 = xform_vert(fetch_idx(i + 1u));
                                ok = emit_tri(p0, p1, p3) && emit_tri(p0, p3, p2);
                                p0 = p2; p1 = p3;
                            }
                        }
                    }
                    if (!ok) return false;
                    ++prof_fvs_hits_;
                    out_vtx_off    = vtx_off;
                    out_idx_off    = idx_off;
                    out_idx_count  = nv;
                    out_vtx_floats = vtx_floats;
                    vtx_cursor_    = vtx_off + nv * vtx_bytes_each;
                    idx_cursor_    = idx_off + nv * sizeof(uint16_t);
                    return true;
                }
            }
        }
    }

    ++prof_fvs_misses_;
    geom_batch_.nparams   = nparams;
    geom_batch_.params    = params;
    geom_batch_.max_verts = 32768u;
    // pvr-sgx uses SwPipe's pre-compiled SwShader* (pipe_shader_create == nullptr), so reuse st.vs/st.fs!
    const uint64_t t_vs0 = dev_->time_us();
    const bool pg_ok = gpu::sw::prepare_geometry(nullptr, UINT64_MAX, st, draw, geom_batch_, true);
    prof_vs_us_ += dev_->time_us() - t_vs0;
    if (!pg_ok) return false;
    auto& gb = geom_batch_;
    const uint32_t stride_f = 4u + 4u * nparams;

    auto load_cv = [&](uint32_t idx) -> ClipVert {
        ClipVert cv{};
        const float* p = gb.verts.data() + idx * stride_f;
        for (uint32_t k = 0; k < 4u; ++k) cv.pos[k] = p[k];
        for (uint32_t a = 0; a < nparams; ++a) {
            for (uint32_t k = 0; k < 4u; ++k) cv.attr[a][k] = p[4u + a * 4u + k];
        }
        return cv;
    };

    for (size_t s = 0; s < gb.spans.size(); ++s) {
        const auto& sp = gb.spans[s];
        if (sp.prim == abi::PipePrim::kTriangles) {
            for (uint32_t i = 0; i + 2u < sp.count; i += 3u) {
                if (!emit_tri(load_cv(sp.first + i), load_cv(sp.first + i + 1u), load_cv(sp.first + i + 2u))) {
                    return false;
                }
            }
        } else if (sp.prim == abi::PipePrim::kLines) {
            for (uint32_t i = 0; i + 1u < sp.count; i += 2u) {
                if (!emit_line(load_cv(sp.first + i), load_cv(sp.first + i + 1u))) {
                    return false;
                }
            }
        } else if (sp.prim == abi::PipePrim::kPoints) {
            for (uint32_t i = 0; i < sp.count; ++i) {
                if (!emit_point(load_cv(sp.first + i))) {
                    return false;
                }
            }
        } else {
            return false;
        }
    }

    out_vtx_off    = vtx_off;
    out_idx_off    = idx_off;
    out_idx_count  = nv;
    out_vtx_floats = vtx_floats;
    vtx_cursor_    = vtx_off + nv * vtx_bytes_each;
    idx_cursor_    = idx_off + nv * sizeof(uint16_t);
    return true;
}

} // namespace pvr::sgx
