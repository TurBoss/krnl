// AMD Radeon GCN (GFX6 SI / GFX7 CIK / GFX8 VI) shader IR compiler for gpu::pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-gcn/gcn_internal.h"

namespace fb::gcn {

namespace {

namespace S = gpu::shader;

constexpr uint8_t kVScr0  = 8u;  // src0 vec4 (v8..v11)
constexpr uint8_t kVScr1  = 12u; // src1 vec4 (v12..v15)
constexpr uint8_t kVScr2  = 16u; // src2 vec4 (v16..v19)
constexpr uint8_t kVTmp   = 20u; // tmp vec4  (v20..v23)
constexpr uint8_t kVFiles = 24u; // start of input/output/temp vec4 files

constexpr uint32_t kMaxPipeCbufs = gpu::pipe::kMaxCbufs; // V#s in the stage's table (si_set_constant_buffer slots)
constexpr uint32_t kMaxPipeUnits = 8u;
constexpr uint32_t kMaxCfDepth   = 8u;
constexpr uint32_t kMaxLoopDepth = 4u;

uint32_t f32_bits(float f) {
    uint32_t u = 0;
    __builtin_memcpy(&u, &f, 4);
    return u;
}

// Texture target address layout: coordinates, then the s0 components of the array layer and the shadow reference
// (kRefS1: s1.y of kShadowCubeArray), as gpu::sw target_info reads them
constexpr int8_t kNoComp = -1, kRefS1 = 4;
struct TexGeom {
    uint8_t dims = 0; // coordinates; cube maps take a direction
    int8_t layer = kNoComp, ref = kNoComp;
    bool cube = false, ok = false;
    bool da() const { return layer != kNoComp || cube; } // MIMG DA: array and cube addresses
};
TexGeom tex_geom(S::TexTarget t) {
    switch (t) {
        case S::TexTarget::k1D:              return {1u, kNoComp, kNoComp, false, true};
        case S::TexTarget::k2D:              return {2u, kNoComp, kNoComp, false, true};
        case S::TexTarget::k3D:              return {3u, kNoComp, kNoComp, false, true};
        case S::TexTarget::kCube:            return {3u, kNoComp, kNoComp, true, true};
        case S::TexTarget::k1DArray:         return {1u, 1, kNoComp, false, true};
        case S::TexTarget::k2DArray:         return {2u, 2, kNoComp, false, true};
        case S::TexTarget::kCubeArray:       return {3u, 3, kNoComp, true, true};
        case S::TexTarget::kShadow1D:        return {1u, kNoComp, 1, false, true};
        case S::TexTarget::kShadow2D:        return {2u, kNoComp, 2, false, true};
        case S::TexTarget::kShadowCube:      return {3u, kNoComp, 3, true, true};
        case S::TexTarget::kShadow2DArray:   return {2u, 2, 3, false, true};
        case S::TexTarget::kShadow1DArray:   return {1u, 1, 2, false, true};
        case S::TexTarget::kShadowCubeArray: return {3u, 3, kRefS1, true, true};
        default:                             return {};
    }
}

struct LoopFrame {
    uint32_t header_pos = 0u;
    uint32_t exit_br = 0u;
    uint8_t  s_saved = 0u;
    uint8_t  s_active = 0u;
    uint8_t  s_cont = 0u;
};

struct CgCtx {
    GcnShaderProg& p;
    GcnPipeShader& meta;
    const S::Module& ir;
    uint8_t in_base = 0u;
    uint8_t out_base = 0u;
    uint8_t tmp_base = 0u;
    uint8_t s_vdesc = 0u;  // 4-SGPR scratch for V# (s4 in VS, s8 in FS)
    uint8_t s_tdesc = 8u;  // 8-SGPR scratch for T# (FS only: s8..s15)
    uint8_t s_sdesc = 16u; // 4-SGPR scratch for S# (FS only: s16..s19)
    uint8_t s_cf_base = 0u;// 2-SGPR per CF nesting level
    uint8_t s_lp_base = 0u;// 6-SGPR per Loop nesting level
    uint8_t s_live    = 60u; // 2-SGPR: lanes not discarded by kKill (restored before epilogue)
    uint8_t s_run     = 62u; // 2-SGPR: lanes neither discarded nor early-returned
    bool    has_kill_or_ret = false;
    uint32_t cf_sp = 0u;
    uint32_t lp_sp = 0u;
    LoopFrame loops[kMaxLoopDepth]{};
    bool ok = true;

    bool is_vs() const { return ir.stage == S::Stage::kVertex; }
    uint32_t mubuf_load_dw4_op() const { return (p.gen == GcnGen::kVi) ? 23u : 14u; }

    uint8_t file_vgpr(S::File f, uint32_t idx) const {
        switch (f) {
            case S::File::kInput:  return static_cast<uint8_t>(in_base + idx * 4u);
            case S::File::kOutput: return static_cast<uint8_t>(out_base + idx * 4u);
            case S::File::kTemp:   return static_cast<uint8_t>(tmp_base + idx * 4u);
            default:               return kVTmp;
        }
    }

    // Materialize any IR Src into 4 consecutive VGPRs at `dst_base` (applying swizzle, abs, neg).
    bool load_src(const S::Src& s, uint8_t dst_base, bool float_mods) {
        if (s.rel != S::kNoRel && s.file != S::File::kConst) return false;
        uint8_t raw_base = dst_base;
        bool in_place = false;

        switch (s.file) {
            case S::File::kInput:
                if (s.index >= ir.inputs.size()) return false;
                raw_base = file_vgpr(S::File::kInput, s.index);
                break;
            case S::File::kOutput:
                if (s.index >= ir.outputs.size()) return false;
                raw_base = file_vgpr(S::File::kOutput, s.index);
                break;
            case S::File::kTemp:
                if (s.index >= ir.temps) return false;
                raw_base = file_vgpr(S::File::kTemp, s.index);
                break;
            case S::File::kImm: {
                if (s.index * 4u + 3u >= ir.imm.size()) return false;
                for (uint8_t c = 0u; c < 4u; ++c) {
                    const uint8_t sc = S::swz_comp(s.swizzle, c);
                    uint32_t bits = ir.imm[s.index * 4u + sc];
                    if (float_mods) {
                        if (s.abs) bits &= 0x7FFFFFFFu;
                        if (s.neg) bits ^= 0x80000000u;
                    }
                    p.v_mov_imm32(static_cast<uint8_t>(dst_base + c), bits);
                }
                return true;
            }
            case S::File::kConst: {
                if (s.buf >= kMaxPipeCbufs) return false;
                meta.cbuf_mask |= (1u << s.buf);
                // Load 4-dword V# for cbuf `s.buf` from USER_DATA_2..3 (s[2:3])
                p.s_load_dwords(2u, s_vdesc, 2u, static_cast<uint8_t>(s.buf * 4u));
                p.s_waitcnt(15u, 7u, 0u);
                if (s.rel != S::kNoRel) {
                    if (s.rel >= ir.temps) return false;
                    const uint8_t vrel = static_cast<uint8_t>(file_vgpr(S::File::kTemp, s.rel) + (s.rel_comp & 3u));
                    p.v_mov_imm32(kVTmp, s.index);
                    p.v_add_i32(kVTmp, static_cast<uint16_t>(256u + vrel), kVTmp);
                    p.v_lshlrev_b32(kVTmp, static_cast<uint16_t>(128u + 4u), kVTmp); // * 16 bytes
                    p.mubuf_load(mubuf_load_dw4_op(), kVTmp, kVTmp, s_vdesc, 0u, false, true);
                } else {
                    const uint32_t byte_off = s.index * 16u;
                    if (byte_off < 4096u) {
                        p.mubuf_load(mubuf_load_dw4_op(), kVTmp, 0u, s_vdesc,
                                     static_cast<uint16_t>(byte_off), false, false);
                    } else {
                        p.v_mov_imm32(kVTmp, byte_off);
                        p.mubuf_load(mubuf_load_dw4_op(), kVTmp, kVTmp, s_vdesc, 0u, false, true);
                    }
                }
                p.s_waitcnt(0u, 7u, 15u);
                raw_base = kVTmp;
                break;
            }
            default:
                return false;
        }

        if (!in_place) {
            for (uint8_t c = 0u; c < 4u; ++c) {
                const uint8_t sc = S::swz_comp(s.swizzle, c);
                const uint8_t vd = static_cast<uint8_t>(dst_base + c);
                p.v_mov_b32(vd, static_cast<uint16_t>(256u + raw_base + sc));
                if (float_mods) {
                    if (s.abs) {
                        p.v_and_b32(vd, 255u, vd);
                        p.emit(0x7FFFFFFFu);
                    }
                    if (s.neg) {
                        p.v_xor_b32(vd, 255u, vd);
                        p.emit(0x80000000u);
                    }
                }
            }
        }
        return true;
    }

