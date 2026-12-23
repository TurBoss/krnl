// Functional model of the Tegra fragment pipeline running fp::Program, bit exact on the 20 bit registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

// Port of grate's tests/fp_sim.h. The includer defines ADD_FAILURE, ASSERT_EQ, ASSERT_LT, ASSERT_GE,
// EXPECT_EQ and EXPECT_TRUE with streamed messages. ALU register writes become visible two packets later,
// so scheduling errors show up as wrong results.

#include "drivers/nvidia-tegra/fp/fp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace fb::tegra::fp::sim {

struct VaryingValue {
    uint32_t slot; // fp::semantic()
    float v[4];
};

class FpSim {
public:
    const Program& p;
    std::vector<VaryingValue> inputs;
    std::vector<float> uniforms; // dwords of constant buffer 0; int and uint uniforms hold the bits
    float posx = 8192.0f, posy = 8192.0f, face = 1.0f;
    float dest[4] = {};        // destination pixel in DW lane order
    float dest_rt[16][4] = {}; // render targets other than 1
    float out_rt[16][4] = {};
    uint32_t stores = 0;
    float blend_color[4] = {};
    const uint8_t* logic_table = nullptr; // 256 x 256 L8 texels on fp::kLogicOpUnit, nearest
    float tex_size[16][2] = {}; // base level width, height of each unit
    float frag_y[2] = {1.0f, 0.5f}; // kFragCoordYScale, kFragCoordYOffset as the driver writes them
    uint32_t dest_loads = 0;
    float depth = 0.0f; // window depth returned by the MFU depth fetch
    uint32_t depth_stores = 0, stencil_stores = 0;
    float depth_out = -1.0f; // gl_FragDepth of the depth store

    // quad exchange registers shared by the pixels of a quad, see run_pixels()
    float* quad = nullptr;
    uint32_t quad_pixel = 0;

    uint32_t reg[16] = {};
    uint32_t spill[64] = {}; // register spill rows of render target 4, one pixel
    uint32_t cr[8] = {};     // condition registers 64..71, fx10 !!result halves
    uint32_t tram[16][4] = {};
    float alu_prev[4] = {}, alu_cur[4] = {};
    uint32_t imm[3] = {};
    bool killed = false, stored = false;
    float out[4] = {};

    explicit FpSim(const Program& prog) : p(prog) {}

    struct Pending {
        uint32_t reg, mask;
        uint32_t value;
        uint32_t visible;
    };
    std::vector<Pending> writes;

    float input(uint32_t slot, uint32_t comp) const {
        for (const auto& i : inputs)
            if (i.slot == slot) return i.v[comp];
        return 0.0f;
    }

    uint32_t chunk = 0; // constants of the chunk the batch runs in

    float uniform_value(const Const& c) const {
        if (c.offset >= uniforms.size()) return 0.0f;
        uint32_t bits;
        std::memcpy(&bits, &uniforms[c.offset], 4);
        if (c.type == ConstType::kUniformInt) return static_cast<float>(static_cast<int32_t>(bits));
        if (c.type == ConstType::kUniformUint) return static_cast<float>(bits);
        return uniforms[c.offset];
    }

    uint32_t const_word(uint32_t i) const {
        auto val = [&](const Const& c) -> float {
            switch (c.type) {
            case ConstType::kImmediate: return c.value;
            case ConstType::kUniform: case ConstType::kUniformInt: case ConstType::kUniformUint: return uniform_value(c);
            case ConstType::kBlendColor: return c.offset < 4 ? blend_color[c.offset] : 0.0f;
            case ConstType::kTexSize: case ConstType::kTexDescSize: return c.offset < 32 ? tex_size[c.offset / 2][c.offset & 1] : 0.0f;
            case ConstType::kTexScale:
                return c.offset < 32 && tex_size[c.offset / 2][c.offset & 1] ? 1.0f / tex_size[c.offset / 2][c.offset & 1] : 0.0f;
            case ConstType::kFragCoordYScale: return frag_y[0];
            case ConstType::kFragCoordYOffset: return frag_y[1];
            default: return 0.0f;
            }
        };
        const Const &lo = p.constant(chunk, i, 0), &hi = p.constant(chunk, i, 1);
        if (lo.fx10 || hi.fx10) return fx10_from_float(val(lo)) | fx10_from_float(val(hi)) << 10;
        return fp20_from_float(val(lo));
    }

