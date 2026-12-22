// Matrox M9x: Programmable VS & FS 64-bit dual-scalar shader compilers
// Ported from René Rebe's Mesa M9x drivers (m9_vs_compile.c, m9_fs_compile.c, m9_draw.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-m9x/m9x_internal.h"
#include "core/shader/ir.h"

namespace fb::m9x {

namespace {

// ---------------------------------------------------------------------------
// M9x shared 64-bit dual-scalar ISA (m9_vs_compile.h / m9_fs_compile.c)
// ---------------------------------------------------------------------------
constexpr uint32_t kNone     = 0x7Fu;
constexpr uint32_t kStopW0   = 0xFFFF801Cu;
constexpr uint32_t kStopW1   = 0xA01FC00Fu;
constexpr uint32_t kFsOutReg = 0x2Du; // Target 0 colour output

constexpr uint32_t kOpMov    = 0xA2803F00u;
constexpr uint32_t kOpMovK   = 0xA2803300u;
constexpr uint32_t kOpMulRK  = 0xA0200010u;
constexpr uint32_t kOpMulRR  = 0xAC200000u;
constexpr uint32_t kOpMadRKR = 0xA0400C00u;
constexpr uint32_t kOpAddRR  = 0xAC800C00u;
constexpr uint32_t kOpNeg    = 0xA2A03F00u;
constexpr uint32_t kOpFract  = 0xA2800F00u;
constexpr uint32_t kOpFloor  = 0xA2800CC0u;
constexpr uint32_t kOpCeil   = 0xA2800C00u;
constexpr uint32_t kOpMinMax = 0xA3200D50u;
constexpr uint32_t kOpSel    = 0xAF400C00u;
constexpr uint32_t kOpDotRR  = 0xADA00C00u;

constexpr uint32_t kMaxSlots = 128u;
constexpr uint32_t kMaxConstPairs = 63u;

inline uint32_t w0_make(uint32_t a, uint32_t b, uint32_t cf, uint32_t d, uint32_t cls, uint32_t op0) {
    return ((a & 7u) << 29) | ((b & 0x7Fu) << 22) | ((cf & 0x7Fu) << 15) |
           ((d & 0x7Fu) << 8) | ((cls & 7u) << 5) | (op0 & 0x1Fu);
}

inline uint32_t w1_make(uint32_t base, uint32_t e, uint32_t a) {
    return base | ((e & 0x7Fu) << 14) | ((a & 0x7Fu) >> 3);
}

struct M9xShader {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    uint32_t code[kMaxSlots * 2u]{};
    uint32_t slots = 0u;
    uint32_t const_pairs[kMaxConstPairs][2]{};
    uint32_t const_count = 0u;
    uint32_t max_cb0_vec4 = 0u;
    uint32_t in_count = 0u;
    uint32_t tex_mask = 0u;
};

bool emit_slot(M9xShader& sh, uint32_t w0, uint32_t w1) {
    if (sh.slots + 1u >= kMaxSlots) return false;
    sh.code[sh.slots * 2u + 0u] = w0;
    sh.code[sh.slots * 2u + 1u] = w1;
    ++sh.slots;
    return true;
}

// Allocate or deduplicate a 2-scalar constant pair in sh.const_pairs.
int add_const_pair(M9xShader& sh, uint32_t lo, uint32_t hi) {
    for (uint32_t i = 0; i < sh.const_count; ++i) {
        if (sh.const_pairs[i][0] == lo && sh.const_pairs[i][1] == hi) return static_cast<int>(i);
    }
    if (sh.const_count >= kMaxConstPairs) return -1;
    const uint32_t idx = sh.const_count++;
    sh.const_pairs[idx][0] = lo;
    sh.const_pairs[idx][1] = hi;
    return static_cast<int>(idx);
}

// Map IR temp t (0..7) and lane (0=xy, 1=zw) to safe M9x dual-scalar registers
// (avoiding M9_VS_BAD_TEMPS: 0x11, 0x13, 0x15, 0x17, 0x19, 0x1b, 0x1f).
uint32_t temp_reg_pair(uint32_t t, uint32_t lane) {
    static constexpr uint8_t kSafe[16] = {
        0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
        0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x12, 0x14, 0x16,
    };
    return kSafe[((t & 7u) * 2u + (lane & 1u)) & 15u];
}

// Compile IR module (Vertex or Fragment) into M9x 64-bit dual-scalar ISA.
// Each vec4 is lowered to two dual-scalar register pairs: lane 0 (xy) and lane 1 (zw).
bool compile_m9x_ir(const gpu::shader::Module& ir, M9xShader& sh) {
    using namespace gpu::shader;
    if (ir.temps > 8u || ir.inputs.size() > 8u || ir.outputs.size() > 8u) return false;
    sh.stage = ir.stage;
    sh.in_count = static_cast<uint32_t>(ir.inputs.size());
    const bool is_vs = (ir.stage == Stage::kVertex);

    auto map_io_reg = [&](File f, uint32_t idx, uint32_t lane) -> int {
        if (f == File::kTemp) {
            if (idx >= 8u) return -1;
            return static_cast<int>(temp_reg_pair(idx, lane));
        }
        if (f == File::kInput) {
            if (idx >= ir.inputs.size()) return -1;
            if (is_vs) {
                // VS attributes sit at 0x46 + 8*i (lo) and +1 (hi)
                return static_cast<int>(0x46u + (idx & 3u) * 8u + lane);
            }
            // FS varyings arrive in 0x1A..0x1F
            return static_cast<int>(0x1Au + ((idx & 2u) * 2u) + lane);
        }
        if (f == File::kOutput) {
            if (idx >= ir.outputs.size()) return -1;
            if (is_vs) {
                if (ir.outputs[idx].sem == Sem::kPosition) return static_cast<int>(lane); // r00/r01
                return static_cast<int>(lane == 0u ? 0x02u : 0x13u); // varying 0 -> r02/r13
            }
            return static_cast<int>(kFsOutReg + (ir.outputs[idx].index & 3u) * 4u);
        }
        return -1;
    };

    auto resolve_src_reg = [&](const Src& s, uint32_t lane, uint32_t& reg_out,
                               uint32_t& swz_out, bool& is_const_out, uint32_t& cidx_out) -> bool {
        if (s.rel != kNoRel || s.abs) return false;
        const uint8_t c0 = swz_comp(s.swizzle, static_cast<uint8_t>(lane * 2u));
        const uint8_t c1 = swz_comp(s.swizzle, static_cast<uint8_t>(lane * 2u + 1u));
        swz_out = ((c0 & 1u) << 1) | (c1 & 1u);
        const uint32_t src_lane = (c0 >> 1) & 1u;

        if (s.file == File::kImm) {
            if (s.index * 4u + 3u >= ir.imm.size()) return false;
            const uint32_t lo = ir.imm[s.index * 4u + c0];
            const uint32_t hi = ir.imm[s.index * 4u + c1];
            const int ci = add_const_pair(sh, lo, hi);
            if (ci < 0) return false;
            is_const_out = true;
            cidx_out = static_cast<uint32_t>(ci);
            swz_out = (lo == hi) ? 0u : 1u;
            return true;
        }
        if (s.file == File::kConst) {
            if (s.buf != 0u) return false;
            if (s.index + 1u > sh.max_cb0_vec4) sh.max_cb0_vec4 = s.index + 1u;
            const uint32_t base_pair = s.index * 2u + src_lane;
            if (base_pair >= kMaxConstPairs) return false;
            is_const_out = true;
            cidx_out = base_pair;
            return true;
        }
        const int r = map_io_reg(s.file, s.index, src_lane);
        if (r < 0) return false;
        is_const_out = false;
        reg_out = static_cast<uint32_t>(r);
        return true;
    };

    for (uint32_t i = 0; i < ir.code.size(); ++i) {
        const Inst& ins = ir.code[i];
        if (ins.op == Op::kNop || ins.op == Op::kRet) continue;
        if (ins.op == Op::kTex) {
            if (is_vs || ins.unit >= 4u) return false;
            sh.tex_mask |= (1u << ins.unit);
            continue;
        }

        // Emit for zw (lane 1) then xy (lane 0) per M9x vendor schedule.
        for (int l = 1; l >= 0; --l) {
            const uint32_t lane = static_cast<uint32_t>(l);
            const uint32_t lmask = (ins.dst.mask >> (lane * 2u)) & 3u;
            if (lmask == 0u) continue;
            const uint32_t op0 = (lmask == 3u) ? 0x1Cu : (lmask == 1u ? 0x1Du : 0x1Eu);
            const int dst = map_io_reg(ins.dst.file, ins.dst.index, lane);
            if (dst < 0) return false;

            uint32_t r0 = 0, sw0 = 1, c0 = 0;
            uint32_t r1 = 0, sw1 = 1, c1 = 0;
            uint32_t r2 = 0, sw2 = 1, c2 = 0;
            bool k0 = false, k1 = false, k2 = false;

            switch (ins.op) {
                case Op::kMov:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0)) return false;
                    if (k0) {
                        if (!emit_slot(sh, w0_make(kNone, kNone, kNone, dst, 0u, op0),
                                       w1_make(kOpMovK | (sw0 << 4), c0, kNone))) return false;
                    } else {
                        const uint32_t opw = ins.src[0].neg ? kOpNeg : kOpMov;
                        if (!emit_slot(sh, w0_make(kNone, kNone, r0, dst, 0u, op0),
                                       w1_make(opw | (sw0 << 4), kNone, kNone))) return false;
                    }
                    break;
                case Op::kFract:
                case Op::kFloor:
                case Op::kCeil: {
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) || k0) return false;
                    const uint32_t opw = (ins.op == Op::kFract) ? kOpFract
                                       : (ins.op == Op::kFloor) ? kOpFloor : kOpCeil;
                    if (!emit_slot(sh, w0_make(kNone, kNone, r0, dst, 0u, op0),
                                   w1_make(opw | (sw0 << 4), kNone, kNone))) return false;
                    break;
                }
                case Op::kMul:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1)) return false;
                    if (k0 && !k1) {
                        if (!emit_slot(sh, w0_make(kNone, r1, kNone, dst, 0u, op0),
                                       w1_make(kOpMulRK | (sw0 << 8) | (sw1 << 6), c0, kNone))) return false;
                    } else if (k1 && !k0) {
                        if (!emit_slot(sh, w0_make(kNone, r0, kNone, dst, 0u, op0),
                                       w1_make(kOpMulRK | (sw1 << 8) | (sw0 << 6), c1, kNone))) return false;
                    } else if (!k0 && !k1) {
                        if (!emit_slot(sh, w0_make(r0, r1, kNone, dst, 0u, op0),
                                       w1_make(kOpMulRR | (sw0 << 8) | (sw1 << 6), kNone, r0))) return false;
                    } else {
                        return false;
                    }
                    break;
                case Op::kAdd: {
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) || k0 || k1) return false;
                    const uint32_t neg_bits = (ins.src[1].neg ? (1u << 6) : 0u) |
                                              (ins.src[0].neg ? (1u << 7) : 0u);
                    if (!emit_slot(sh, w0_make(r0, kNone, r1, dst, 0u, op0),
                                   w1_make(kOpAddRR | neg_bits | (sw1 << 4), kNone, r0))) return false;
                    break;
                }
                case Op::kMad:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) ||
                        !resolve_src_reg(ins.src[2], lane, r2, sw2, k2, c2)) return false;
                    if (!k0 && k1 && !k2) {
                        if (!emit_slot(sh, w0_make(kNone, r0, r2, dst, 0u, op0),
                                       w1_make(kOpMadRKR | (sw1 << 8) | (sw0 << 6) | (sw2 << 4), c1, kNone)))
                            return false;
                    } else if (!k0 && !k1 && !k2) {
                        // Decompose r0*r1 + r2 using scratch reg 0x18
                        if (!emit_slot(sh, w0_make(r0, r1, kNone, 0x18u, 0u, 0x1Cu),
                                       w1_make(kOpMulRR | (sw0 << 8) | (sw1 << 6), kNone, r0)) ||
                            !emit_slot(sh, w0_make(0x18u, kNone, r2, dst, 0u, op0),
                                       w1_make(kOpAddRR | (sw2 << 4), kNone, 0x18u))) return false;
                    } else {
                        return false;
                    }
                    break;
                case Op::kDp3:
                case Op::kDp4:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) || k0 || k1) return false;
                    if (!emit_slot(sh, w0_make(r0, r1, r0, dst, 0u, op0),
                                   w1_make(kOpDotRR, kNone, r0))) return false;
                    break;
                case Op::kMin:
                case Op::kMax: {
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) || k0 || !k1) return false;
                    const uint32_t cls = (ins.op == Op::kMin) ? 2u : 3u;
                    if (!emit_slot(sh, w0_make(kNone, r0, c1, dst, cls, op0),
                                   w1_make(kOpMinMax, kNone, kNone))) return false;
                    break;
                }
                case Op::kSel:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) ||
                        !resolve_src_reg(ins.src[2], lane, r2, sw2, k2, c2) || k0 || k1 || k2) return false;
                    if (!emit_slot(sh, w0_make(r0, r1, r2, dst, 0u, op0),
                                   w1_make(kOpSel, kNone, r0))) return false;
                    break;
                default:
                    return false;
            }
        }
    }

    // Append canonical M9x STOP pair (STOP_W0, STOP_W1).
    if (!emit_slot(sh, kStopW0, kStopW1)) return false;
    return sh.slots > 1u;
}