    bool resolve_dst(const S::Dst& d, uint8_t* out_v) const {
        if (d.rel != S::kNoRel) return false;
        if (d.file == S::File::kTemp) {
            if (d.index >= ir.temps) return false;
            *out_v = file_vgpr(S::File::kTemp, d.index);
            return true;
        }
        if (d.file == S::File::kOutput) {
            if (d.index >= ir.outputs.size()) return false;
            *out_v = file_vgpr(S::File::kOutput, d.index);
            return true;
        }
        return false;
    }

    void store_dst(const S::Dst& d, uint8_t dst_v, uint8_t res_base, bool is_float) {
        for (uint8_t c = 0u; c < 4u; ++c) {
            if (((d.mask >> c) & 1u) == 0u) continue;
            const uint8_t vd = static_cast<uint8_t>(dst_v + c);
            const uint8_t vs = static_cast<uint8_t>(res_base + c);
            if (vd != vs) p.v_mov_b32(vd, static_cast<uint16_t>(256u + vs));
            if (is_float && d.sat) {
                p.v_max_f32(vd, 128u, vd); // max(0.0, v)
                p.v_min_f32(vd, 242u, vd); // min(1.0, v)
            }
        }
    }

    void load_tex_desc(uint8_t unit, bool sampler) {
        meta.tex_mask |= (1u << unit);
        const uint8_t sbase = is_vs() ? 4u : 0u; // VS: s[4:5]=vs_tex, FS: s[0:1]=fs_tex
        const uint8_t dw_off = static_cast<uint8_t>(unit * 12u);
        p.s_load_dwords(3u, s_tdesc, sbase, dw_off); // T# (8 dwords)
        if (sampler) p.s_load_dwords(2u, s_sdesc, sbase, static_cast<uint8_t>(dw_off + 8u)); // S# (4 dwords)
        p.s_waitcnt(15u, 7u, 0u);
    }

    // TEX / TXP / TXL / TXB: the MIMG address is (bias, reference, coordinates, slice, lod) as ACO orders it;
    // cube directions become face coordinates in [1, 2] and the slice face + 8 * layer (ac_nir_lower_tex_coords)
    bool emit_sample(const S::Inst& ins) {
        const TexGeom g = tex_geom(ins.target);
        const bool txp = ins.op == S::Op::kTxp, txl = ins.op == S::Op::kTxl, txb = ins.op == S::Op::kTxb;
        if (!g.ok || ins.unit >= kMaxPipeUnits || (txp && g.da()) || (g.ref == kRefS1 && !txl && !txb)) return false;
        uint8_t dst_v = 0;
        if (!resolve_dst(ins.dst, &dst_v)) return false;
        const uint8_t c = kVScr2; // s0 in v16..v19, s1.x and s1.y in v20, v21
        if (!load_src(ins.src[0], c, false)) return false;
        if (txl || txb || g.ref == kRefS1) {
            if (!load_src(ins.src[1], kVScr1, false)) return false;
            p.v_mov_b32(kVTmp, static_cast<uint16_t>(256u + kVScr1));
            p.v_mov_b32(static_cast<uint8_t>(kVTmp + 1u), static_cast<uint16_t>(256u + kVScr1 + 1u));
        }
        if (txp) {
            p.v_rcp_f32(kVScr1, static_cast<uint16_t>(256u + c + 3u));
            for (uint8_t k = 0u; k < 3u; ++k)
                if (k < g.dims || k == g.ref)
                    p.v_mul_f32(static_cast<uint8_t>(c + k), static_cast<uint16_t>(256u + c + k), kVScr1);
        }
        if (g.layer != kNoComp) { // GFX6-8 truncate the layer: round half to even first
            const uint8_t l = static_cast<uint8_t>(c + g.layer);
            if (g.cube) p.v_max_f32(l, 128u, l); // the hardware clamps face + 8 * layer, not the layer
            p.v_rndne_f32(l, static_cast<uint16_t>(256u + l));
        }
        if (g.cube) {
            const uint16_t x = 256u + c, y = 256u + c + 1u, z = 256u + c + 2u;
            const uint8_t sc = kVScr1, tc = kVScr1 + 1u, ma = kVScr1 + 2u, id = kVScr1 + 3u;
            p.v_cubesc_f32(sc, x, y, z);
            p.v_cubetc_f32(tc, x, y, z);
            p.v_cubema_f32(ma, x, y, z);
            p.v_cubeid_f32(id, x, y, z);
            p.v_and_b32(ma, 255u, ma);
            p.emit(0x7FFFFFFFu);
            p.v_rcp_f32(ma, static_cast<uint16_t>(256u + ma));
            p.v_madak_f32(c, static_cast<uint16_t>(256u + sc), ma, f32_bits(1.5f));
            p.v_madak_f32(static_cast<uint8_t>(c + 1u), static_cast<uint16_t>(256u + tc), ma, f32_bits(1.5f));
            if (g.layer != kNoComp)
                p.v_madmk_f32(static_cast<uint8_t>(c + 2u), static_cast<uint16_t>(256u + c + g.layer), id, f32_bits(8.0f));
            else
                p.v_mov_b32(static_cast<uint8_t>(c + 2u), static_cast<uint16_t>(256u + id));
        }
        uint16_t slot[8];
        uint8_t n = 0u;
        if (txb) slot[n++] = 256u + kVTmp;
        if (g.ref != kNoComp) slot[n++] = g.ref == kRefS1 ? 256u + kVTmp + 1u : 256u + c + g.ref;
        for (uint8_t k = 0u; k < g.dims; ++k) slot[n++] = static_cast<uint16_t>(256u + c + k);
        if (g.layer != kNoComp && !g.cube) slot[n++] = static_cast<uint16_t>(256u + c + g.layer);
        if (txl) slot[n++] = 256u + kVTmp;
        for (uint8_t k = 0u; k < n; ++k) p.v_mov_b32(static_cast<uint8_t>(kVScr0 + k), slot[k]); // v8.. below v16
        const bool sh = g.ref != kNoComp;
        // IMAGE_SAMPLE{,_C}{,_L,_B,_LZ}: the vertex stage has no derivatives and samples level 0
        const uint32_t op = txl ? (sh ? 0x2Cu : 0x24u) : txb ? (sh ? 0x2Du : 0x25u) : is_vs() ? (sh ? 0x2Fu : 0x27u)
                                                                                                : (sh ? 0x28u : 0x20u);
        load_tex_desc(ins.unit, true);
        p.mimg_sample_op(op, kVTmp, kVScr0, s_tdesc, s_sdesc, 0xFu, g.da());
        p.s_waitcnt(0u, 7u, 15u);
        store_dst(ins.dst, dst_v, kVTmp, true);
        return true;
    }