    void setup_tram() {
        for (const Varying& v : p.varyings) {
            const float f = input(v.semantic, v.component);
            uint32_t& t = tram[v.tram_row][v.tram_comp];
            switch (v.type) {
            case Tram::kFp20: t = fp20_from_float(f); break;
            case Tram::kFx10Low: t = (t & ~0x3ffu) | fx10_from_float(f); break;
            case Tram::kFx10High: t = (t & 0x3ffu) | fx10_from_float(f) << 10; break;
            default: break;
            }
        }
    }

    static float half(uint32_t raw, bool high) { return fx10_to_float(high ? raw >> 10 : raw); }

    float read(uint32_t r, bool x10, bool high) const {
        uint32_t raw = 0;
        if (quad && r >= 32 && r < 64 && (r - 32) % 8 == 0) return quad[(r - 32) / 8];
        else if (r < 16) raw = reg[r];
        else if (r >= 24 && r < 28) return alu_prev[r - 24];
        else if (r >= 28 && r < 31) raw = imm[r - 28];
        else if (r == 31) return x10 && high ? 1.0f : 0.0f;
        else if (r >= 32 && r < 64) raw = const_word(r - 32);
        else if (r >= 64 && r < 72) raw = cr[r - 64];
        else if (r == 72) return posx;
        else if (r == 73) return posy;
        else if (r == 75) return face;
        else ADD_FAILURE() << "unexpected source register " << r;
        return x10 ? half(raw, high) : fp20_to_float(raw);
    }

    static uint32_t field(uint64_t w, uint32_t lo, uint32_t bits) { return (w >> lo) & ((1ull << bits) - 1); }

    float operand(uint64_t w, uint32_t o) const {
        float v = read(field(w, o + 6, 7), field(w, o + 3, 1), field(w, o + 5, 1));
        if (field(w, o + 4, 1)) v -= 1.0f;
        if (field(w, o + 2, 1)) v = std::fabs(v);
        if (field(w, o + 1, 1)) v = -v;
        if (field(w, o, 1)) v *= 2.0f;
        return v;
    }

    float operand_d(uint64_t w) const {
        if (!field(w, 2, 1)) return 1.0f;
        const uint32_t src = field(w, 5, 1) ? 6 : 19;
        float v = read(field(w, src + 6, 7), field(w, 0, 1), field(w, 4, 1));
        if (field(w, 3, 1)) v -= 1.0f;
        if (field(w, 1, 1)) v = std::fabs(v);
        return v;
    }

    void apply_writes(uint32_t packet, bool all) {
        for (auto it = writes.begin(); it != writes.end();) {
            if (all || it->visible <= packet) {
                if (it->reg == 32) quad[quad_pixel] = fp20_to_float(it->value);
                else if (it->reg >= 64)
                    cr[it->reg - 64] = it->mask & 2 ? (cr[it->reg - 64] & 0x3ffu) | (it->value & 0xffc00) : (cr[it->reg - 64] & ~0x3ffu) | (it->value & 0x3ff);
                else if (it->mask == 3) reg[it->reg] = it->value;
                else if (it->mask == 1) reg[it->reg] = (reg[it->reg] & ~0x3ffu) | (it->value & 0x3ff);
                else reg[it->reg] = (reg[it->reg] & 0x3ffu) | (it->value & 0xffc00);
                it = writes.erase(it);
            } else {
                ++it;
            }
        }
    }