bool upload_m9x_program(M9xDev& d, const M9xShader& sh, uint32_t base_addr) {
    for (uint32_t s = 0; s < sh.slots; ++s) {
        const uint32_t pair = s % 8u;
        const uint32_t block = s / 8u;
        if (!cmd_put(d, hw_hdr3(0x8Fu, 0x90u + 2u * pair, 0x91u + 2u * pair)) ||
            !cmd_put(d, base_addr + block * 0x40u) ||
            !cmd_put(d, sh.code[s * 2u + 0u]) ||
            !cmd_put(d, sh.code[s * 2u + 1u])) return false;
    }
    // Upload inline constant pairs to 0xC0000680+.
    for (uint32_t c = 0; c < sh.const_count; ++c) {
        const uint32_t pair = c % 8u;
        const uint32_t block = c / 8u;
        if (!cmd_put(d, hw_hdr3(0x8Fu, 0x90u + 2u * pair, 0x91u + 2u * pair)) ||
            !cmd_put(d, 0xC0000680u + block * 0x40u) ||
            !cmd_put(d, sh.const_pairs[c][0]) ||
            !cmd_put(d, sh.const_pairs[c][1])) return false;
    }
    return true;
}

} // namespace

gpu::pipe::Shader* pipe_shader_create(FbDev*, const gpu::shader::Module& ir) {
    if (ir.stage != gpu::shader::Stage::kVertex && ir.stage != gpu::shader::Stage::kFragment) {
        return nullptr;
    }
    auto* sh = new M9xShader{};
    if (!sh) return nullptr;
    if (!compile_m9x_ir(ir, *sh)) {
        delete sh;
        return nullptr;
    }
    return reinterpret_cast<gpu::pipe::Shader*>(sh);
}