    // TXF: IMAGE_LOAD_MIP (coordinates, layer, lod) or IMAGE_LOAD without a lod
    bool emit_fetch(const S::Inst& ins) {
        const TexGeom g = tex_geom(ins.target);
        if (!g.ok || g.cube || g.ref != kNoComp || ins.unit >= kMaxPipeUnits) return false;
        uint8_t dst_v = 0;
        if (!resolve_dst(ins.dst, &dst_v)) return false;
        if (!load_src(ins.src[0], kVScr0, false)) return false;
        const bool lod = ins.src[1].file != S::File::kNone;
        if (lod && !load_src(ins.src[1], kVScr1, false)) return false;
        load_tex_desc(ins.unit, false);
        if (lod) {
            const uint8_t n = static_cast<uint8_t>(g.dims + (g.layer != kNoComp ? 1u : 0u));
            p.v_mov_b32(static_cast<uint8_t>(kVScr0 + n), static_cast<uint16_t>(256u + kVScr1));
        }
        p.mimg_load_op(lod ? 1u : 0u, kVTmp, kVScr0, s_tdesc, 0xFu, g.da());
        p.s_waitcnt(0u, 7u, 15u);
        store_dst(ins.dst, dst_v, kVTmp, false);
        return true;
    }

    // TXS from the T# fields as Mesa ac_nir_lower_resinfo computes it on GFX6-8: sizes of BASE_LEVEL + lod, layers
    // LAST_ARRAY - BASE_ARRAY + 1 (cube arrays in cubes), levels LAST_LEVEL - BASE_LEVEL + 1
    bool emit_size(const S::Inst& ins) {
        const TexGeom g = tex_geom(ins.target);
        if (!g.ok || ins.unit >= kMaxPipeUnits) return false;
        uint8_t dst_v = 0;
        if (!resolve_dst(ins.dst, &dst_v)) return false;
        if (!load_src(ins.src[0], kVScr0, false)) return false;
        load_tex_desc(ins.unit, false);
        const uint16_t t2 = s_tdesc + 2u, t3 = s_tdesc + 3u, t4 = s_tdesc + 4u, t5 = s_tdesc + 5u;
        auto ic = [](uint32_t v) { return static_cast<uint16_t>(128u + v); }; // inline integer constant
        const uint8_t lvl = kVScr1, w = kVTmp, h = kVTmp + 1u, z = kVTmp + 2u, n = kVTmp + 3u, t = kVScr1 + 1u;
        p.v_bfe_u32(lvl, t3, ic(12u), ic(4u)); // BASE_LEVEL
        p.v_add_i32(lvl, static_cast<uint16_t>(256u + kVScr0), lvl);
        auto minified = [&](uint8_t d, uint16_t word, uint32_t off, uint32_t bits) {
            p.v_bfe_u32(d, word, ic(off), ic(bits));
            p.v_add_i32(d, ic(1u), d);
            p.v_lshrrev_b32(d, static_cast<uint16_t>(256u + lvl), d);
            p.v_max_u32(d, ic(1u), d);
        };
        minified(w, t2, 0u, 14u);
        p.v_mov_b32(h, 128u), p.v_mov_b32(z, 128u);
        if (g.dims >= 2u) minified(h, t2, 14u, 14u);
        if (ins.target == S::TexTarget::k3D) minified(z, t4, 0u, 13u);
        if (g.layer != kNoComp) {
            const uint8_t l = g.dims == 1u ? h : z; // 1D arrays report layers in y
            p.v_bfe_u32(l, t5, ic(13u), ic(13u));
            p.v_bfe_u32(t, t5, ic(0u), ic(13u));
            p.v_sub_i32(l, static_cast<uint16_t>(256u + l), t);
            p.v_add_i32(l, ic(1u), l);
            if (g.cube) { // faces / 6 = mulhi(faces, 0xAAAAAAAB) >> 2
                p.v_mov_imm32(t, 0xAAAAAAABu);
                p.v_mul_hi_u32(l, static_cast<uint16_t>(256u + l), static_cast<uint16_t>(256u + t));
                p.v_lshrrev_b32(l, ic(2u), l);
            }
        }
        p.v_bfe_u32(n, t3, ic(16u), ic(4u)); // LAST_LEVEL
        p.v_bfe_u32(t, t3, ic(12u), ic(4u));
        p.v_sub_i32(n, static_cast<uint16_t>(256u + n), t);
        p.v_add_i32(n, ic(1u), n);
        store_dst(ins.dst, dst_v, kVTmp, false);
        return true;
    }

    bool emit_inst(const S::Inst& ins) {
        const S::OpInfo& info = S::op_info(ins.op);
        const bool is_f = (info.cls == S::OpClass::kF);

        switch (ins.op) {
            case S::Op::kNop:
                return true;

            case S::Op::kMov: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, ins.src[0].neg || ins.src[0].abs || ins.dst.sat)) return false;
                store_dst(ins.dst, dst_v, kVScr0, ins.dst.sat);
                return true;
            }

