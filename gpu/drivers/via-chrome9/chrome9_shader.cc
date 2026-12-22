// VIA Chrome9 HD (VX900): Pixel Shader (PS) ISA encoder, fixed-function builders, and IR compiler
// Ported from René Rebe's Linux DRM Chrome9 driver (chrome9_fragment.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-chrome9/chrome9_internal.h"
#include "core/shader/ir.h"

namespace fb::chrome9 {

namespace {

enum class Slot : uint8_t { kB = 0, kC = 1, kA = 2 };

uint32_t op_sources(PsOp op) {
    switch (op) {
        case PsOp::kMov: case PsOp::kExp2: case PsOp::kLog2: case PsOp::kRcp:
        case PsOp::kRsq: case PsOp::kAbs: case PsOp::kFrc: case PsOp::kTex:
        case PsOp::kKill:
            return 1u;
        case PsOp::kMul: case PsOp::kAdd: case PsOp::kSub: case PsOp::kMin:
        case PsOp::kMax: case PsOp::kDp3: case PsOp::kDp4:
            return 2u;
        case PsOp::kMad: case PsOp::kCmp:
            return 3u;
    }
    return 0u;
}

uint32_t native_const(uint8_t idx) {
    return (idx < 16u) ? idx : (idx + 16u);
}

uint32_t src_file_bits(const PsSrc& s) {
    switch (s.file) {
        case PsFile::kTemp:     return 0u;
        case PsFile::kPrimary:  return 1u;
        case PsFile::kConstant: return 2u;
        case PsFile::kVarying:
        case PsFile::kPosition: return 3u;
    }
    return 0u;
}

uint32_t resource_bucket(uint32_t active0, uint32_t phys) {
    uint32_t mode = 0u;
    if (active0 <= 4u && phys <= 3u) mode = 3u;
    else if (active0 <= 5u && phys <= 4u) mode = 2u;
    else if (active0 <= 8u && phys <= 6u) mode = 1u;
    return mode << 15;
}

void encode_source(uint32_t rec[4], const PsSrc& s, uint32_t id, Slot slot, bool release) {
    const uint32_t mod  = s.neg ? 8u : 0u;
    const uint32_t file = src_file_bits(s);
    switch (slot) {
        case Slot::kA:
            rec[1] &= 0x00FFFFFFu;
            rec[2] &= ~0x0003FFFFu;
            rec[1] |= (mod << 24) | (static_cast<uint32_t>(s.swizzle[3]) << 28) |
                      (static_cast<uint32_t>(s.swizzle[2] & 1u) << 31);
            rec[2] |= (static_cast<uint32_t>(s.swizzle[0]) << 5) |
                      (static_cast<uint32_t>(s.swizzle[1]) << 2) |
                      (static_cast<uint32_t>(s.swizzle[2]) >> 1) |
                      (id << 8) | (file << 14) | (release ? (1u << 17) : 0u);
            break;
        case Slot::kC:
            rec[0] &= 0x0FFFFFFFu;
            rec[1] &= ~0x003FFFFFu;
            rec[3] &= ~(1u << 20);
            rec[0] |= (mod << 28);
            rec[1] |= (static_cast<uint32_t>(s.swizzle[0]) << 9) |
                      (static_cast<uint32_t>(s.swizzle[1]) << 6) |
                      (static_cast<uint32_t>(s.swizzle[2]) << 3) |
                      s.swizzle[3] | (id << 12) | (file << 18) | (release ? (1u << 21) : 0u);
            if (s.neg) rec[3] |= (1u << 20);
            break;
        case Slot::kB:
            rec[0] &= ~0x03FFFFFFu;
            rec[0] |= mod | (static_cast<uint32_t>(s.swizzle[0]) << 13) |
                      (static_cast<uint32_t>(s.swizzle[1]) << 10) |
                      (static_cast<uint32_t>(s.swizzle[2]) << 7) |
                      (static_cast<uint32_t>(s.swizzle[3]) << 4) |
                      (id << 16) | (file << 22) | (release ? (1u << 25) : 0u);
            break;
    }
}

void encode_dest(uint32_t rec[4], const PsDst& d, uint32_t phys_id) {
    const uint32_t file = (d.file == PsDstFile::kTemp) ? 0u : 2u;
    const uint32_t id   = (d.file == PsDstFile::kColor) ? d.index
                        : (d.file == PsDstFile::kDepth) ? 4u : phys_id;
    rec[2] &= ~0x00F00000u;
    rec[3] &= ~0x00001FC0u;
    rec[2] |= (static_cast<uint32_t>(d.writemask & 0xFu) << 20);
    rec[3] |= (id << 6) | (file << 10) | (d.sat ? (1u << 12) : 0u);
}

bool alu_template(PsOp op, uint32_t rec[4], Slot slots[3]) {
    constexpr uint32_t kMov[4]    = {0x01C00530u, 0x301C0053u, 0x00F00005u, 0x000D0020u};
    constexpr uint32_t kMul[4]    = {0x0140B6D0u, 0x30080053u, 0x00F00005u, 0x00000020u};
    constexpr uint32_t kAdd[4]    = {0x00800530u, 0x30140924u, 0x00F00005u, 0x00000020u};
    constexpr uint32_t kSub[4]    = {0x80400530u, 0x30140924u, 0x00F00005u, 0x00000020u};
    constexpr uint32_t kMad[4]    = {0x00800530u, 0x30080053u, 0x00F00005u, 0x00000020u};
    constexpr uint32_t kPair[4]   = {0x01C00530u, 0x30080053u, 0x00F00005u, 0x00000020u};
    constexpr uint32_t kScalar[4] = {0x01C00530u, 0x301C0053u, 0x00F00005u, 0x00000020u};
    constexpr uint32_t kAbs[4]    = {0x00400538u, 0x30040053u, 0x00F00005u, 0x00090020u};
    constexpr uint32_t kCmp[4]    = {0x00800530u, 0x30040053u, 0x00F00005u, 0x00090020u};

    uint32_t subop = 0u;
    switch (op) {
        case PsOp::kMov: case PsOp::kFrc:
            __builtin_memcpy(rec, kMov, sizeof(kMov));
            slots[0] = Slot::kA;
            subop = (op == PsOp::kFrc) ? 0xEu : 0xDu;
            break;
        case PsOp::kMul:
            __builtin_memcpy(rec, kMul, sizeof(kMul));
            slots[0] = Slot::kA; slots[1] = Slot::kC;
            break;
        case PsOp::kAdd:
            __builtin_memcpy(rec, kAdd, sizeof(kAdd));
            slots[0] = Slot::kA; slots[1] = Slot::kB;
            break;
        case PsOp::kSub:
            __builtin_memcpy(rec, kSub, sizeof(kSub));
            slots[0] = Slot::kB; slots[1] = Slot::kA;
            break;
        case PsOp::kMad:
            __builtin_memcpy(rec, kMad, sizeof(kMad));
            slots[0] = Slot::kA; slots[1] = Slot::kC; slots[2] = Slot::kB;
            break;
        case PsOp::kMin: case PsOp::kMax: case PsOp::kDp3: case PsOp::kDp4:
            __builtin_memcpy(rec, kPair, sizeof(kPair));
            slots[0] = Slot::kA; slots[1] = Slot::kC;
            subop = (op == PsOp::kMin) ? 0xCu : (op == PsOp::kMax) ? 0xBu : (op == PsOp::kDp3) ? 2u : 3u;
            break;
        case PsOp::kExp2: case PsOp::kLog2: case PsOp::kRcp: case PsOp::kRsq:
            __builtin_memcpy(rec, kScalar, sizeof(kScalar));
            slots[0] = Slot::kA;
            subop = static_cast<uint32_t>(op) - static_cast<uint32_t>(PsOp::kExp2) + 4u;
            break;
        case PsOp::kAbs:
            __builtin_memcpy(rec, kAbs, sizeof(kAbs));
            slots[0] = Slot::kA; slots[1] = Slot::kC; slots[2] = Slot::kB;
            subop = 9u;
            break;
        case PsOp::kCmp:
            __builtin_memcpy(rec, kCmp, sizeof(kCmp));
            slots[0] = Slot::kA; slots[1] = Slot::kC; slots[2] = Slot::kB;
            subop = 9u;
            break;
        default:
            return false;
    }
    rec[3] = (rec[3] & ~0x000F0000u) | (subop << 16);
    return true;
}

// ---------------------------------------------------------------------------
// Shader pool (freestanding, no heap required)
// ---------------------------------------------------------------------------
constexpr uint32_t kMaxShaders = 32u;
struct ShaderSlot {
    Chrome9Shader body{};
    bool          in_use = false;
};
ShaderSlot g_shader_pool[kMaxShaders]{};

} // namespace

// ---------------------------------------------------------------------------
// Core Chrome9 PS ISA compiler (ported from chrome9_fragment.c)
// ---------------------------------------------------------------------------
bool ps_compile(const PsInst* insns, uint32_t count, const uint32_t* consts, uint32_t const_count,
                uint32_t tex_count, uint32_t varying_count, PsProgram& out) {
    if (!insns || count == 0u || count > kPsMaxAlu + kPsMaxTau ||
        const_count > kPsMaxConsts || tex_count > kPsMaxTextures || varying_count > kPsMaxVaryings) {
        return false;
    }
    out = PsProgram{};
    out.constant_count = const_count;
    out.texture_count  = tex_count;
    out.varying_count  = varying_count;
    if (consts && const_count > 0u) {
        __builtin_memcpy(out.constants, consts, const_count * 4u * sizeof(uint32_t));
    }

    // Map logical temps -> physical temps (0..11) and logical varyings -> dense coord slots.
    uint8_t phys_temp[32];
    int16_t temp_last_use[32];
    int16_t var_last_alu[kPsMaxVaryings];
    int16_t coord_last_tau[kPsMaxVaryings];
    uint8_t coord_for_var[kPsMaxVaryings];
    uint8_t coord_for_insn[kPsMaxAlu + kPsMaxTau];
    for (uint32_t i = 0; i < 32u; ++i) { phys_temp[i] = 0xFFu; temp_last_use[i] = -1; }
    for (uint32_t i = 0; i < kPsMaxVaryings; ++i) {
        var_last_alu[i] = -1;
        coord_last_tau[i] = -1;
        coord_for_var[i] = static_cast<uint8_t>(i);
        out.varying_logical[i] = static_cast<uint8_t>(i);
        out.varying_width[i] = 2u; // default 2D texcoord
    }

    uint32_t next_phys = 0u;
    uint32_t next_computed_coord = varying_count;

    for (uint32_t i = 0; i < count; ++i) {
        const PsInst& in = insns[i];
        const uint32_t nsrc = op_sources(in.op);
        if (nsrc == 0u) return false;
        if (in.dst.file == PsDstFile::kTemp) {
            if (in.dst.index >= 32u) return false;
            if (phys_temp[in.dst.index] == 0xFFu) {
                if (next_phys >= kPsMaxPhysTemps) return false;
                phys_temp[in.dst.index] = static_cast<uint8_t>(next_phys++);
            }
        } else if (in.dst.file == PsDstFile::kDepth) {
            out.depth_output = true;
        }
        for (uint32_t s = 0; s < nsrc; ++s) {
            const PsSrc& src = in.src[s];
            if (src.file == PsFile::kTemp) {
                if (src.index >= 32u || phys_temp[src.index] == 0xFFu) return false;
                temp_last_use[src.index] = static_cast<int16_t>(i);
            } else if (src.file == PsFile::kPrimary) {
                out.primary_used = true;
            } else if (src.file == PsFile::kVarying) {
                if (src.index >= varying_count) return false;
                uint8_t w = 1u;
                for (uint32_t c = 0; c < 4u; ++c) {
                    if (src.swizzle[c] < 4u && src.swizzle[c] + 1u > w) w = static_cast<uint8_t>(src.swizzle[c] + 1u);
                }
                if (w > out.varying_width[src.index]) out.varying_width[src.index] = w;
                if (in.op != PsOp::kTex) {
                    if (w > out.varying_alu_width[src.index]) out.varying_alu_width[src.index] = w;
                    var_last_alu[src.index] = static_cast<int16_t>(i);
                }
            }
        }
        if (in.op == PsOp::kTex) {
            if (in.src[0].file == PsFile::kTemp) {
                if (next_computed_coord >= kPsMaxVaryings) return false;
                coord_for_insn[i] = static_cast<uint8_t>(next_computed_coord++);
            } else if (in.src[0].file == PsFile::kVarying) {
                coord_for_insn[i] = coord_for_var[in.src[0].index];
            } else {
                return false;
            }
            coord_last_tau[coord_for_insn[i]] = static_cast<int16_t>(i);
        } else if (in.op == PsOp::kKill) {
            if (next_computed_coord >= kPsMaxVaryings) return false;
            coord_for_insn[i] = static_cast<uint8_t>(next_computed_coord++);
            coord_last_tau[coord_for_insn[i]] = static_cast<int16_t>(i);
        }
    }

    uint32_t alu_idx = 0u, tau_idx = 0u;
    int32_t prev_phase = -1; // 0 = ALU, 1 = TAU
    uint32_t alu_var_mask = 0u;
    uint32_t coord_mask = 0u;

    for (uint32_t i = 0; i < count; ++i) {
        const PsInst& in = insns[i];
        if (in.op == PsOp::kKill) {
            if (alu_idx >= kPsMaxAlu || tau_idx >= kPsMaxTau) return false;
            if (prev_phase == 1) out.controls[3u + (tau_idx - 1u) / 24u] |= (1u << ((tau_idx - 1u) % 24u));
            Slot slots[3]{};
            uint32_t* bridge = out.alu[alu_idx++];
            (void)alu_template(PsOp::kMov, bridge, slots);
            const uint32_t id = phys_temp[in.src[0].index];
            const bool rel = (temp_last_use[in.src[0].index] == static_cast<int16_t>(i));
            encode_source(bridge, in.src[0], id, Slot::kA, rel);
            bridge[2] = (bridge[2] & ~0x00F00000u) | (0xFu << 20);
            bridge[3] = (bridge[3] & ~0x00001FC0u) | (1u << 10) | (static_cast<uint32_t>(coord_for_insn[i]) << 6);
            out.controls[5u + (alu_idx - 1u) / 24u] |= (1u << ((alu_idx - 1u) % 24u));
            out.tau[tau_idx++] = 0x214001B1u | (1u << 28) | (static_cast<uint32_t>(coord_for_insn[i]) << 12);
            coord_mask |= (1u << coord_for_insn[i]);
            prev_phase = 1;
            continue;
        }
        if (in.op == PsOp::kTex) {
            if (tau_idx >= kPsMaxTau) return false;
            const bool computed = (in.src[0].file == PsFile::kTemp);
            const uint32_t cid = coord_for_insn[i];
            const uint32_t dst_p = phys_temp[in.dst.index];
            const uint32_t native_cid = cid | ((dst_p & 3u) << 4);
            const uint32_t tau_swz = computed ? 0x1B0u
                : (static_cast<uint32_t>(in.src[0].swizzle[0]) << 10) |
                  (static_cast<uint32_t>(in.src[0].swizzle[1]) << 8) |
                  (static_cast<uint32_t>(in.src[0].swizzle[2]) << 6) |
                  (static_cast<uint32_t>(in.src[0].swizzle[3]) << 4);
            if (computed) {
                if (alu_idx >= kPsMaxAlu) return false;
                if (prev_phase == 1) out.controls[3u + (tau_idx - 1u) / 24u] |= (1u << ((tau_idx - 1u) % 24u));
                Slot slots[3]{};
                uint32_t* bridge = out.alu[alu_idx++];
                (void)alu_template(PsOp::kMov, bridge, slots);
                const bool rel = (temp_last_use[in.src[0].index] == static_cast<int16_t>(i));
                encode_source(bridge, in.src[0], phys_temp[in.src[0].index], Slot::kA, rel);
                bridge[2] = (bridge[2] & ~0x00F00000u) | (0xFu << 20);
                bridge[3] = (bridge[3] & ~0x00001FC0u) | (1u << 10) | (cid << 6);
                prev_phase = 0;
            }
            if (prev_phase == 0) out.controls[5u + (alu_idx - 1u) / 24u] |= (1u << ((alu_idx - 1u) % 24u));
            const uint32_t tau_op = (in.flags & 1u) ? 0x20300000u : (in.flags & 2u) ? 0x20700000u : 0x20100000u;
            const bool rel_c = (coord_last_tau[cid] == static_cast<int16_t>(i));
            out.tau[tau_idx++] = tau_op | (rel_c ? (1u << 28) : 0u) |
                                 (static_cast<uint32_t>(in.sampler) << 24) |
                                 (dst_p << 16) | (native_cid << 12) | tau_swz | in.sampler;
            coord_mask |= (1u << cid);
            prev_phase = 1;
            continue;
        }

        if (alu_idx >= kPsMaxAlu) return false;
        if (prev_phase == 1) out.controls[3u + (tau_idx - 1u) / 24u] |= (1u << ((tau_idx - 1u) % 24u));
        Slot slots[3]{};
        uint32_t* rec = out.alu[alu_idx++];
        if (!alu_template(in.op, rec, slots)) return false;

        const uint32_t nsrc = op_sources(in.op);
        for (uint32_t s = 0; s < nsrc; ++s) {
            PsSrc packed = in.src[s];
            if (in.op == PsOp::kExp2 || in.op == PsOp::kLog2 || in.op == PsOp::kRcp || in.op == PsOp::kRsq) {
                packed.swizzle[3] = packed.swizzle[0];
                packed.swizzle[0] = packed.swizzle[1] = packed.swizzle[2] = 5u; // ZERO
            }
            if (in.op == PsOp::kDp3) packed.swizzle[3] = 5u;
            uint32_t id = 0u;
            bool rel = false;
            if (packed.file == PsFile::kTemp) {
                id = phys_temp[packed.index];
                rel = (temp_last_use[packed.index] == static_cast<int16_t>(i));
                for (uint32_t o = 0; o < nsrc; ++o) {
                    if (o != s && in.src[o].file == PsFile::kTemp &&
                        phys_temp[in.src[o].index] == id &&
                        static_cast<uint8_t>(slots[o]) > static_cast<uint8_t>(slots[s])) {
                        rel = false;
                    }
                }
            } else if (packed.file == PsFile::kConstant) {
                id = native_const(packed.index);
            } else if (packed.file == PsFile::kVarying) {
                id = coord_for_var[packed.index];
                alu_var_mask |= (1u << id);
                rel = (var_last_alu[packed.index] == static_cast<int16_t>(i));
                for (uint32_t o = s + 1u; o < nsrc; ++o) {
                    if (in.src[o].file == PsFile::kVarying && in.src[o].index == packed.index) rel = false;
                }
            } else if (packed.file == PsFile::kPrimary) {
                id = 0u;
            }
            encode_source(rec, packed, id, slots[s], rel);
        }
        if (in.op == PsOp::kAbs) {
            PsSrc neg = in.src[0];
            neg.neg = !neg.neg;
            const uint32_t id = (in.src[0].file == PsFile::kTemp) ? phys_temp[in.src[0].index]
                              : (in.src[0].file == PsFile::kConstant) ? native_const(in.src[0].index)
                              : (in.src[0].file == PsFile::kVarying) ? coord_for_var[in.src[0].index] : 0u;
            encode_source(rec, in.src[0], id, Slot::kC, false);
            encode_source(rec, neg, id, Slot::kB, false);
        }
        const uint32_t dst_p = (in.dst.file == PsDstFile::kTemp) ? phys_temp[in.dst.index] : in.dst.index;
        encode_dest(rec, in.dst, dst_p);
        prev_phase = 0;
    }

    out.alu_count = alu_idx;
    out.tau_count = tau_idx;
    out.tau_coordinate_mask = static_cast<uint8_t>(coord_mask);
    out.active_texture_count = (varying_count > tex_count) ? varying_count : tex_count;
    const uint32_t active0 = (next_computed_coord > out.active_texture_count) ? next_computed_coord : out.active_texture_count;
    const uint32_t bucket = resource_bucket(active0, next_phys);

    out.controls[0] = 0x90000000u | alu_var_mask | bucket;
    const bool starts_alu = (insns[0].op != PsOp::kTex) || (insns[0].src[0].file == PsFile::kTemp);
    if (starts_alu) out.controls[0] |= (1u << 18);
    out.controls[1] = 0x91000000u | coord_mask;
    out.controls[2] = 0x92000000u | (tau_idx << 16) | alu_idx;
    for (uint32_t i = 3u; i < 12u; ++i) {
        out.controls[i] |= ((0x90u + i) << 24);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Built-in fixed-function fragment shaders (0, 1, or 2 textures)
// ---------------------------------------------------------------------------
bool ps_build_fixed(uint32_t tex_units, const gpu::pipe::FixedUnit* u0, const gpu::pipe::FixedUnit* u1,
                    PsProgram& out) {
    PsInst insns[8]{};
    uint32_t n = 0u;
    uint32_t consts[8]{};
    uint32_t nconst = 0u;

    PsSrc primary{};
    primary.file = PsFile::kPrimary;

    if (tex_units == 0u) {
        // Untextured: MOV oC0, primary
        insns[n].op = PsOp::kMov;
        insns[n].dst = {PsDstFile::kColor, 0u, 0xFu, true};
        insns[n].src[0] = primary;
        ++n;
        return ps_compile(insns, n, nullptr, 0u, 0u, 0u, out);
    }

    // Sample unit 0 -> r0
    insns[n].op = PsOp::kTex;
    insns[n].sampler = 0u;
    insns[n].dst = {PsDstFile::kTemp, 0u, 0xFu, false};
    insns[n].src[0] = {PsFile::kVarying, 0u, {0, 1, 2, 3}, false};
    ++n;

    PsSrc r0{PsFile::kTemp, 0u, {0, 1, 2, 3}, false};
    const auto op0 = u0 ? static_cast<abi::PipeEnvOp>(u0->env.op_rgb) : abi::PipeEnvOp::kModulate;

    if (tex_units == 1u) {
        if (op0 == abi::PipeEnvOp::kReplace) {
            insns[n].op = PsOp::kMov;
            insns[n].dst = {PsDstFile::kColor, 0u, 0xFu, true};
            insns[n].src[0] = r0;
            ++n;
        } else if (op0 == abi::PipeEnvOp::kAdd) {
            insns[n].op = PsOp::kAdd;
            insns[n].dst = {PsDstFile::kColor, 0u, 0x7u, true};
            insns[n].src[0] = primary;
            insns[n].src[1] = r0;
            ++n;
            insns[n].op = PsOp::kMul;
            insns[n].dst = {PsDstFile::kColor, 0u, 0x8u, true};
            insns[n].src[0] = primary;
            insns[n].src[1] = r0;
            ++n;
        } else if (op0 == abi::PipeEnvOp::kInterpolate) {
            // rgb = primary * (1 - tex.a) + tex * tex.a; a = primary.a
            insns[n].op = PsOp::kSub;
            insns[n].dst = {PsDstFile::kTemp, 1u, 0x7u, false};
            insns[n].src[0] = r0;
            insns[n].src[1] = primary;
            ++n;
            insns[n].op = PsOp::kMad;
            insns[n].dst = {PsDstFile::kColor, 0u, 0x7u, true};
            insns[n].src[0] = {PsFile::kTemp, 1u, {0, 1, 2, 3}, false};
            insns[n].src[1] = {PsFile::kTemp, 0u, {3, 3, 3, 3}, false};
            insns[n].src[2] = primary;
            ++n;
            insns[n].op = PsOp::kMov;
            insns[n].dst = {PsDstFile::kColor, 0u, 0x8u, true};
            insns[n].src[0] = primary;
            ++n;
        } else {
            // Default: MODULATE (primary * tex0)
            insns[n].op = PsOp::kMul;
            insns[n].dst = {PsDstFile::kColor, 0u, 0xFu, true};
            insns[n].src[0] = primary;
            insns[n].src[1] = r0;
            ++n;
        }
        return ps_compile(insns, n, consts, nconst, 1u, 1u, out);
    }

    // 2 textures: sample unit 1 -> r1, combine unit 0 with primary -> r2, then unit 1 -> oC0
    insns[n].op = PsOp::kTex;
    insns[n].sampler = 1u;
    insns[n].dst = {PsDstFile::kTemp, 1u, 0xFu, false};
    insns[n].src[0] = {PsFile::kVarying, 1u, {0, 1, 2, 3}, false};
    ++n;

    PsSrc r1{PsFile::kTemp, 1u, {0, 1, 2, 3}, false};
    PsSrc r2{PsFile::kTemp, 2u, {0, 1, 2, 3}, false};

    insns[n].op = (op0 == abi::PipeEnvOp::kReplace) ? PsOp::kMov : PsOp::kMul;
    insns[n].dst = {PsDstFile::kTemp, 2u, 0xFu, true};
    insns[n].src[0] = r0;
    insns[n].src[1] = primary;
    ++n;

    const auto op1 = u1 ? static_cast<abi::PipeEnvOp>(u1->env.op_rgb) : abi::PipeEnvOp::kModulate;
    insns[n].op = (op1 == abi::PipeEnvOp::kAdd) ? PsOp::kAdd
                : (op1 == abi::PipeEnvOp::kReplace) ? PsOp::kMov : PsOp::kMul;
    insns[n].dst = {PsDstFile::kColor, 0u, 0xFu, true};
    insns[n].src[0] = r1;
    insns[n].src[1] = r2;
    ++n;

    return ps_compile(insns, n, consts, nconst, 2u, 2u, out);
}

// ---------------------------------------------------------------------------
// Programmable Fragment Shader IR -> Chrome9 PS compiler
// ---------------------------------------------------------------------------
gpu::pipe::Shader* pipe_shader_create(FbDev*, const gpu::shader::Module& ir) {
    using namespace gpu::shader;
    if (ir.stage != Stage::kFragment) return nullptr;

    ShaderSlot* slot = nullptr;
    for (auto& s : g_shader_pool) {
        if (!s.in_use) { slot = &s; break; }
    }
    if (!slot) return nullptr;

    Chrome9Shader sh{};
    sh.stage = Stage::kFragment;
    for (uint32_t i = 0; i < kPsMaxConsts; ++i) sh.const_cb0_map[i] = 0xFFu;

    uint32_t consts[kPsMaxConsts * 4u]{};
    uint32_t nconst = 0u;
    auto add_literal = [&](const uint32_t v[4], uint8_t& out_idx) -> bool {
        for (uint32_t i = 0; i < nconst; ++i) {
            if (sh.const_cb0_map[i] == 0xFFu &&
                consts[i * 4u + 0u] == v[0] && consts[i * 4u + 1u] == v[1] &&
                consts[i * 4u + 2u] == v[2] && consts[i * 4u + 3u] == v[3]) {
                out_idx = static_cast<uint8_t>(i);
                return true;
            }
        }
        if (nconst >= kPsMaxConsts) return false;
        out_idx = static_cast<uint8_t>(nconst);
        sh.const_cb0_map[nconst] = 0xFFu;
        for (uint32_t c = 0; c < 4u; ++c) consts[nconst * 4u + c] = v[c];
        ++nconst;
        ++sh.literal_count;
        return true;
    };
    auto add_cb0 = [&](uint32_t cb_idx, uint8_t& out_idx) -> bool {
        for (uint32_t i = 0; i < nconst; ++i) {
            if (sh.const_cb0_map[i] == cb_idx) {
                out_idx = static_cast<uint8_t>(i);
                return true;
            }
        }
        if (nconst >= kPsMaxConsts) return false;
        out_idx = static_cast<uint8_t>(nconst);
        sh.const_cb0_map[nconst] = cb_idx;
        ++nconst;
        ++sh.cb0_const_count;
        return true;
    };

    // Map IR inputs: semantic kColor0 -> Primary, kTexCoord0..7 -> Varying 0..7
    uint32_t max_var = 0u;
    auto map_src = [&](const Src& s, PsSrc& out) -> bool {
        if (s.rel != kNoRel || s.abs) return false;
        out = PsSrc{};
        out.neg = s.neg;
        for (uint32_t c = 0; c < 4u; ++c) out.swizzle[c] = swz_comp(s.swizzle, c);
        switch (s.file) {
            case File::kTemp:
                if (s.index >= 32u) return false;
                out.file = PsFile::kTemp;
                out.index = static_cast<uint8_t>(s.index);
                return true;
            case File::kInput: {
                if (s.index >= ir.inputs.size()) return false;
                const auto& io = ir.inputs[s.index];
                if (io.sem == Sem::kColor && io.index == 0u) {
                    out.file = PsFile::kPrimary;
                    out.index = 0u;
                    return true;
                }
                if (io.sem == Sem::kTexCoord && io.index < kPsMaxVaryings) {
                    out.file = PsFile::kVarying;
                    out.index = static_cast<uint8_t>(io.index);
                    if (io.index + 1u > max_var) max_var = io.index + 1u;
                    return true;
                }
                return false;
            }
            case File::kConst: {
                if (s.buf != 0u) return false;
                uint8_t idx = 0;
                if (!add_cb0(s.index, idx)) return false;
                out.file = PsFile::kConstant;
                out.index = idx;
                return true;
            }
            case File::kImm: {
                if (s.index * 4u + 3u >= ir.imm.size()) return false;
                uint8_t idx = 0;
                if (!add_literal(&ir.imm[s.index * 4u], idx)) return false;
                out.file = PsFile::kConstant;
                out.index = idx;
                return true;
            }
            default:
                return false;
        }
    };

    PsInst insns[kPsMaxAlu + kPsMaxTau]{};
    uint32_t n = 0u;
    uint32_t max_tex = 0u;

    for (const auto& inst : ir.code) {
        if (n >= kPsMaxAlu + kPsMaxTau) return nullptr;
        if (inst.op == Op::kNop || inst.op == Op::kRet) continue;

        PsInst pi{};
        bool mapped = true;
        switch (inst.op) {
            case Op::kMov:   pi.op = PsOp::kMov; break;
            case Op::kAdd:   pi.op = PsOp::kAdd; break;
            case Op::kMul:   pi.op = PsOp::kMul; break;
            case Op::kMad:   pi.op = PsOp::kMad; break;
            case Op::kDp3:   pi.op = PsOp::kDp3; break;
            case Op::kDp4:   pi.op = PsOp::kDp4; break;
            case Op::kMin:   pi.op = PsOp::kMin; break;
            case Op::kMax:   pi.op = PsOp::kMax; break;
            case Op::kRcp:   pi.op = PsOp::kRcp; break;
            case Op::kRsq:   pi.op = PsOp::kRsq; break;
            case Op::kExp2:  pi.op = PsOp::kExp2; break;
            case Op::kLog2:  pi.op = PsOp::kLog2; break;
            case Op::kFract: pi.op = PsOp::kFrc; break;
            case Op::kTex:
                if (inst.unit >= kPsMaxTextures) return nullptr;
                pi.op = PsOp::kTex;
                pi.sampler = static_cast<uint8_t>(inst.unit);
                sh.tex_mask |= (1u << inst.unit);
                if (inst.unit + 1u > max_tex) max_tex = inst.unit + 1u;
                break;
            case Op::kKill:
                pi.op = PsOp::kKill;
                break;
            default:
                mapped = false;
                break;
        }
        if (!mapped) return nullptr;

        if (pi.op != PsOp::kKill) {
            if (inst.dst.rel != kNoRel) return nullptr;
            pi.dst.writemask = inst.dst.mask;
            pi.dst.sat = inst.dst.sat;
            if (inst.dst.file == File::kTemp) {
                if (inst.dst.index >= 32u) return nullptr;
                pi.dst.file = PsDstFile::kTemp;
                pi.dst.index = static_cast<uint8_t>(inst.dst.index);
            } else if (inst.dst.file == File::kOutput) {
                if (inst.dst.index >= ir.outputs.size()) return nullptr;
                const auto& io = ir.outputs[inst.dst.index];
                if (io.sem == Sem::kColor && io.index == 0u) {
                    pi.dst.file = PsDstFile::kColor;
                    pi.dst.index = 0u;
                } else if (io.sem == Sem::kDepth) {
                    pi.dst.file = PsDstFile::kDepth;
                    pi.dst.index = 0u;
                } else {
                    return nullptr;
                }
            } else {
                return nullptr;
            }
        }

        const uint32_t nsrc = op_sources(pi.op);
        for (uint32_t s = 0; s < nsrc; ++s) {
            if (!map_src(inst.src[s], pi.src[s])) return nullptr;
        }
        // Chrome9 slot C cannot carry negate; swap A/C for commutative MUL/MIN/MAX/DP3/DP4.
        if ((pi.op == PsOp::kMul || pi.op == PsOp::kMin || pi.op == PsOp::kMax ||
             pi.op == PsOp::kDp3 || pi.op == PsOp::kDp4) && pi.src[1].neg && !pi.src[0].neg) {
            const PsSrc tmp = pi.src[0];
            pi.src[0] = pi.src[1];
            pi.src[1] = tmp;
        }
        insns[n++] = pi;
    }

    if (!ps_compile(insns, n, consts, nconst, max_tex, max_var, sh.ps)) {
        return nullptr;
    }
    sh.valid = true;
    slot->in_use = true;
    slot->body = sh;
    return reinterpret_cast<gpu::pipe::Shader*>(&slot->body);
}

void pipe_shader_destroy(FbDev*, gpu::pipe::Shader* sh) {
    if (!sh) return;
    for (auto& s : g_shader_pool) {
        if (reinterpret_cast<gpu::pipe::Shader*>(&s.body) == sh) {
            s.in_use = false;
            s.body.valid = false;
            return;
        }
    }
}

} // namespace fb::chrome9