void pipe_shader_destroy(FbDev*, gpu::pipe::Shader* sh) {
    delete reinterpret_cast<M9xShader*>(sh);
}

bool pipe_draw_supported(FbDev* self, const gpu::pipe::State& st, const gpu::pipe::Draw& draw) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->engine_ok || d->hung) return false;
    if (!st.vs || !st.fs || !st.color[0].valid()) return false;
    if (draw.prim != abi::PipePrim::kTriangles || draw.instances > 1u) return false;
    if (st.gs || st.tcs || st.tes) return false;
    return true;
}

bool pipe_draw(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Draw& draw) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!pipe_draw_supported(self, st, draw)) return false;
    if (draw.count < 3u) return true;

    const auto* vs = reinterpret_cast<const M9xShader*>(st.vs);
    const auto* fs = reinterpret_cast<const M9xShader*>(st.fs);

    if (!cmd_begin(*d)) return false;
    d->state_2d_loaded = false;

    // 1. Open transition block.
    const uint32_t len_idx = d->cmd_len + 3u;
    const uint32_t prologue[6] = {
        hw_hdr3(0xE6u, 0xE6u, 0xE6u), kTransitionOpen, kTransitionFirst, kTransitionLength,
        hw_hdr1(0xE6u), kTransitionStart,
    };
    for (uint32_t cw : prologue) if (!cmd_put(*d, cw)) return false;

    // 2. Upload compiled VS (0x80000000) and FS (0x80000200) instruction stores + constants.
    if (!upload_m9x_program(*d, *vs, 0x80000000u)) return false;
    if (!upload_m9x_program(*d, *fs, 0x80000200u)) return false;

    // 3. Emit render target, depth, scissor, vertex stream, and draw packet.
    const uint32_t color_span = st.color[0].pitch / 4u;
    const uint32_t sc_x0 = st.scissor_en ? st.scissor.x : 0u;
    const uint32_t sc_y0 = st.scissor_en ? st.scissor.y : 0u;
    const uint32_t sc_x1 = st.scissor_en ? (st.scissor.x + st.scissor.w) : st.color[0].width;
    const uint32_t sc_y1 = st.scissor_en ? (st.scissor.y + st.scissor.h) : st.color[0].height;
    const uint32_t vb0 = static_cast<uint32_t>(st.vb[0].mem.vram);
    const uint32_t stride = st.vb[0].stride ? st.vb[0].stride : 16u;

    const uint32_t state_words[] = {
        hw_hdr2(0xB0u, 0xB1u),
            static_cast<uint32_t>(st.color[0].mem.vram) | kTagLocal,
            hw_surface_desc0(kFmtA8R8G8B8, 0u, 0u, 0u, color_span),
        hw_hdr3(0xA8u, 0xA9u, 0xAAu),
            hw_depth_a8(st.ds.depth_test && st.zs.valid(), st.ds.depth_write, hw_compare(st.ds.depth_func)),
            kStencilA9Off, kStencilAaOff,
        hw_hdr3(0xABu, 0xACu, 0xAEu),
            hw_color_mask(st.blend[0].color_mask), 0xFFFFFFFFu, 0x22444442u,
        hw_hdr3(0xF0u, 0xEFu, 0xD7u), 0u, 0x000000AAu, 0x00000004u,
        hw_hdr(0xF5u, 0xF6u, 0xC4u, 0xC5u),
            (sc_y0 << 16) | (sc_x0 & 0xFFFFu), (sc_y1 << 16) | (sc_x1 & 0xFFFFu),
            (sc_y0 << 16) | (sc_x0 & 0xFFFFu), (sc_y1 << 16) | (sc_x1 & 0xFFFFu),
        hw_hdr(0x88u, 0x89u, 0x8Au, 0xC1u), 0x0100DFF0u, 0xFE207FF8u, 0u, 0u,
        hw_hdr2(0x00u, 0x10u), vb0 | kTagLocal, stride | (stride << 16),
    };
    for (uint32_t cw : state_words) if (!cmd_put(*d, cw)) return false;

    // 4. Emit hardware draw (indexed 16-bit or numeric).
    const uint32_t draw_at = d->cmd_len;
    if (draw.indexed && st.ib.index_bytes == 2u) {
        const uint32_t ib_start = static_cast<uint32_t>(st.ib.mem.vram) + draw.first * 2u;
        const uint32_t ib_end   = ib_start + draw.count * 2u;
        if (!cmd_put(*d, kDrawIndexed16Hdr) ||
            !cmd_put(*d, ib_start | kTagLocal) ||
            !cmd_put(*d, ib_end | kTagLocal)) return false;
    } else {
        if (!cmd_put(*d, kDrawNumericHdr) ||
            !cmd_put(*d, draw.first) ||
            !cmd_put(*d, 0x20000000u | (draw.count & 0x0FFFFFFFu))) return false;
    }

    // 5. Patch transition length & emit epilogue.
    const uint32_t blk_len = (draw_at - (len_idx - 3u)) & 0xFFFFu;
    d->cmd_cpu[len_idx] = abi::cpu_to_le32(kTransitionLength | blk_len);
    const uint32_t epilogue[6] = {
        hw_hdr1(0xE6u), kTransitionEnd,
        hw_hdr3(0xE6u, 0x44u, 0x44u), kTransitionPublish, kTransitionPublish, kTransitionPublish,
    };
    for (uint32_t cw : epilogue) if (!cmd_put(*d, cw)) return false;

    return cmd_submit(*d, false);
}

} // namespace fb::m9x