            case S::Op::kSel: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, false)) return false;
                if (!load_src(ins.src[1], kVScr1, false)) return false;
                if (!load_src(ins.src[2], kVScr2, false)) return false;
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (((ins.dst.mask >> c) & 1u) == 0u) continue;
                    p.v_cmp_u32(5u, 128u, static_cast<uint8_t>(kVScr0 + c)); // VCC = (s0 != 0)
                    p.v_cndmask_b32(static_cast<uint8_t>(kVTmp + c),
                                    static_cast<uint16_t>(256u + kVScr2 + c),
                                    static_cast<uint8_t>(kVScr1 + c));
                }
                store_dst(ins.dst, dst_v, kVTmp, ins.dst.sat);
                return true;
            }

            case S::Op::kAdd:
            case S::Op::kMul:
            case S::Op::kMin:
            case S::Op::kMax:
            case S::Op::kDiv:
            case S::Op::kPow: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, true)) return false;
                if (!load_src(ins.src[1], kVScr1, true)) return false;
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (((ins.dst.mask >> c) & 1u) == 0u) continue;
                    const uint8_t d = static_cast<uint8_t>(kVTmp + c);
                    const uint16_t s0 = static_cast<uint16_t>(256u + kVScr0 + c);
                    const uint8_t s1 = static_cast<uint8_t>(kVScr1 + c);
                    if (ins.op == S::Op::kAdd)      p.v_add_f32(d, s0, s1);
                    else if (ins.op == S::Op::kMul) p.v_mul_f32(d, s0, s1);
                    else if (ins.op == S::Op::kMin) p.v_min_f32(d, s0, s1);
                    else if (ins.op == S::Op::kMax) p.v_max_f32(d, s0, s1);
                    else if (ins.op == S::Op::kDiv) {
                        p.v_rcp_f32(d, static_cast<uint16_t>(256u + s1));
                        p.v_mul_f32(d, s0, d);
                    } else { // Pow(a, b) = exp2(b * log2(a))
                        p.v_log_f32(d, s0);
                        p.v_mul_f32(d, static_cast<uint16_t>(256u + d), s1);
                        p.v_exp_f32(d, static_cast<uint16_t>(256u + d));
                    }
                }
                store_dst(ins.dst, dst_v, kVTmp, true);
                return true;
            }

            case S::Op::kMad: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, true)) return false;
                if (!load_src(ins.src[1], kVScr1, true)) return false;
                if (!load_src(ins.src[2], kVScr2, true)) return false;
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (((ins.dst.mask >> c) & 1u) == 0u) continue;
                    const uint8_t d = static_cast<uint8_t>(kVTmp + c);
                    p.v_mov_b32(d, static_cast<uint16_t>(256u + kVScr2 + c));
                    p.v_mac_f32(d, static_cast<uint16_t>(256u + kVScr0 + c),
                                static_cast<uint8_t>(kVScr1 + c));
                }
                store_dst(ins.dst, dst_v, kVTmp, true);
                return true;
            }

            case S::Op::kDp2:
            case S::Op::kDp3:
            case S::Op::kDp4: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, true)) return false;
                if (!load_src(ins.src[1], kVScr1, true)) return false;
                const uint8_t n = (ins.op == S::Op::kDp2) ? 2u : (ins.op == S::Op::kDp3) ? 3u : 4u;
                p.v_mul_f32(kVTmp, static_cast<uint16_t>(256u + kVScr0), kVScr1);
                for (uint8_t k = 1u; k < n; ++k) {
                    p.v_mac_f32(kVTmp, static_cast<uint16_t>(256u + kVScr0 + k),
                                static_cast<uint8_t>(kVScr1 + k));
                }
                for (uint8_t c = 1u; c < 4u; ++c) {
                    p.v_mov_b32(static_cast<uint8_t>(kVTmp + c), static_cast<uint16_t>(256u + kVTmp));
                }
                store_dst(ins.dst, dst_v, kVTmp, true);
                return true;
            }

            case S::Op::kRcp:
            case S::Op::kRsq:
            case S::Op::kSqrt:
            case S::Op::kExp2:
            case S::Op::kLog2:
            case S::Op::kSin:
            case S::Op::kCos:
            case S::Op::kFloor:
            case S::Op::kCeil:
            case S::Op::kFract:
            case S::Op::kTrunc:
            case S::Op::kRound:
            case S::Op::kSign: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, true)) return false;
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (((ins.dst.mask >> c) & 1u) == 0u) continue;
                    const uint8_t d = static_cast<uint8_t>(kVTmp + c);
                    const uint16_t s0 = static_cast<uint16_t>(256u + kVScr0 + c);
                    switch (ins.op) {
                        case S::Op::kRcp:   p.v_rcp_f32(d, s0); break;
                        case S::Op::kRsq:   p.v_rsq_f32(d, s0); break;
                        case S::Op::kSqrt:  p.v_sqrt_f32(d, s0); break;
                        case S::Op::kExp2:  p.v_exp_f32(d, s0); break;
                        case S::Op::kLog2:  p.v_log_f32(d, s0); break;
                        case S::Op::kFloor: p.v_floor_f32(d, s0); break;
                        case S::Op::kCeil:  p.v_ceil_f32(d, s0); break;
                        case S::Op::kFract: p.v_fract_f32(d, s0); break;
                        case S::Op::kTrunc: p.v_trunc_f32(d, s0); break;
                        case S::Op::kRound: p.v_rndne_f32(d, s0); break;
                        case S::Op::kSin:
                        case S::Op::kCos: {
                            // GCN v_sin/v_cos take cycles (radians / 2pi)
                            p.v_mul_f32(d, 255u, static_cast<uint8_t>(kVScr0 + c));
                            p.emit(f32_bits(0.15915494309189535f)); // 1 / (2 * pi)
                            if (ins.op == S::Op::kSin) p.v_sin_f32(d, static_cast<uint16_t>(256u + d));
                            else                       p.v_cos_f32(d, static_cast<uint16_t>(256u + d));
                            break;
                        }
                        case S::Op::kSign: {
                            // (x > 0 ? 1.0 : 0.0) - (x < 0 ? 1.0 : 0.0)
                            p.v_mov_b32(kVScr1, 242u); // 1.0
                            p.v_mov_b32(kVScr2, 128u); // 0.0
                            p.v_cmp_f32(4u /*GT*/, s0, kVScr2); // x > 0
                            p.v_cndmask_b32(d, 128u, kVScr1);   // pos = 1 or 0
                            p.v_cmp_f32(1u /*LT*/, s0, kVScr2); // x < 0
                            p.v_cndmask_b32(kVScr2, 128u, kVScr1);
                            p.v_sub_f32(d, static_cast<uint16_t>(256u + d), kVScr2);
                            break;
                        }
                        default: break;
                    }
                }
                store_dst(ins.dst, dst_v, kVTmp, true);
                return true;
            }

            case S::Op::kSlt:
            case S::Op::kSle:
            case S::Op::kSeq:
            case S::Op::kSne:
            case S::Op::kSge:
            case S::Op::kSgt:
            case S::Op::kILt:
            case S::Op::kIGe:
            case S::Op::kIEq:
            case S::Op::kINe:
            case S::Op::kULt:
            case S::Op::kUGe: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, is_f)) return false;
                if (!load_src(ins.src[1], kVScr1, is_f)) return false;
                p.v_mov_imm32(kVScr2, 0xFFFFFFFFu);
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (((ins.dst.mask >> c) & 1u) == 0u) continue;
                    const uint16_t s0 = static_cast<uint16_t>(256u + kVScr0 + c);
                    const uint8_t s1 = static_cast<uint8_t>(kVScr1 + c);
                    switch (ins.op) {
                        case S::Op::kSlt: p.v_cmp_f32(1u, s0, s1); break;
                        case S::Op::kSeq: p.v_cmp_f32(2u, s0, s1); break;
                        case S::Op::kSle: p.v_cmp_f32(3u, s0, s1); break;
                        case S::Op::kSgt: p.v_cmp_f32(4u, s0, s1); break;
                        case S::Op::kSne: p.v_cmp_f32(5u, s0, s1); break;
                        case S::Op::kSge: p.v_cmp_f32(6u, s0, s1); break;
                        case S::Op::kILt: p.v_cmp_i32(1u, s0, s1); break;
                        case S::Op::kIEq: p.v_cmp_i32(2u, s0, s1); break;
                        case S::Op::kINe: p.v_cmp_i32(5u, s0, s1); break;
                        case S::Op::kIGe: p.v_cmp_i32(6u, s0, s1); break;
                        case S::Op::kULt: p.v_cmp_u32(1u, s0, s1); break;
                        case S::Op::kUGe: p.v_cmp_u32(6u, s0, s1); break;
                        default: break;
                    }
                    p.v_cndmask_b32(static_cast<uint8_t>(kVTmp + c), 128u, kVScr2);
                }
                store_dst(ins.dst, dst_v, kVTmp, false);
                return true;
            }

            case S::Op::kIAdd:
            case S::Op::kISub:
            case S::Op::kIMul:
            case S::Op::kIMin:
            case S::Op::kIMax:
            case S::Op::kUMin:
            case S::Op::kUMax:
            case S::Op::kShl:
            case S::Op::kIShr:
            case S::Op::kUShr:
            case S::Op::kAnd:
            case S::Op::kOr:
            case S::Op::kXor: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, false)) return false;
                if (!load_src(ins.src[1], kVScr1, false)) return false;
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (((ins.dst.mask >> c) & 1u) == 0u) continue;
                    const uint8_t d = static_cast<uint8_t>(kVTmp + c);
                    const uint16_t s0 = static_cast<uint16_t>(256u + kVScr0 + c);
                    const uint8_t s1 = static_cast<uint8_t>(kVScr1 + c);
                    const uint16_t s1_9 = static_cast<uint16_t>(256u + s1);
                    const uint8_t s0_v = static_cast<uint8_t>(kVScr0 + c);
                    switch (ins.op) {
                        case S::Op::kIAdd: p.v_add_i32(d, s0, s1); break;
                        case S::Op::kISub: p.v_sub_i32(d, s0, s1); break;
                        case S::Op::kIMul: p.v_mul_lo_u32(d, s0, s1_9); break;
                        case S::Op::kIMin: p.v_min_i32(d, s0, s1); break;
                        case S::Op::kIMax: p.v_max_i32(d, s0, s1); break;
                        case S::Op::kUMin: p.v_min_u32(d, s0, s1); break;
                        case S::Op::kUMax: p.v_max_u32(d, s0, s1); break;
                        case S::Op::kShl:  p.v_lshlrev_b32(d, s1_9, s0_v); break;
                        case S::Op::kIShr: p.v_ashrrev_i32(d, s1_9, s0_v); break;
                        case S::Op::kUShr: p.v_lshrrev_b32(d, s1_9, s0_v); break;
                        case S::Op::kAnd:  p.v_and_b32(d, s0, s1); break;
                        case S::Op::kOr:   p.v_or_b32(d, s0, s1); break;
                        case S::Op::kXor:  p.v_xor_b32(d, s0, s1); break;
                        default: break;
                    }
                }
                store_dst(ins.dst, dst_v, kVTmp, false);
                return true;
            }

            case S::Op::kINeg:
            case S::Op::kIAbs:
            case S::Op::kNot:
            case S::Op::kI2F:
            case S::Op::kU2F:
            case S::Op::kF2I:
            case S::Op::kF2U: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, false)) return false;
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (((ins.dst.mask >> c) & 1u) == 0u) continue;
                    const uint8_t d = static_cast<uint8_t>(kVTmp + c);
                    const uint8_t sv = static_cast<uint8_t>(kVScr0 + c);
                    const uint16_t s0 = static_cast<uint16_t>(256u + sv);
                    switch (ins.op) {
                        case S::Op::kINeg: p.v_sub_i32(d, 128u, sv); break;
                        case S::Op::kIAbs:
                            p.v_sub_i32(kVScr1, 128u, sv);
                            p.v_max_i32(d, s0, kVScr1);
                            break;
                        case S::Op::kNot: p.v_not_b32(d, s0); break;
                        case S::Op::kI2F: p.v_cvt_f32_i32(d, s0); break;
                        case S::Op::kU2F: p.v_cvt_f32_u32(d, s0); break;
                        case S::Op::kF2I: p.v_cvt_i32_f32(d, s0); break;
                        case S::Op::kF2U: p.v_cvt_u32_f32(d, s0); break;
                        default: break;
                    }
                }
                store_dst(ins.dst, dst_v, kVTmp, ins.op == S::Op::kI2F || ins.op == S::Op::kU2F);
                return true;
            }

            case S::Op::kDdx:
            case S::Op::kDdy: {
                if (is_vs()) return false;
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, true)) return false;
                const uint16_t lo_swz = (ins.op == S::Op::kDdx) ? 0x80A0u : 0x8044u;
                const uint16_t hi_swz = (ins.op == S::Op::kDdx) ? 0x80F5u : 0x80EEu;
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (!((ins.dst.mask >> c) & 1u)) continue;
                    const uint8_t sv = static_cast<uint8_t>(kVScr0 + c);
                    const uint8_t v_lo = static_cast<uint8_t>(kVScr1 + c);
                    const uint8_t v_hi = static_cast<uint8_t>(kVScr2 + c);
                    p.ds_swizzle_b32(v_lo, sv, lo_swz);
                    p.ds_swizzle_b32(v_hi, sv, hi_swz);
                }
                p.s_waitcnt(15u, 7u, 0u);
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (!((ins.dst.mask >> c) & 1u)) continue;
                    p.v_sub_f32(static_cast<uint8_t>(kVTmp + c),
                                static_cast<uint16_t>(256u + kVScr2 + c),
                                static_cast<uint8_t>(kVScr1 + c));
                }
                store_dst(ins.dst, dst_v, kVTmp, true);
                return true;
            }

            case S::Op::kIDiv:
            case S::Op::kUDiv:
            case S::Op::kIMod:
            case S::Op::kUMod: {
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, false)) return false;
                if (!load_src(ins.src[1], kVScr1, false)) return false;
                const bool is_signed = (ins.op == S::Op::kIDiv || ins.op == S::Op::kIMod);
                const bool is_mod    = (ins.op == S::Op::kIMod || ins.op == S::Op::kUMod);
                for (uint8_t c = 0u; c < 4u; ++c) {
                    if (!((ins.dst.mask >> c) & 1u)) continue;
                    const uint8_t va = static_cast<uint8_t>(kVScr0 + c);
                    const uint8_t vb = static_cast<uint8_t>(kVScr1 + c);
                    const uint8_t vq = static_cast<uint8_t>(kVTmp + c);
                    const uint8_t v_ua = kVScr2;
                    const uint8_t v_ub = static_cast<uint8_t>(kVScr2 + 1u);
                    const uint8_t v_p  = static_cast<uint8_t>(kVScr2 + 2u);
                    const uint8_t v_r  = static_cast<uint8_t>(kVScr2 + 3u);
                    if (is_signed) {
                        p.v_sub_i32(v_p, 128u, va);
                        p.v_max_i32(v_ua, static_cast<uint16_t>(256u + va), v_p);
                        p.v_sub_i32(v_p, 128u, vb);
                        p.v_max_i32(v_ub, static_cast<uint16_t>(256u + vb), v_p);
                    } else {
                        p.v_mov_b32(v_ua, static_cast<uint16_t>(256u + va));
                        p.v_mov_b32(v_ub, static_cast<uint16_t>(256u + vb));
                    }
                    // q = u32(f32(ua) * rcp(f32(ub)))
                    p.v_cvt_f32_u32(v_p, static_cast<uint16_t>(256u + v_ub));
                    p.v_rcp_f32(v_p, static_cast<uint16_t>(256u + v_p));
                    p.v_cvt_f32_u32(v_r, static_cast<uint16_t>(256u + v_ua));
                    p.v_mul_f32(v_r, static_cast<uint16_t>(256u + v_r), v_p);
                    p.v_cvt_u32_f32(vq, static_cast<uint16_t>(256u + v_r));
                    // Refine: p = q * ub; if (p > ua) { q -= 1; p -= ub; }
                    p.v_mul_lo_u32(v_p, static_cast<uint16_t>(256u + vq), static_cast<uint16_t>(256u + v_ub));
                    p.v_cmp_u32(4u /*GT*/, static_cast<uint16_t>(256u + v_p), v_ua);
                    p.v_sub_i32(v_r, static_cast<uint16_t>(256u + vq), 129u /*1*/);
                    p.v_cndmask_b32(vq, static_cast<uint16_t>(256u + vq), v_r);
                    p.v_sub_i32(v_r, static_cast<uint16_t>(256u + v_p), v_ub);
                    p.v_cndmask_b32(v_p, static_cast<uint16_t>(256u + v_p), v_r);
                    // r = ua - p; if (r >= ub) { q += 1; r -= ub; }
                    p.v_sub_i32(v_r, static_cast<uint16_t>(256u + v_ua), v_p);
                    p.v_cmp_u32(6u /*GE*/, static_cast<uint16_t>(256u + v_r), v_ub);
                    p.v_add_i32(v_p, 129u /*1*/, vq);
                    p.v_cndmask_b32(vq, static_cast<uint16_t>(256u + vq), v_p);
                    p.v_sub_i32(v_p, static_cast<uint16_t>(256u + v_r), v_ub);
                    p.v_cndmask_b32(v_r, static_cast<uint16_t>(256u + v_r), v_p);
                    if (is_mod) p.v_mov_b32(vq, static_cast<uint16_t>(256u + v_r));
                    if (is_signed) {
                        if (is_mod) {
                            p.v_cmp_i32(1u /*LT*/, static_cast<uint16_t>(256u + va), 128u);
                        } else {
                            p.v_xor_b32(v_p, static_cast<uint16_t>(256u + va), vb);
                            p.v_cmp_i32(1u /*LT*/, static_cast<uint16_t>(256u + v_p), 128u);
                        }
                        p.v_sub_i32(v_p, 128u, vq);
                        p.v_cndmask_b32(vq, static_cast<uint16_t>(256u + vq), v_p);
                    }
                    // Div-by-zero -> 0 per IR spec
                    p.v_cmp_u32(2u /*EQ*/, 128u, vb);
                    p.v_cndmask_b32(vq, static_cast<uint16_t>(256u + vq), 128u);
                }
                store_dst(ins.dst, dst_v, kVTmp, false);
                return true;
            }

            case S::Op::kTex:
            case S::Op::kTxp:
            case S::Op::kTxl:
            case S::Op::kTxb:
                return emit_sample(ins);
            case S::Op::kTg4:
            case S::Op::kLodq: {
                // IMAGE_GATHER4_LZ / _C_LZ (base level, dmask selects the component) and IMAGE_GET_LOD (aco_opcodes.py)
                const bool gather = ins.op == S::Op::kTg4;
                const bool is_sh2d = ins.target == S::TexTarget::kShadow2D;
                const bool ok_t = gather ? ins.target == S::TexTarget::k2D || is_sh2d
                                         : ins.target == S::TexTarget::k1D || ins.target == S::TexTarget::k2D ||
                                               ins.target == S::TexTarget::k3D;
                if (!ok_t || ins.unit >= kMaxPipeUnits) return false;
                for (const S::Sampler& sp : ir.samplers)
                    if (sp.unit == ins.unit && sp.ret != S::TexRet::kFloat) return false; // GFX6-8 integer gather needs a workaround
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, false)) return false;
                meta.tex_mask |= (1u << ins.unit);
                const uint8_t sbase = is_vs() ? 4u : 0u;
                const uint8_t dw_off = static_cast<uint8_t>(ins.unit * 12u);
                p.s_load_dwords(3u, s_tdesc, sbase, dw_off);
                p.s_load_dwords(2u, s_sdesc, sbase, static_cast<uint8_t>(dw_off + 8u));
                p.s_waitcnt(15u, 7u, 0u);
                if (!gather) {
                    p.mimg_sample_op(0x60u /*IMAGE_GET_LOD*/, kVTmp, kVScr0, s_tdesc, s_sdesc, 0x3u);
                } else if (is_sh2d) {
                    // (u, v, ref_z) -> (ref_z, u, v)
                    p.v_mov_b32(kVScr2, static_cast<uint16_t>(256u + kVScr0 + 2u));
                    p.v_mov_b32(static_cast<uint8_t>(kVScr0 + 2u), static_cast<uint16_t>(256u + kVScr0 + 1u));
                    p.v_mov_b32(static_cast<uint8_t>(kVScr0 + 1u), static_cast<uint16_t>(256u + kVScr0));
                    p.v_mov_b32(kVScr0, static_cast<uint16_t>(256u + kVScr2));
                    p.mimg_sample_op(0x4fu /*IMAGE_GATHER4_C_LZ*/, kVTmp, kVScr0, s_tdesc, s_sdesc, 0x1u);
                } else {
                    if (ins.src[1].index * 4u + 3u >= ir.imm.size()) return false;
                    const uint32_t comp = ir.imm[ins.src[1].index * 4u + S::swz_comp(ins.src[1].swizzle, 0)] & 3u;
                    p.mimg_sample_op(0x47u /*IMAGE_GATHER4_LZ*/, kVTmp, kVScr0, s_tdesc, s_sdesc, static_cast<uint8_t>(1u << comp));
                }
                p.s_waitcnt(0u, 7u, 15u);
                if (!gather) p.v_mov_b32(static_cast<uint8_t>(kVTmp + 2u), 128u), p.v_mov_b32(static_cast<uint8_t>(kVTmp + 3u), 128u);
                store_dst(ins.dst, dst_v, kVTmp, true);
                return true;
            }

            case S::Op::kTxf:
                return emit_fetch(ins);

            case S::Op::kTxs:
                return emit_size(ins);

            case S::Op::kTxd: {
                if (ins.target != S::TexTarget::k2D || ins.unit >= kMaxPipeUnits) return false;
                uint8_t dst_v = 0;
                if (!resolve_dst(ins.dst, &dst_v)) return false;
                if (!load_src(ins.src[0], kVScr0, false)) return false;
                if (!load_src(ins.src[1], kVScr1, false)) return false;
                if (!load_src(ins.src[2], kVScr2, false)) return false;
                meta.tex_mask |= (1u << ins.unit);
                const uint8_t sbase = is_vs() ? 4u : 0u;
                const uint8_t dw_off = static_cast<uint8_t>(ins.unit * 12u);
                p.s_load_dwords(3u, s_tdesc, sbase, dw_off);
                p.s_load_dwords(2u, s_sdesc, sbase, static_cast<uint8_t>(dw_off + 8u));
                p.s_waitcnt(15u, 7u, 0u);
                // Pack (ddx.x, ddx.y, ddy.x, ddy.y, u, v) into kVScr1..kVScr1+5 (v12..v17)
                // Save u, v in kVTmp+0..1 first
                p.v_mov_b32(kVTmp, static_cast<uint16_t>(256u + kVScr0));
                p.v_mov_b32(static_cast<uint8_t>(kVTmp + 1u), static_cast<uint16_t>(256u + kVScr0 + 1u));
                // v12=ddx.x, v13=ddx.y (already in kVScr1+0..1), v14=ddy.x, v15=ddy.y, v16=u, v17=v
                p.v_mov_b32(static_cast<uint8_t>(kVScr1 + 2u), static_cast<uint16_t>(256u + kVScr2));
                p.v_mov_b32(static_cast<uint8_t>(kVScr1 + 3u), static_cast<uint16_t>(256u + kVScr2 + 1u));
                p.v_mov_b32(kVScr2, static_cast<uint16_t>(256u + kVTmp));
                p.v_mov_b32(static_cast<uint8_t>(kVScr2 + 1u), static_cast<uint16_t>(256u + kVTmp + 1u));
                p.mimg_sample_op(34u /*IMAGE_SAMPLE_D*/, kVTmp, kVScr1, s_tdesc, s_sdesc, 0xFu);
                p.s_waitcnt(0u, 7u, 15u);
                store_dst(ins.dst, dst_v, kVTmp, true);
                return true;
            }

            case S::Op::kKill: {
                if (is_vs()) return false;
                meta.uses_kill = true;
                has_kill_or_ret = true;
                if (ins.src[0].file == S::File::kNone) {
                    p.s_andn2_b64(s_live, s_live, 126u); // s_live &= ~EXEC
                    p.s_andn2_b64(s_run, s_run, 126u);   // s_run  &= ~EXEC
                    p.s_mov_b64(126u, 128u);             // EXEC = 0
                } else {
                    if (!load_src(ins.src[0], kVScr0, false)) return false;
                    p.v_cmp_u32(5u /*NE*/, 128u, kVScr0); // VCC = (s0.x != 0)
                    p.s_andn2_b64(126u, 126u, 106u);      // EXEC &= ~VCC
                    p.s_andn2_b64(s_live, s_live, 106u);  // s_live &= ~VCC
                    p.s_andn2_b64(s_run, s_run, 106u);    // s_run  &= ~VCC
                }
                return true;
            }

            case S::Op::kIf: {
                if (cf_sp >= kMaxCfDepth) return false;
                if (!load_src(ins.src[0], kVScr0, false)) return false;
                const uint8_t s_save = static_cast<uint8_t>(s_cf_base + cf_sp * 2u);
                ++cf_sp;
                p.s_mov_b64(s_save, 126u);
                p.v_cmp_u32(5u /*NE*/, 128u, kVScr0);
                p.s_and_b64(126u, 126u, 106u);
                return true;
            }

            case S::Op::kElse: {
                if (cf_sp == 0u) return false;
                const uint8_t s_save = static_cast<uint8_t>(s_cf_base + (cf_sp - 1u) * 2u);
                p.s_xor_b64(126u, 126u, s_save);
                p.s_and_b64(126u, 126u, s_run);
                if (lp_sp > 0u) {
                    const LoopFrame& lf = loops[lp_sp - 1u];
                    p.s_and_b64(126u, 126u, lf.s_active);
                    p.s_andn2_b64(126u, 126u, lf.s_cont);
                }
                return true;
            }

            case S::Op::kEndIf: {
                if (cf_sp == 0u) return false;
                --cf_sp;
                const uint8_t s_save = static_cast<uint8_t>(s_cf_base + cf_sp * 2u);
                p.s_and_b64(126u, s_save, s_run);
                if (lp_sp > 0u) {
                    const LoopFrame& lf = loops[lp_sp - 1u];
                    p.s_and_b64(126u, 126u, lf.s_active);
                    p.s_andn2_b64(126u, 126u, lf.s_cont);
                }
                return true;
            }

            case S::Op::kLoop: {
                if (lp_sp >= kMaxLoopDepth) return false;
                LoopFrame& lf = loops[lp_sp];
                lf.s_saved  = static_cast<uint8_t>(s_lp_base + lp_sp * 6u);
                lf.s_active = static_cast<uint8_t>(lf.s_saved + 2u);
                lf.s_cont   = static_cast<uint8_t>(lf.s_saved + 4u);
                ++lp_sp;
                p.s_mov_b64(lf.s_saved, 126u);  // saved_exec = EXEC
                p.s_mov_b64(lf.s_active, 126u); // active_exec = EXEC
                p.s_mov_b64(lf.s_cont, 128u);   // cont_exec = 0
                lf.header_pos = p.count;
                lf.exit_br = p.s_cbranch_execz();
                return true;
            }

            case S::Op::kBreak: {
                if (lp_sp == 0u) return false;
                const LoopFrame& lf = loops[lp_sp - 1u];
                p.s_andn2_b64(lf.s_active, lf.s_active, 126u); // active &= ~EXEC
                p.s_mov_b64(126u, 128u);                       // EXEC = 0
                return true;
            }

            case S::Op::kCont: {
                if (lp_sp == 0u) return false;
                const LoopFrame& lf = loops[lp_sp - 1u];
                p.s_or_b64(lf.s_cont, lf.s_cont, 126u); // cont |= EXEC
                p.s_mov_b64(126u, 128u);                // EXEC = 0
                return true;
            }

            case S::Op::kEndLoop: {
                if (lp_sp == 0u) return false;
                --lp_sp;
                const LoopFrame& lf = loops[lp_sp];
                p.s_or_b64(126u, 126u, lf.s_cont);        // EXEC |= cont
                p.s_and_b64(126u, 126u, lf.s_active);     // EXEC &= active
                p.s_and_b64(126u, 126u, s_run);           // EXEC &= s_run
                p.s_mov_b64(lf.s_cont, 128u);             // cont = 0
                const uint32_t br_back = p.s_branch();
                p.patch_branch(br_back, lf.header_pos);
                p.patch_branch(lf.exit_br, p.count);
                p.s_and_b64(126u, lf.s_saved, s_run);     // restore EXEC & s_run
                return true;
            }

            case S::Op::kRet: {
                has_kill_or_ret = true;
                p.s_andn2_b64(s_run, s_run, 126u); // s_run &= ~EXEC
                p.s_mov_b64(126u, 128u);           // EXEC = 0
                return true;
            }

            default:
                return false;
        }
    }
};

} // namespace