    void exec_packet(const uint32_t* words, uint32_t packet) {
        uint64_t w[4];
        float r[4];

        apply_writes(packet, false);

        // reading imm0..2 in ALU0..2 turns ALU3 into the immediates
        bool imms = false;
        for (uint32_t k = 0; k < 4; ++k) w[k] = uint64_t(words[k * 2]) << 32 | words[k * 2 + 1];
        for (uint32_t k = 0; k < 3; ++k)
            for (uint32_t o : {32u, 19u, 6u}) {
                const uint32_t rr = field(w[k], o + 6, 7);
                imms |= rr >= 28 && rr < 31;
            }
        if (imms) {
            const uint64_t iw = uint64_t(words[7]) << 32 | words[6];
            for (uint32_t i = 0; i < 3; ++i) imm[i] = field(iw, 4 + 20 * i, 20);
        }

        for (uint32_t k = 0; k < 4; ++k) {
            if ((k == 3 && imms) || w[k] == (uint64_t(0x000fe7e8) << 32 | 0x3e41f200)) {
                r[k] = 0.0f;
                continue;
            }
            const float a = operand(w[k], 32), b = operand(w[k], 19);
            const float c = operand(w[k], 6), d = operand_d(w[k]);
            EXPECT_EQ(field(w[k], 59, 1), 0u) << "addition disable is not modelled";
            switch (field(w[k], 62, 2)) {
            case 0: r[k] = a * b + c * d; break;
            case 1: r[k] = std::fmin(a * b, c * d); break;
            case 2: r[k] = std::fmax(a * b, c * d); break;
            default: r[k] = a < 0.0f ? b : c * d; break;
            }
        }

        // accumulation: "other" adds into ALU0 (ALU3 into ALU2), "this" receives from the preceding slot (ALU0 from ALU3)
        float acc[4] = {r[0], r[1], r[2], r[3]};
        for (uint32_t k = 0; k < 4; ++k) {
            if (k == 3 && imms) continue;
            if (field(w[k], 61, 1)) acc[k == 3 ? 2 : 0] += r[k];
            if (field(w[k], 60, 1)) acc[k] += r[k ? k - 1 : 3];
        }

        for (uint32_t k = 0; k < 4; ++k) {
            float v = acc[k];
            switch (field(w[k], 54, 2)) {
            case 1: v = v == 0.0f ? 1.0f : 0.0f; break;
            case 2: v = v > 0.0f ? 1.0f : 0.0f; break;
            case 3: v = v >= 0.0f ? 1.0f : 0.0f; break;
            }
            switch (field(w[k], 57, 2)) {
            case 1: v *= 2.0f; break;
            case 2: v *= 4.0f; break;
            case 3: v *= 0.5f; break;
            }
            if (field(w[k], 56, 1)) v = std::fmin(std::fmax(v, 0.0f), 1.0f);
            alu_cur[k] = v;

            if (k == 3 && imms) {
                alu_cur[k] = 0.0f;
                continue;
            }
            const uint32_t dst = field(w[k], 47, 7), mask = field(w[k], 45, 2);
            if (dst == 76) {
                killed |= v != 0.0f;
            } else if (dst == 32 && quad && mask == 3) {
                writes.push_back({dst, mask, fp20_from_float(v), packet + 2});
            } else if (dst < 16 && mask) {
                const uint32_t value = mask == 3 ? fp20_from_float(v) : mask == 1 ? fx10_from_float(v) : fx10_from_float(v) << 10;
                writes.push_back({dst, mask, value, packet + 2});
            } else if (dst >= 64 && dst < 72) {
                const uint32_t one = fx10_from_float(v != 0.0f ? 1.0f : 0.0f);
                // mask 0 writes the low half, the write high bit the high half
                writes.push_back({dst, mask, mask & 2 ? one << 10 : one, packet + 2});
            } else if (dst != 31) {
                ADD_FAILURE() << "unexpected destination register " << dst;
            }
        }
        std::memcpy(alu_prev, alu_cur, sizeof(alu_prev));
    }

    static float tex_lane(uint32_t sampler, float s, float t, uint32_t lane) {
        const float v[4] = {s, t, s * t, 0.25f * float(sampler + 1)};
        return std::fmin(std::fmax(v[lane], 0.0f), 1.0f);
    }

    void front(uint32_t b) {
        const uint32_t rows = p.alu_buffer_size;

        // PSEQ: render target 1 into the row's r0, r1 or r2, r3 as fx10
        for (uint32_t s = 0; s < rows; ++s) {
            const uint32_t w = p.pseq[b * rows + s];
            if (!w) continue;
            // spill reload: row bits 6.., register of the row bits 0..1
            if ((w & 0xffff003cu) == 0x0124000cu) {
                reg[s * 4 + (w & 3)] = spill[(w >> 6) & 63];
                continue;
            }
            const uint32_t rt = (w >> 16) & 15;
            ASSERT_EQ(w & ~(2u | 15u << 16), 0x00800008u) << "unmodelled PSEQ word";
            const float* d = rt == 1 ? dest : dest_rt[rt];
            const uint32_t dst = s * 4 + (w & 2);
            reg[dst] = fx10_from_float(d[0]) | fx10_from_float(d[1]) << 10;
            reg[dst + 1] = fx10_from_float(d[2]) | fx10_from_float(d[3]) << 10;
            dest_loads++;
        }

        for (uint32_t s = 0; s < rows; ++s) {
            const uint32_t e = b * rows + s;
            const uint32_t off = p.mfu_sched[e] >> 2, n = p.mfu_sched[e] & 3;
            for (uint32_t i = 0; i < n; ++i) {
                const uint64_t w = uint64_t(p.mfu[(off + i) * 2]) << 32 | p.mfu[(off + i) * 2 + 1];
                const uint32_t op = field(w, 54, 4), r = field(w, 58, 6);

                // rcp r2 with the s, t muls: projective lookup (NVIDIA texture2DProj)
                if (op == 1 && r == 2 && field(w, 32, 22)) {
                    ASSERT_EQ(field(w, 32, 11), 0x402u) << "mul0 is not r0 = r2 * r0";
                    ASSERT_EQ(field(w, 43, 11), 0x512u) << "mul1 is not r1 = r2 * r1";
                    const float q = 1.0f / fp20_to_float(reg[s * 4 + 2]);
                    reg[s * 4 + 2] = fp20_from_float(q);
                    for (uint32_t k = 0; k < 2; ++k) reg[s * 4 + k] = fp20_from_float(q * fp20_to_float(reg[s * 4 + k]));
                    continue;
                }
                // rcp r4 with barycentric muls is the interpolation setup
                if (op && !(op == 1 && r == 4 && field(w, 32, 22))) {
                    ASSERT_LT(r, 4u) << "SFU registers are row relative";
                    float x = fp20_to_float(reg[s * 4 + r]);
                    switch (op) {
                    case 1: x = 1.0f / x; break;
                    case 2: x = 1.0f / std::sqrt(x); break;
                    case 3: x = std::log2(x); break;
                    case 4: x = std::exp2(x); break;
                    case 5: x = std::sqrt(x); break;
                    case 8: x = x - std::floor(x); break;
                    case 9: break; // preex2, the second step does the work
                    default: ADD_FAILURE() << "unmodelled SFU op " << op;
                    }
                    reg[s * 4 + r] = fp20_from_float(x);
                }

                for (uint32_t k = 0; k < 4; ++k) {
                    const uint32_t var = field(w, k * 7, 7);
                    if (var & 6) {
                        reg[s * 4 + k] = tram[field(w, k * 7 + 3, 4)][k];
                    } else if (var == 1) {
                        // depth fetch: 20 bit window depth as two 10 bit halves
                        ASSERT_EQ(k, 3u) << "depth fetch outside row register 3";
                        reg[s * 4 + k] = std::min(uint32_t(std::lround(depth * 1048576.0f)), 0xfffffu);
                    } else {
                        ASSERT_EQ(var, 0u) << "unmodelled MFU variable op";
                    }
                }
            }
        }

        for (uint32_t s = 0; s < rows; ++s) {
            const uint32_t t = p.tex[b * rows + s];
            if (!(t & (1u << 10))) continue;
            const uint32_t src = s * 4 + ((t >> 4) & 1) * 2, dst = s * 4 + ((t >> 5) & 1) * 2;
            const float cs = fp20_to_float(reg[src]), ct = fp20_to_float(reg[src + 1]);
            uint32_t l[4];
            for (uint32_t i = 0; i < 4; ++i) l[i] = fx10_from_float(tex_lane(t & 15, cs, ct, i));
            if ((t & 15) == fp::kLogicOpUnit && logic_table) {
                auto texel = [](float c) { return uint32_t(std::clamp(int(std::floor(c * 256.0f)), 0, 255)); };
                const float v = logic_table[texel(ct) * 256 + texel(cs)] / 255.0f;
                l[0] = l[1] = l[2] = fx10_from_float(v), l[3] = fx10_from_float(1.0f);
            }
            reg[dst] = l[0] | l[1] << 10;
            reg[dst + 1] = l[2] | l[3] << 10;
        }
    }