bool gcn_compile_pipe_shader(GcnGen gen, const gpu::shader::Module& ir,
                             GcnShaderProg& out_prog, GcnPipeShader& out_meta,
                             GcnCgOpts opts) {
    out_prog = GcnShaderProg{};
    out_prog.gen = gen;
    out_meta = GcnPipeShader{};
    out_meta.stage = ir.stage;
    out_meta.color0_all = (ir.stage == S::Stage::kFragment && ir.color0_all);
    out_meta.exp_f32 = opts.exp_f32;

    const uint32_t n_in = static_cast<uint32_t>(ir.inputs.size());
    const uint32_t n_out = static_cast<uint32_t>(ir.outputs.size());
    const uint32_t n_tmp = ir.temps;
    if (n_in > 24u || n_out > 24u || n_tmp > 32u) return false;

    const uint32_t total_vgprs = kVFiles + (n_in + n_out + n_tmp) * 4u;
    if (total_vgprs > 252u) return false;

    CgCtx ctx{out_prog, out_meta, ir};
    ctx.in_base  = kVFiles;
    ctx.out_base = static_cast<uint8_t>(kVFiles + n_in * 4u);
    ctx.tmp_base = static_cast<uint8_t>(kVFiles + (n_in + n_out) * 4u);

    if (ir.stage == S::Stage::kVertex) {
        // VS User SGPRs: s[0:1]=vtab, s[2:3]=vs_cb, s[4:5]=vs_tex, s[6]=base_instance
        ctx.s_vdesc = 8u;
        ctx.s_tdesc = 8u;
        ctx.s_sdesc = 16u;
        ctx.s_cf_base = 20u;
        ctx.s_lp_base = 36u;
        out_meta.num_sgprs = 64u;
        out_prog.s_mov_b64(ctx.s_live, 126u);
        out_prog.s_mov_b64(ctx.s_run, 126u);

        // Prologue: fetch all declared vertex attributes into in_base[i]
        for (uint32_t i = 0u; i < n_in; ++i) {
            const S::Io& in = ir.inputs[i];
            const uint8_t vdst = ctx.file_vgpr(S::File::kInput, i);
            if (in.sem == S::Sem::kVertexId) {
                out_prog.v_mov_b32(vdst, 256u + 0u);
                out_prog.v_mov_b32(static_cast<uint8_t>(vdst + 1u), 128u);
                out_prog.v_mov_b32(static_cast<uint8_t>(vdst + 2u), 128u);
                out_prog.v_mov_b32(static_cast<uint8_t>(vdst + 3u), 128u);
                continue;
            }
            if (in.sem == S::Sem::kInstanceId) {
                out_meta.uses_instance_id = true;
                // With SPI_SHADER_PGM_RSRC1_VS.VGPR_COMP_CNT = 3, INSTANCE_ID is in v3; add base_instance (s6)
                out_prog.v_add_i32(vdst, 6u, 3u);
                out_prog.v_mov_b32(static_cast<uint8_t>(vdst + 1u), 128u);
                out_prog.v_mov_b32(static_cast<uint8_t>(vdst + 2u), 128u);
                out_prog.v_mov_b32(static_cast<uint8_t>(vdst + 3u), 128u);
                continue;
            }
            if (in.sem != S::Sem::kGeneric || in.index >= 16u) return false;
            out_meta.attrib_mask |= (1u << in.index);
            // Load V# for attribute location `in.index` from USER_DATA_0..1 (s[0:1])
            out_prog.s_load_dwords(2u, ctx.s_vdesc, 0u, static_cast<uint8_t>(in.index * 4u));
            out_prog.s_waitcnt(15u, 7u, 0u);
            // BUFFER_LOAD_FORMAT_XYZW (op = 3), idxen = true, vaddr = v0 (VERTEX_ID)
            out_prog.mubuf_load(3u, vdst, 0u, ctx.s_vdesc, 0u, true, false);
            out_prog.s_waitcnt(0u, 7u, 15u);
        }
    } else {
        ctx.s_vdesc = 8u;
        ctx.s_tdesc = 8u;
        ctx.s_sdesc = 16u;
        ctx.s_cf_base = 20u;
        ctx.s_lp_base = 36u;
        out_meta.num_sgprs = 64u;

        // Check if FragCoord / FrontFace are used (affects SPI_PS_INPUT_ENA)
        for (uint32_t i = 0u; i < n_in; ++i) {
            if (ir.inputs[i].sem == S::Sem::kFragCoord) out_meta.uses_frag_coord = true;
            if (ir.inputs[i].sem == S::Sem::kFrontFace) out_meta.uses_front_face = true;
        }

        // Prologue: M0 = s6 (SPI prim_mask), save entry EXEC, WQM for texture derivatives
        out_prog.s_mov_b32(124u, 6u);
        out_prog.s_wqm_b64(126u, 126u);
        out_prog.s_mov_b64(ctx.s_live, 126u);
        out_prog.s_mov_b64(ctx.s_run, 126u);

        uint32_t param_slot = 0u;
        for (uint32_t i = 0u; i < n_in; ++i) {
            const S::Io& in = ir.inputs[i];
            const uint8_t vdst = ctx.file_vgpr(S::File::kInput, i);
            if (in.sem == S::Sem::kFragCoord) {
                // Hardware delivers pos.x..pos.w in v2..v5 when POS_X/Y/Z/W_FLOAT_ENA set
                for (uint8_t c = 0u; c < 4u; ++c) {
                    out_prog.v_mov_b32(static_cast<uint8_t>(vdst + c), static_cast<uint16_t>(256u + 2u + c));
                }
                continue;
            }
            if (in.sem == S::Sem::kFrontFace) {
                // Hardware delivers FRONT_FACE right after POS_X/Y/Z/W (v6 if FragCoord, else v2)
                const uint8_t ff_v = out_meta.uses_frag_coord ? 6u : 2u;
                out_prog.v_cmp_u32(5u /*NE*/, 128u, ff_v);
                out_prog.v_cndmask_b32(vdst, 128u, 193u /*-1 = true*/);
                out_prog.v_mov_b32(static_cast<uint8_t>(vdst + 1u), 128u);
                out_prog.v_mov_b32(static_cast<uint8_t>(vdst + 2u), 128u);
                out_prog.v_mov_b32(static_cast<uint8_t>(vdst + 3u), 128u);
                continue;
            }
            if (in.sem == S::Sem::kGeneric || in.sem == S::Sem::kColor ||
                in.sem == S::Sem::kTexCoord || in.sem == S::Sem::kFog) {
                if (param_slot >= 16u) return false;
                out_meta.varyings[param_slot] = {in.sem, in.index, in.interp};
                if (in.interp == S::Interp::kFlat) {
                    out_prog.v_interp_flat4(vdst, static_cast<uint8_t>(param_slot));
                } else {
                    out_prog.v_interp_attr4(vdst, static_cast<uint8_t>(param_slot), 0u, 1u);
                }
                ++param_slot;
                continue;
            }
            return false; // unsupported FS input semantic (e.g. kFrontFace / kPointCoord)
        }
        out_meta.num_params = param_slot;
    }

    // Emit body instructions
    const size_t n_inst = ir.code.size();
    for (size_t i = 0u; i < n_inst; ++i) {
        const S::Inst& ins = ir.code[i];
        if (ins.op == S::Op::kRet && i + 1u == n_inst) break;
        if (!ctx.emit_inst(ins)) return false;
        if (out_prog.overflow) return false;
    }
    if (ctx.cf_sp != 0u || ctx.lp_sp != 0u) return false;
    if (ctx.has_kill_or_ret) out_prog.s_mov_b64(126u, ctx.s_live);

    // Epilogue: exports
    if (ir.stage == S::Stage::kVertex) {
        int32_t pos_idx = -1;
        int32_t psize_idx = -1;
        int32_t clip_idx[2] = {-1, -1};
        uint32_t param_count = 0u;
        for (uint32_t i = 0u; i < n_out; ++i) {
            const S::Io& o = ir.outputs[i];
            if (o.sem == S::Sem::kPosition) {
                pos_idx = static_cast<int32_t>(i);
            } else if (o.sem == S::Sem::kPointSize) {
                psize_idx = static_cast<int32_t>(i);
                out_meta.writes_point_size = true;
            } else if (o.sem == S::Sem::kClipDist && o.index < 2u) {
                clip_idx[o.index] = static_cast<int32_t>(i);
                out_meta.clip_dist_mask |= static_cast<uint8_t>(0xFu << (o.index * 4u));
            } else if (o.sem == S::Sem::kGeneric || o.sem == S::Sem::kColor ||
                       o.sem == S::Sem::kTexCoord || o.sem == S::Sem::kFog) {
                if (param_count >= 16u) return false;
                out_meta.varyings[param_count] = {o.sem, o.index, o.interp};
                const uint8_t vo = ctx.file_vgpr(S::File::kOutput, i);
                out_prog.exp_out(static_cast<uint8_t>(32u + param_count),
                                 vo, static_cast<uint8_t>(vo + 1u),
                                 static_cast<uint8_t>(vo + 2u), static_cast<uint8_t>(vo + 3u),
                                 false, false, 0xFu, false);
                ++param_count;
            }
        }
        if (pos_idx < 0) return false;
        out_meta.num_params = param_count;
        if (psize_idx >= 0) {
            const uint8_t vps = ctx.file_vgpr(S::File::kOutput, static_cast<uint32_t>(psize_idx));
            out_prog.exp_out(13u /*POS1*/, vps, 0u, 0u, 0u, false, false, 0x1u, false);
        }
        for (uint32_t c = 0u; c < 2u; ++c) {
            if (clip_idx[c] >= 0) {
                const uint8_t vc = ctx.file_vgpr(S::File::kOutput, static_cast<uint32_t>(clip_idx[c]));
                out_prog.exp_out(static_cast<uint8_t>(14u + c) /*POS2/3*/, vc,
                                 static_cast<uint8_t>(vc + 1u), static_cast<uint8_t>(vc + 2u),
                                 static_cast<uint8_t>(vc + 3u), false, false, 0xFu, false);
            }
        }
        const uint8_t vp = ctx.file_vgpr(S::File::kOutput, static_cast<uint32_t>(pos_idx));
        out_prog.exp_out(12u /*POS0*/, vp, static_cast<uint8_t>(vp + 1u),
                         static_cast<uint8_t>(vp + 2u), static_cast<uint8_t>(vp + 3u),
                         true, false, 0xFu, false);
    } else {
        uint32_t mrt_idx[8]{};
        uint32_t mrt_cnt = 0u;
        int32_t depth_idx = -1;
        for (uint32_t i = 0u; i < n_out; ++i) {
            const S::Io& o = ir.outputs[i];
            if (o.sem == S::Sem::kColor && o.index < 8u) {
                out_meta.mrt_mask |= static_cast<uint8_t>(1u << o.index);
                mrt_idx[mrt_cnt++] = i;
            } else if (o.sem == S::Sem::kDepth) {
                depth_idx = static_cast<int32_t>(i);
                out_meta.writes_depth = true;
            }
        }
        auto emit_mrt = [&](uint8_t mrt, uint8_t vo, bool done) {
            if (opts.exp_f32) {
                out_prog.exp_out(mrt, vo, static_cast<uint8_t>(vo + 1u),
                                 static_cast<uint8_t>(vo + 2u), static_cast<uint8_t>(vo + 3u),
                                 done, true, 0xFu, false);
            } else {
                // Copy to kVTmp before packing in case color0_all broadcasts the same vo to multiple MRTs
                for (uint8_t c = 0u; c < 4u; ++c) {
                    out_prog.v_mov_b32(static_cast<uint8_t>(kVTmp + c), static_cast<uint16_t>(256u + vo + c));
                }
                out_prog.exp_mrt_fp16(mrt, kVTmp, static_cast<uint8_t>(kVTmp + 1u),
                                      static_cast<uint8_t>(kVTmp + 2u), static_cast<uint8_t>(kVTmp + 3u),
                                      done);
            }
        };
        if (depth_idx >= 0) {
            const uint8_t vz = ctx.file_vgpr(S::File::kOutput, static_cast<uint32_t>(depth_idx));
            const bool only_z = (mrt_cnt == 0u);
            out_prog.exp_out(8u /*MRZ*/, vz, 0u, 0u, 0u, only_z, true, 0x1u, false);
        }
        if (mrt_cnt == 0u) {
            if (depth_idx < 0) {
                // Depth-only / empty export (NULL target 9, done=true, vm=true)
                out_prog.exp_out(9u, 0u, 0u, 0u, 0u, true, true, 0u, false);
            }
        } else if (out_meta.color0_all && opts.rt_count > 1u) {
            const uint8_t vo = ctx.file_vgpr(S::File::kOutput, mrt_idx[0]);
            for (uint8_t rt = 0u; rt < opts.rt_count; ++rt) {
                emit_mrt(rt, vo, rt + 1u == opts.rt_count);
            }
        } else {
            for (uint32_t k = 0u; k < mrt_cnt; ++k) {
                const uint32_t oi = mrt_idx[k];
                const uint8_t mrt = ir.outputs[oi].index;
                const uint8_t vo = ctx.file_vgpr(S::File::kOutput, oi);
                emit_mrt(mrt, vo, k + 1u == mrt_cnt);
            }
        }
    }

    out_prog.s_endpgm();
    if (out_prog.overflow) return false;
    out_meta.num_vgprs = total_vgprs;
    return true;
}

} // namespace fb::gcn