    void back(uint32_t b) {
        const uint32_t rows = p.alu_buffer_size;

        apply_writes(0, true);
        for (uint32_t s = 0; s < rows; ++s) {
            const uint32_t dw = p.dw[b * rows + s];
            // spill store: register bits 10..11 of the row, spill row bits 14..
            if ((dw & 0x33ffu) == 0x3152u) {
                spill[(dw >> 14) & 63] = reg[s * 4 + ((dw >> 10) & 3)];
                continue;
            }
            if (!(dw & 1)) continue;
            if (dw & (1u << 10)) {
                EXPECT_EQ(dw, 0x00020409u) << "stencil store";
                stencil_stores++;
                continue;
            }
            if (((dw >> 2) & 15) == 0) {
                EXPECT_EQ(dw, 0x00010001u) << "depth store";
                depth_stores++;
                // the 20 bit depth from the fx10 halves l, h of the row's r3 (raw bits)
                const uint32_t r3 = reg[s * 4 + 3];
                depth_out = float((r3 >> 10 & 0x3ffu) << 10 | (r3 & 0x3ffu)) / 1048576.0f;
                continue;
            }
            const uint32_t rt = (dw >> 2) & 15;
            EXPECT_TRUE(rt == 1 || rt >= 5) << "colour store to render target " << rt;
            EXPECT_EQ(dw & ~(15u << 2 | 1u << 15), 0x00020001u) << "colour store";
            const uint32_t src = s * 4 + ((dw >> 15) & 1) * 2;
            float* o = rt == 1 ? out : out_rt[rt];
            o[0] = half(reg[src], false);
            o[1] = half(reg[src], true);
            o[2] = half(reg[src + 1], false);
            o[3] = half(reg[src + 1], true);
            stored |= rt == 1;
            stores++;
        }
    }

    // runs the pixels in lockstep, packet by packet
    static void run_pixels(const std::vector<FpSim*>& px) {
        const Program& p = px[0]->p;
        const uint32_t rows = p.alu_buffer_size;

        ASSERT_GE(rows, 1u);
        ASSERT_EQ(p.num_exec % rows, 0u);
        for (FpSim* sim : px) sim->setup_tram();

        for (uint32_t b = 0; b < p.num_exec / rows; ++b) {
            for (FpSim* sim : px) {
                sim->chunk = 0;
                for (uint32_t c = 1; c < p.num_chunks; ++c) sim->chunk = p.chunk_start[c] <= b * rows ? c : sim->chunk;
                sim->front(b);
            }

            uint32_t packet = 0;
            for (uint32_t s = 0; s < rows; ++s) {
                const uint32_t e = b * rows + s;
                const uint32_t off = p.alu_sched[e] >> 2, n = p.alu_sched[e] & 3;
                for (uint32_t i = 0; i < n; ++i, ++packet) {
                    // writes becoming visible now, the quad ones included
                    for (FpSim* sim : px) sim->apply_writes(packet, false);
                    for (FpSim* sim : px) sim->exec_packet(&p.alu[(off + i) * 8], packet);
                }
                if (!n) packet++;
            }

            for (FpSim* sim : px) sim->back(b);
        }
    }

    void run() { run_pixels({this}); }
};

} // namespace fb::tegra::fp::sim
