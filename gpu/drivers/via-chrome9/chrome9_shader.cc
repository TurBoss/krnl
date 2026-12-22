// VIA Chrome9 HD (VX900): Full Pixel Shader (PS) & Vertex Shader (VS) ISA encoders and IR compilers
// Ported from René Rebe's Linux DRM Chrome9 driver (chrome9_fragment.c, chrome9_vertex.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-chrome9/chrome9_internal.h"
#include "core/shader/ir.h"

namespace fb::chrome9 {

namespace {

// ===========================================================================
// Pixel Shader (PS) ISA helpers (chrome9_fragment.c)
// ===========================================================================
enum class Slot : uint8_t { kB = 0, kC = 1, kA = 2 };

uint32_t ps_op_sources(PsOp op) {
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

uint32_t ps_src_file_bits(const PsSrc& s) {
    switch (s.file) {
        case PsFile::kTemp:     return 0u;
        case PsFile::kPrimary:  return 1u;
        case PsFile::kConstant: return 2u;
        case PsFile::kVarying:
        case PsFile::kPosition: return 3u;
    }
    return 0u;
}

uint32_t ps_resource_bucket(uint32_t active0, uint32_t phys) {
    uint32_t mode = 0u;
    if (active0 <= 4u && phys <= 3u) mode = 3u;
    else if (active0 <= 5u && phys <= 4u) mode = 2u;
    else if (active0 <= 8u && phys <= 6u) mode = 1u;
    return mode << 15;
}

void ps_encode_source(uint32_t rec[4], const PsSrc& s, uint32_t id, Slot slot, bool release) {
    const uint32_t mod  = s.neg ? 8u : 0u;
    const uint32_t file = ps_src_file_bits(s);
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

void ps_encode_dest(uint32_t rec[4], const PsDst& d, uint32_t phys_id) {
    const uint32_t file = (d.file == PsDstFile::kTemp) ? 0u : 2u;
    const uint32_t id   = (d.file == PsDstFile::kColor) ? d.index
                        : (d.file == PsDstFile::kDepth) ? 4u : phys_id;
    rec[2] &= ~0x00F00000u;
    rec[3] &= ~0x00001FC0u;
    rec[2] |= (static_cast<uint32_t>(d.writemask & 0xFu) << 20);
    rec[3] |= (id << 6) | (file << 10) | (d.sat ? (1u << 12) : 0u);
}

void ps_relocate_position(uint32_t rec[4], uint8_t slots, uint8_t id) {
    if (slots & (1u << static_cast<uint8_t>(Slot::kA))) rec[2] = (rec[2] & ~0x00003F00u) | (static_cast<uint32_t>(id) << 8);
    if (slots & (1u << static_cast<uint8_t>(Slot::kC))) rec[1] = (rec[1] & ~0x0003F000u) | (static_cast<uint32_t>(id) << 12);
    if (slots & (1u << static_cast<uint8_t>(Slot::kB))) rec[0] = (rec[0] & ~0x003F0000u) | (static_cast<uint32_t>(id) << 16);
}

bool ps_alu_template(PsOp op, uint32_t rec[4], Slot slots[3]) {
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

// One ALU record reads at most one distinct texture-class (T or MISC) register on VX900.
// Split any excess varying reads into temporary MOVs before encoding.
uint32_t ps_split_read_ports(const PsInst* in, uint32_t count, PsInst* out, uint32_t cap) {
    bool used_temp[32]{};
    for (uint32_t i = 0; i < count; ++i) {
        if (in[i].dst.file == PsDstFile::kTemp && in[i].dst.index < 32u) used_temp[in[i].dst.index] = true;
        for (uint32_t s = 0; s < 3u; ++s) {
            if (in[i].src[s].file == PsFile::kTemp && in[i].src[s].index < 32u) used_temp[in[i].src[s].index] = true;
        }
    }
    int32_t free_t = 31;
    uint32_t n = 0u;
    for (uint32_t i = 0; i < count; ++i) {
        PsInst cur = in[i];
        const uint32_t nsrc = ps_op_sources(cur.op);
        if (cur.op != PsOp::kTex && cur.op != PsOp::kKill && nsrc >= 2u) {
            bool has_pos = false;
            int32_t kept_var = -1;
            for (uint32_t s = 0; s < nsrc; ++s) {
                if (cur.src[s].file == PsFile::kPosition) has_pos = true;
                else if (cur.src[s].file == PsFile::kVarying && static_cast<int32_t>(cur.src[s].index) > kept_var) {
                    kept_var = cur.src[s].index;
                }
            }
            for (uint32_t s = 0; s < nsrc; ++s) {
                if (cur.src[s].file != PsFile::kVarying) continue;
                if (!has_pos && static_cast<int32_t>(cur.src[s].index) == kept_var) continue;
                while (free_t >= 0 && used_temp[free_t]) --free_t;
                if (free_t < 0 || n + 1u >= cap) return 0u;
                const uint8_t t = static_cast<uint8_t>(free_t--);
                used_temp[t] = true;
                PsInst mov{};
                mov.op = PsOp::kMov;
                mov.dst = {PsDstFile::kTemp, t, 0xFu, false};
                mov.src[0] = {PsFile::kVarying, cur.src[s].index, {0, 1, 2, 3}, false};
                out[n++] = mov;
                const uint8_t vidx = cur.src[s].index;
                for (uint32_t o = s; o < nsrc; ++o) {
                    if (cur.src[o].file == PsFile::kVarying && cur.src[o].index == vidx) {
                        cur.src[o].file = PsFile::kTemp;
                        cur.src[o].index = t;
                    }
                }
            }
        }
        if (n >= cap) return 0u;
        out[n++] = cur;
    }
    return n;
}

// ===========================================================================
// Vertex Shader (VS) ISA helpers (chrome9_vertex.c)
// ===========================================================================
constexpr uint32_t kVsUnifiedInput    = 32u;
constexpr uint32_t kVsUnifiedTemp     = 64u;
constexpr uint32_t kVsUnifiedInt      = 96u;
constexpr uint32_t kVsUnifiedBool     = 112u;
constexpr uint32_t kVsUnifiedLiteral  = 129u;
constexpr uint32_t kVsUnifiedConst    = 256u;

constexpr uint32_t kVsDestAddress     = 0x01u;
constexpr uint32_t kVsDestTemp        = 0x10u;
constexpr uint32_t kVsDestD0          = 0x22u;
constexpr uint32_t kVsDestD1          = 0x23u;
constexpr uint32_t kVsDestBfd0        = 0x24u;
constexpr uint32_t kVsDestPointSize   = 0x27u;
constexpr uint32_t kVsDestT           = 0x28u;
constexpr uint32_t kVsDestPosition    = 0xA0u;

constexpr uint32_t kVsLitOne          = 0x00206490u;
constexpr uint32_t kVsLitZero         = 0x00206DB4u;
constexpr uint32_t kVsFlowTaken       = 0x00280000u;
constexpr uint32_t kVsFlowNotTaken    = 0x00300000u;
constexpr uint32_t kVsElseSrc         = 0x0020A490u;
constexpr uint32_t kVsIdentity        = 0x14Cu;
constexpr uint32_t kVsIntSelect       = 0x154u;

constexpr uint32_t kVsFinalizer[5][4] = {
    {0x00201B6Cu, 0x00000000u, 0x00000000u, 0x00280108u},
    {0x00200150u, 0x00101B6Cu, 0x00201B6Cu, 0x001C0107u},
    {0x0010014Cu, 0x00380150u, 0x00384154u, 0x0004021Fu},
    {0x0020014Cu, 0x00000000u, 0x00000000u, 0x0008020Fu},
    {0x0020014Cu, 0x00000000u, 0x00000000u, 0x0008020Fu},
};

uint32_t vs_native_op(VsOp op) {
    switch (op) {
        case VsOp::kMov:  return 4u;
        case VsOp::kAdd: case VsOp::kSub: case VsOp::kMul: case VsOp::kMad: return 2u;
        case VsOp::kDp3: case VsOp::kDp4: case VsOp::kDph: return 3u;
        case VsOp::kMin:  return 9u;
        case VsOp::kMax: case VsOp::kAbs: return 8u;
        case VsOp::kSge:  return 10u;
        case VsOp::kSlt:  return 11u;
        case VsOp::kSgn:  return 12u;
        case VsOp::kFrc:  return 7u;
        case VsOp::kFlr:  return 6u;
        case VsOp::kRcp:  return 20u;
        case VsOp::kRsq:  return 21u;
        case VsOp::kExp2: return 16u;
        case VsOp::kLog2: return 18u;
        case VsOp::kArl:  return 5u;
        case VsOp::kRep:  return 28u;
        case VsOp::kIf: case VsOp::kElse: return 29u;
        default:          return 4u;
    }
}

uint32_t vs_src_count(VsOp op) {
    switch (op) {
        case VsOp::kMov: case VsOp::kAbs: case VsOp::kSgn: case VsOp::kFrc:
        case VsOp::kFlr: case VsOp::kRcp: case VsOp::kRsq: case VsOp::kExp2:
        case VsOp::kLog2: case VsOp::kArl: case VsOp::kRep: case VsOp::kIf:
            return 1u;
        case VsOp::kAdd: case VsOp::kSub: case VsOp::kMul: case VsOp::kDp3:
        case VsOp::kDp4: case VsOp::kDph: case VsOp::kMin: case VsOp::kMax:
        case VsOp::kSge: case VsOp::kSlt:
            return 2u;
        case VsOp::kMad:
            return 3u;
        default:
            return 0u;
    }
}

uint8_t vs_sel(const VsInst& in, uint32_t s, uint32_t lane) {
    if (lane == 3u && in.op == VsOp::kDp3) return 5u; // ZERO
    if (lane == 3u && s == 0u && in.op == VsOp::kDph) return 4u; // ONE
    return in.src[s].swizzle[lane];
}

uint32_t vs_src_word(const uint8_t* phys, const VsInst& in, uint32_t s, bool neg_extra) {
    const VsSrc& src = in.src[s];
    uint32_t word = 0u;
    bool any_reg = false;
    for (uint32_t lane = 0; lane < 4u; ++lane) {
        const uint8_t sel = vs_sel(in, s, lane);
        word |= static_cast<uint32_t>(sel) << (11u - 3u * lane);
        if (sel < 4u) any_reg = true;
    }
    uint32_t unified = kVsUnifiedLiteral;
    if (any_reg) {
        if (src.file == VsFile::kTemp)          unified = kVsUnifiedTemp + phys[src.index];
        else if (src.file == VsFile::kInput)    unified = kVsUnifiedInput + src.index;
        else if (src.file == VsFile::kConstant) unified = kVsUnifiedConst + src.index;
    }
    return (unified << 14) | word | ((src.neg ^ neg_extra) ? 1u : 0u);
}

uint32_t vs_dst_word(uint32_t op, bool sat, uint32_t dest, uint32_t mask) {
    return (op << 17) | (sat ? (1u << 14) : 0u) | (dest << 4) | (mask & 0xFu);
}

// ===========================================================================
// Shader pool (freestanding, no heap required)
// ===========================================================================
constexpr uint32_t kMaxShaders = 48u;
struct ShaderSlot {
    Chrome9Shader body{};
    bool          in_use = false;
};
ShaderSlot g_shader_pool[kMaxShaders]{};

} // namespace

// ===========================================================================
// Core Chrome9 PS ISA compiler (ported from chrome9_fragment.c)
// ===========================================================================
bool ps_compile(const PsInst* raw_insns, uint32_t raw_count, const uint32_t* consts, uint32_t const_count,
                uint32_t tex_count, uint32_t varying_count, PsProgram& out) {
    if (!raw_insns || raw_count == 0u || const_count > kPsMaxConsts ||
        tex_count > kPsMaxTextures || varying_count > kPsMaxVaryings) {
        return false;
    }

    PsInst split_buf[kPsMaxAlu + kPsMaxTau]{};
    const uint32_t count = ps_split_read_ports(raw_insns, raw_count, split_buf, kPsMaxAlu + kPsMaxTau);
    if (count == 0u) return false;
    const PsInst* insns = split_buf;

    out = PsProgram{};
    out.constant_count = const_count;
    out.texture_count  = tex_count;
    out.varying_count  = varying_count;
    out.color_outputs  = 1u;
    if (consts && const_count > 0u) {
        __builtin_memcpy(out.constants, consts, const_count * 4u * sizeof(uint32_t));
    }

    uint8_t phys_temp[32];
    int16_t temp_last_use[32];
    int16_t var_last_alu[kPsMaxVaryings];
    int16_t coord_last_tau[kPsMaxVaryings];
    uint8_t coord_for_var[kPsMaxVaryings];
    uint8_t coord_for_insn[kPsMaxAlu + kPsMaxTau];
    int16_t pos_last_alu = -1;
    uint8_t pos_slots[kPsMaxAlu]{};

    for (uint32_t i = 0; i < 32u; ++i) { phys_temp[i] = 0xFFu; temp_last_use[i] = -1; }
    for (uint32_t i = 0; i < kPsMaxVaryings; ++i) {
        var_last_alu[i] = -1;
        coord_last_tau[i] = -1;
        coord_for_var[i] = static_cast<uint8_t>(i);
        out.varying_logical[i] = static_cast<uint8_t>(i);
        out.varying_width[i] = 2u;
    }

    uint32_t next_phys = 0u;
    uint32_t next_computed_coord = varying_count;

    for (uint32_t i = 0; i < count; ++i) {
        const PsInst& in = insns[i];
        const uint32_t nsrc = ps_op_sources(in.op);
        if (nsrc == 0u) return false;
        if (in.dst.file == PsDstFile::kTemp) {
            if (in.dst.index >= 32u) return false;
            if (phys_temp[in.dst.index] == 0xFFu) {
                if (next_phys >= kPsMaxPhysTemps) return false;
                phys_temp[in.dst.index] = static_cast<uint8_t>(next_phys++);
            }
        } else if (in.dst.file == PsDstFile::kColor) {
            if (in.dst.index >= kMaxMrtTargets) return false;
            if (in.dst.index + 1u > out.color_outputs) out.color_outputs = static_cast<uint8_t>(in.dst.index + 1u);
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
            } else if (src.file == PsFile::kPosition) {
                out.position_used = true;
                pos_last_alu = static_cast<int16_t>(i);
            } else if (src.file == PsFile::kVarying) {
                if (src.index >= varying_count) return false;
                uint8_t w = (in.op == PsOp::kTex && (in.flags & 2u)) ? 4u : 1u;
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
    int32_t prev_phase = -1;
    uint32_t alu_var_mask = 0u;
    uint32_t coord_mask = 0u;

    for (uint32_t i = 0; i < count; ++i) {
        const PsInst& in = insns[i];
        if (in.op == PsOp::kKill) {
            if (alu_idx >= kPsMaxAlu || tau_idx >= kPsMaxTau) return false;
            if (prev_phase == 1) out.controls[3u + (tau_idx - 1u) / 24u] |= (1u << ((tau_idx - 1u) % 24u));
            Slot slots[3]{};
            uint32_t* bridge = out.alu[alu_idx++];
            (void)ps_alu_template(PsOp::kMov, bridge, slots);
            const uint32_t id = phys_temp[in.src[0].index];
            const bool rel = (temp_last_use[in.src[0].index] == static_cast<int16_t>(i));
            ps_encode_source(bridge, in.src[0], id, Slot::kA, rel);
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
                (void)ps_alu_template(PsOp::kMov, bridge, slots);
                const bool rel = (temp_last_use[in.src[0].index] == static_cast<int16_t>(i));
                ps_encode_source(bridge, in.src[0], phys_temp[in.src[0].index], Slot::kA, rel);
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
        const uint32_t cur_alu = alu_idx++;
        uint32_t* rec = out.alu[cur_alu];
        if (!ps_alu_template(in.op, rec, slots)) return false;

        uint8_t misc_mask = 0u;
        const uint32_t nsrc = ps_op_sources(in.op);
        for (uint32_t s = 0; s < nsrc; ++s) {
            PsSrc packed = in.src[s];
            if (in.op == PsOp::kExp2 || in.op == PsOp::kLog2 || in.op == PsOp::kRcp || in.op == PsOp::kRsq) {
                packed.swizzle[3] = packed.swizzle[0];
                packed.swizzle[0] = packed.swizzle[1] = packed.swizzle[2] = 5u;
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
            } else if (packed.file == PsFile::kPosition) {
                id = 3u;
                misc_mask |= static_cast<uint8_t>(1u << static_cast<uint8_t>(slots[s]));
                rel = (pos_last_alu == static_cast<int16_t>(i)) && (in.op != PsOp::kAbs);
            }
            ps_encode_source(rec, packed, id, slots[s], rel);
        }
        if (in.op == PsOp::kAbs) {
            PsSrc neg = in.src[0];
            neg.neg = !neg.neg;
            const uint32_t id = (in.src[0].file == PsFile::kTemp) ? phys_temp[in.src[0].index]
                              : (in.src[0].file == PsFile::kConstant) ? native_const(in.src[0].index)
                              : (in.src[0].file == PsFile::kVarying) ? coord_for_var[in.src[0].index]
                              : (in.src[0].file == PsFile::kPosition) ? 3u : 0u;
            ps_encode_source(rec, in.src[0], id, Slot::kC, false);
            ps_encode_source(rec, neg, id, Slot::kB,
                             in.src[0].file == PsFile::kPosition && pos_last_alu == static_cast<int16_t>(i));
            if (in.src[0].file == PsFile::kPosition) {
                misc_mask |= static_cast<uint8_t>((1u << static_cast<uint8_t>(Slot::kC)) |
                                                  (1u << static_cast<uint8_t>(Slot::kB)));
            }
        }
        pos_slots[cur_alu] = misc_mask;
        const uint32_t dst_p = (in.dst.file == PsDstFile::kTemp) ? phys_temp[in.dst.index] : in.dst.index;
        ps_encode_dest(rec, in.dst, dst_p);
        prev_phase = 0;
    }

    out.alu_count = alu_idx;
    out.tau_count = tau_idx;
    out.tau_coordinate_mask = static_cast<uint8_t>(coord_mask);
    out.active_texture_count = (varying_count > tex_count) ? varying_count : tex_count;
    const uint32_t active0 = ((next_computed_coord > out.active_texture_count) ? next_computed_coord : out.active_texture_count) +
                             (out.position_used ? 1u : 0u);
    const uint32_t bucket = ps_resource_bucket(active0, next_phys);

    if (out.position_used) {
        out.position_id = (bucket == 0x18000u) ? 3u : (bucket == 0x10000u) ? 4u : (bucket == 0x08000u) ? 7u : 15u;
        for (uint32_t i = 0; i < alu_idx; ++i) {
            if (pos_slots[i] != 0u) ps_relocate_position(out.alu[i], pos_slots[i], out.position_id);
        }
    }

    out.controls[0] = 0x90000000u | alu_var_mask | bucket;
    if (out.position_used) {
        out.controls[0] |= (1u << 19);
        if (out.position_id != 15u) out.controls[0] |= (1u << out.position_id);
    }
    const bool starts_alu = (insns[0].op != PsOp::kTex) || (insns[0].src[0].file == PsFile::kTemp);
    if (starts_alu) out.controls[0] |= (1u << 18);
    out.controls[1] = 0x91000000u | coord_mask;
    if (out.position_used && out.position_id == 15u) out.controls[1] |= (1u << 23);
    out.controls[2] = 0x92000000u | (tau_idx << 16) | alu_idx;
    for (uint32_t i = 3u; i < 12u; ++i) out.controls[i] |= ((0x90u + i) << 24);
    return true;
}

// ===========================================================================
// Built-in fixed-function fragment shaders (0, 1, or 2 textures)
// ===========================================================================
bool ps_build_fixed(uint32_t tex_units, const gpu::pipe::FixedUnit* u0, const gpu::pipe::FixedUnit* u1,
                    PsProgram& out) {
    PsInst insns[8]{};
    uint32_t n = 0u;
    PsSrc primary{};
    primary.file = PsFile::kPrimary;

    if (tex_units == 0u) {
        insns[n].op = PsOp::kMov;
        insns[n].dst = {PsDstFile::kColor, 0u, 0xFu, true};
        insns[n].src[0] = primary;
        ++n;
        return ps_compile(insns, n, nullptr, 0u, 0u, 0u, out);
    }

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
            insns[n].src[0] = primary; insns[n].src[1] = r0;
            ++n;
            insns[n].op = PsOp::kMul;
            insns[n].dst = {PsDstFile::kColor, 0u, 0x8u, true};
            insns[n].src[0] = primary; insns[n].src[1] = r0;
            ++n;
        } else if (op0 == abi::PipeEnvOp::kInterpolate) {
            insns[n].op = PsOp::kSub;
            insns[n].dst = {PsDstFile::kTemp, 1u, 0x7u, false};
            insns[n].src[0] = r0; insns[n].src[1] = primary;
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
            insns[n].op = PsOp::kMul;
            insns[n].dst = {PsDstFile::kColor, 0u, 0xFu, true};
            insns[n].src[0] = primary; insns[n].src[1] = r0;
            ++n;
        }
        return ps_compile(insns, n, nullptr, 0u, 1u, 1u, out);
    }

    insns[n].op = PsOp::kTex;
    insns[n].sampler = 1u;
    insns[n].dst = {PsDstFile::kTemp, 1u, 0xFu, false};
    insns[n].src[0] = {PsFile::kVarying, 1u, {0, 1, 2, 3}, false};
    ++n;

    PsSrc r1{PsFile::kTemp, 1u, {0, 1, 2, 3}, false};
    PsSrc r2{PsFile::kTemp, 2u, {0, 1, 2, 3}, false};
    insns[n].op = (op0 == abi::PipeEnvOp::kReplace) ? PsOp::kMov : PsOp::kMul;
    insns[n].dst = {PsDstFile::kTemp, 2u, 0xFu, true};
    insns[n].src[0] = r0; insns[n].src[1] = primary;
    ++n;

    const auto op1 = u1 ? static_cast<abi::PipeEnvOp>(u1->env.op_rgb) : abi::PipeEnvOp::kModulate;
    insns[n].op = (op1 == abi::PipeEnvOp::kAdd) ? PsOp::kAdd
                : (op1 == abi::PipeEnvOp::kReplace) ? PsOp::kMov : PsOp::kMul;
    insns[n].dst = {PsDstFile::kColor, 0u, 0xFu, true};
    insns[n].src[0] = r1; insns[n].src[1] = r2;
    ++n;
    return ps_compile(insns, n, nullptr, 0u, 2u, 2u, out);
}

// ===========================================================================
// Core Chrome9 VS ISA compiler (ported from chrome9_vertex.c)
// ===========================================================================
bool vs_compile(const VsInst* insns, uint32_t count, const uint32_t* consts, uint32_t const_count,
                uint32_t input_count, uint32_t clip_mask, bool point_size, VsProgram& out) {
    if (!insns || count == 0u || count > kVsMaxInsns || input_count == 0u ||
        input_count > kVsMaxInputs || const_count > kVsMaxConsts) {
        return false;
    }
    out = VsProgram{};
    out.input_count       = input_count;
    out.constant_count    = const_count;
    out.clip_mask         = clip_mask;
    out.writes_point_size = point_size;
    if (consts && const_count > 0u) {
        __builtin_memcpy(out.constants, consts, const_count * 4u * sizeof(uint32_t));
    }

    uint8_t phys[32];
    for (uint32_t i = 0; i < 32u; ++i) phys[i] = 0xFFu;
    uint32_t next_phys = 0u;
    uint32_t pos_writes = 0u;
    uint32_t max_var = 0u;

    for (uint32_t i = 0; i < count; ++i) {
        const VsInst& in = insns[i];
        if (in.dst.file == VsDstFile::kPosition) ++pos_writes;
        else if (in.dst.file == VsDstFile::kPrimary) out.writes_primary = true;
        else if (in.dst.file == VsDstFile::kVarying && in.dst.index + 1u > max_var) max_var = in.dst.index + 1u;
        else if (in.dst.file == VsDstFile::kTemp) {
            if (in.dst.index >= 32u) return false;
            if (phys[in.dst.index] == 0xFFu) {
                if (next_phys >= kVsMaxPhysTemps) return false;
                phys[in.dst.index] = static_cast<uint8_t>(next_phys++);
            }
        }
    }
    if (pos_writes == 0u) return false;
    const bool pos_direct = (pos_writes == 1u);
    uint8_t pos_temp = 0xFFu;
    if (!pos_direct) {
        if (next_phys >= kVsMaxPhysTemps) return false;
        pos_temp = static_cast<uint8_t>(next_phys++);
    }

    auto emit = [&](const uint32_t rec[4]) -> bool {
        if (out.record_count >= kVsMaxRecords) return false;
        __builtin_memcpy(out.records[out.record_count++], rec, 16u);
        return true;
    };

    struct FlowFrame { uint32_t rec; uint32_t else_rec; bool has_else; };
    FlowFrame frames[16]{};
    uint32_t depth = 0u;
    int32_t last_input_rec = -1;

    for (uint32_t i = 0; i < count; ++i) {
        const VsInst& in = insns[i];
        if (in.op == VsOp::kIf || in.op == VsOp::kRep) {
            if (depth >= 16u) return false;
            out.flow = true;
            frames[depth] = {out.record_count, 0u, false};
            ++depth;
            uint32_t rec[4] = {0u, kVsFlowTaken | (1u << 10), kVsFlowNotTaken, vs_native_op(in.op) << 17};
            rec[0] = (in.op == VsOp::kRep)
                ? ((kVsUnifiedInt + in.src[0].index) << 14) | kVsIntSelect
                : ((kVsUnifiedBool + in.src[0].index) << 14) | kVsIdentity;
            if (!emit(rec)) return false;
            continue;
        }
        if (in.op == VsOp::kElse) {
            if (depth == 0u) return false;
            auto& f = frames[depth - 1u];
            out.records[f.rec][2] = kVsFlowNotTaken | ((out.record_count + 1u - f.rec) << 10);
            f.has_else = true;
            f.else_rec = out.record_count;
            uint32_t rec[4] = {kVsElseSrc, kVsFlowTaken, 0u, vs_native_op(VsOp::kElse) << 17};
            if (!emit(rec)) return false;
            continue;
        }
        if (in.op == VsOp::kEndIf || in.op == VsOp::kEndRep) {
            if (depth == 0u) return false;
            auto& f = frames[--depth];
            if (in.op == VsOp::kEndIf) {
                if (f.has_else) out.records[f.else_rec][1] = kVsFlowTaken | ((out.record_count - f.else_rec) << 10);
                else out.records[f.rec][2] = kVsFlowNotTaken | ((out.record_count - f.rec) << 10);
            } else {
                out.records[f.rec][2] = kVsFlowNotTaken | ((out.record_count - f.rec - 1u) << 10);
            }
            continue;
        }

        const uint32_t nsrc = vs_src_count(in.op);
        for (uint32_t s = 0; s < nsrc; ++s) {
            if (in.src[s].file == VsFile::kInput) last_input_rec = static_cast<int32_t>(out.record_count);
        }

        uint32_t dest = kVsDestTemp;
        bool sat = in.dst.sat;
        switch (in.dst.file) {
            case VsDstFile::kTemp:        dest = kVsDestTemp + phys[in.dst.index]; break;
            case VsDstFile::kPosition:    dest = pos_direct ? kVsDestPosition : (kVsDestTemp + pos_temp); break;
            case VsDstFile::kPrimary:     dest = kVsDestD0; sat = true; break;
            case VsDstFile::kBackPrimary: dest = kVsDestBfd0; sat = true; break;
            case VsDstFile::kPointSize:   dest = kVsDestPointSize; break;
            case VsDstFile::kAddress:     dest = kVsDestAddress; break;
            case VsDstFile::kClipDist:    dest = kVsDestT + max_var + (in.dst.index / 3u); break;
            case VsDstFile::kVarying:     dest = kVsDestT + in.dst.index; break;
        }

        uint32_t rec[4]{};
        rec[0] = vs_src_word(phys, in, 0u, false);
        if (in.op == VsOp::kAdd || in.op == VsOp::kSub) {
            rec[1] = kVsLitOne;
            rec[2] = vs_src_word(phys, in, 1u, in.op == VsOp::kSub);
        } else if (in.op == VsOp::kMul) {
            rec[1] = vs_src_word(phys, in, 1u, false);
            rec[2] = kVsLitZero;
        } else if (in.op == VsOp::kMad) {
            rec[1] = vs_src_word(phys, in, 1u, false);
            rec[2] = vs_src_word(phys, in, 2u, false);
        } else if (in.op == VsOp::kAbs) {
            rec[1] = vs_src_word(phys, in, 0u, true);
        } else if (nsrc > 1u) {
            rec[1] = vs_src_word(phys, in, 1u, false);
        }
        rec[3] = vs_dst_word(vs_native_op(in.op), sat, dest, in.dst.writemask);
        for (uint32_t s = 0; s < nsrc; ++s) {
            if (in.src[s].relative != 0u) rec[3] |= (3u + in.src[s].relative) << 24;
        }
        if (!emit(rec)) return false;
    }

    if (depth != 0u || last_input_rec < 0) return false;

    // Emit oD0/oD1 literal fills, deferred position move, and 5-record vendor finalizer.
    constexpr uint32_t kFillD0[4] = {kVsLitZero, 0u, 0u, (4u << 17) | (1u << 14) | (kVsDestD0 << 4) | 0xFu};
    constexpr uint32_t kFillD1[4] = {kVsLitZero, 0u, 0u, (4u << 17) | (1u << 14) | (kVsDestD1 << 4) | 0xFu};
    if (!out.writes_primary && !emit(kFillD0)) return false;
    if (!emit(kFillD1)) return false;

    if (!pos_direct) {
        const uint32_t pm[4] = {
            ((kVsUnifiedTemp + pos_temp) << 14) | kVsIdentity, 0u, 0u,
            vs_dst_word(4u, false, kVsDestPosition, 0xFu),
        };
        if (!emit(pm)) return false;
    }
    for (uint32_t i = 0; i < 5u; ++i) {
        if (!emit(kVsFinalizer[i])) return false;
    }

    out.active_count   = out.record_count - 2u;
    out.physical_temps = (next_phys > 1u) ? next_phys : 1u;
    out.a60 = 0x60800000u | (out.active_count - 1u);
    out.a61 = (out.physical_temps <= 8u) ? 0x61800000u : 0x61000000u;
    out.a62 = 0x62008000u | ((input_count - 1u) << 20) | static_cast<uint32_t>(last_input_rec);
    return true;
}

// ===========================================================================
// Programmable Shader IR -> Chrome9 VS / PS compiler (pipe_shader_create)
// ===========================================================================
namespace {

bool compile_ir_vs(const gpu::shader::Module& ir, Chrome9Shader& sh) {
    using namespace gpu::shader;
    sh.stage = Stage::kVertex;
    for (uint32_t i = 0; i < kVsMaxConsts; ++i) sh.const_cb0_map[i] = 0xFFu;

    uint32_t consts[kVsMaxConsts * 4u]{};
    uint32_t nconst = 0u;
    auto add_lit = [&](const uint32_t v[4], uint8_t& idx) -> bool {
        for (uint32_t i = 0; i < nconst; ++i) {
            if (sh.const_cb0_map[i] == 0xFFu && consts[i * 4u] == v[0] && consts[i * 4u + 1u] == v[1] &&
                consts[i * 4u + 2u] == v[2] && consts[i * 4u + 3u] == v[3]) {
                idx = static_cast<uint8_t>(i);
                return true;
            }
        }
        if (nconst >= kVsMaxConsts) return false;
        idx = static_cast<uint8_t>(nconst);
        sh.const_cb0_map[nconst] = 0xFFu;
        for (uint32_t c = 0; c < 4u; ++c) consts[nconst * 4u + c] = v[c];
        ++nconst; ++sh.literal_count;
        return true;
    };
    auto add_cb0 = [&](uint32_t cb_idx, uint8_t& idx) -> bool {
        for (uint32_t i = 0; i < nconst; ++i) {
            if (sh.const_cb0_map[i] == cb_idx) { idx = static_cast<uint8_t>(i); return true; }
        }
        if (nconst >= kVsMaxConsts) return false;
        idx = static_cast<uint8_t>(nconst);
        sh.const_cb0_map[nconst] = cb_idx;
        ++nconst; ++sh.cb0_const_count;
        return true;
    };

    if (ir.inputs.size() == 0u || ir.inputs.size() > kVsMaxInputs) return false;
    sh.vs_in_count = static_cast<uint32_t>(ir.inputs.size());
    for (uint32_t i = 0; i < sh.vs_in_count; ++i) {
        sh.vs_in_loc[i] = static_cast<uint8_t>(ir.inputs[i].index);
    }

    auto map_src = [&](const Src& s, VsSrc& out) -> bool {
        if (s.rel != kNoRel || s.abs) return false;
        out = VsSrc{};
        out.neg = s.neg;
        for (uint32_t c = 0; c < 4u; ++c) out.swizzle[c] = swz_comp(s.swizzle, c);
        switch (s.file) {
            case File::kTemp:
                if (s.index >= 32u) return false;
                out.file = VsFile::kTemp; out.index = static_cast<uint8_t>(s.index); return true;
            case File::kInput:
                if (s.index >= sh.vs_in_count) return false;
                out.file = VsFile::kInput; out.index = static_cast<uint8_t>(s.index); return true;
            case File::kConst: {
                if (s.buf != 0u) return false;
                uint8_t idx = 0;
                if (!add_cb0(s.index, idx)) return false;
                out.file = VsFile::kConstant; out.index = idx; return true;
            }
            case File::kImm: {
                if (s.index * 4u + 3u >= ir.imm.size()) return false;
                uint8_t idx = 0;
                if (!add_lit(&ir.imm[s.index * 4u], idx)) return false;
                out.file = VsFile::kConstant; out.index = idx; return true;
            }
            default: return false;
        }
    };

    VsInst insns[kVsMaxInsns]{};
    uint32_t n = 0u;
    uint32_t clip_mask = 0u;
    bool point_size = false;

    for (const auto& inst : ir.code) {
        if (n >= kVsMaxInsns) return false;
        if (inst.op == Op::kNop || inst.op == Op::kRet) continue;

        VsInst vi{};
        switch (inst.op) {
            case Op::kMov:   vi.op = VsOp::kMov; break;
            case Op::kAdd:   vi.op = VsOp::kAdd; break;
            case Op::kMul:   vi.op = VsOp::kMul; break;
            case Op::kMad:   vi.op = VsOp::kMad; break;
            case Op::kDp3:   vi.op = VsOp::kDp3; break;
            case Op::kDp4:   vi.op = VsOp::kDp4; break;
            case Op::kMin:   vi.op = VsOp::kMin; break;
            case Op::kMax:   vi.op = VsOp::kMax; break;
            case Op::kSge:   vi.op = VsOp::kSge; break;
            case Op::kSlt:   vi.op = VsOp::kSlt; break;
            case Op::kSign:  vi.op = VsOp::kSgn; break;
            case Op::kFract: vi.op = VsOp::kFrc; break;
            case Op::kFloor: vi.op = VsOp::kFlr; break;
            case Op::kRcp:   vi.op = VsOp::kRcp; break;
            case Op::kRsq:   vi.op = VsOp::kRsq; break;
            case Op::kExp2:  vi.op = VsOp::kExp2; break;
            case Op::kLog2:  vi.op = VsOp::kLog2; break;
            default: return false;
        }
        if (inst.dst.rel != kNoRel) return false;
        vi.dst.writemask = inst.dst.mask;
        vi.dst.sat = inst.dst.sat;
        if (inst.dst.file == File::kTemp) {
            if (inst.dst.index >= 32u) return false;
            vi.dst.file = VsDstFile::kTemp;
            vi.dst.index = static_cast<uint8_t>(inst.dst.index);
        } else if (inst.dst.file == File::kOutput) {
            if (inst.dst.index >= ir.outputs.size()) return false;
            const auto& io = ir.outputs[inst.dst.index];
            if (io.sem == Sem::kPosition)       { vi.dst.file = VsDstFile::kPosition; vi.dst.index = 0u; }
            else if (io.sem == Sem::kColor && io.index == 0u) { vi.dst.file = VsDstFile::kPrimary; vi.dst.index = 0u; }
            else if (io.sem == Sem::kTexCoord && io.index < kPsMaxVaryings) {
                vi.dst.file = VsDstFile::kVarying; vi.dst.index = static_cast<uint8_t>(io.index);
            } else if (io.sem == Sem::kClipDist && io.index < kVsMaxClipPlanes) {
                vi.dst.file = VsDstFile::kClipDist; vi.dst.index = static_cast<uint8_t>(io.index);
                clip_mask |= (1u << io.index);
            } else if (io.sem == Sem::kPointSize) {
                vi.dst.file = VsDstFile::kPointSize; vi.dst.index = 0u; point_size = true;
            } else return false;
        } else {
            return false;
        }
        const uint32_t nsrc = vs_src_count(vi.op);
        for (uint32_t s = 0; s < nsrc; ++s) {
            if (!map_src(inst.src[s], vi.src[s])) return false;
        }
        insns[n++] = vi;
    }
    return vs_compile(insns, n, consts, nconst, sh.vs_in_count, clip_mask, point_size, sh.vs);
}

bool compile_ir_fs(const gpu::shader::Module& ir, Chrome9Shader& sh) {
    using namespace gpu::shader;
    sh.stage = Stage::kFragment;
    for (uint32_t i = 0; i < kPsMaxConsts; ++i) sh.const_cb0_map[i] = 0xFFu;

    uint32_t consts[kPsMaxConsts * 4u]{};
    uint32_t nconst = 0u;
    auto add_lit = [&](const uint32_t v[4], uint8_t& idx) -> bool {
        for (uint32_t i = 0; i < nconst; ++i) {
            if (sh.const_cb0_map[i] == 0xFFu && consts[i * 4u] == v[0] && consts[i * 4u + 1u] == v[1] &&
                consts[i * 4u + 2u] == v[2] && consts[i * 4u + 3u] == v[3]) {
                idx = static_cast<uint8_t>(i);
                return true;
            }
        }
        if (nconst >= kPsMaxConsts) return false;
        idx = static_cast<uint8_t>(nconst);
        sh.const_cb0_map[nconst] = 0xFFu;
        for (uint32_t c = 0; c < 4u; ++c) consts[nconst * 4u + c] = v[c];
        ++nconst; ++sh.literal_count;
        return true;
    };
    auto add_cb0 = [&](uint32_t cb_idx, uint8_t& idx) -> bool {
        for (uint32_t i = 0; i < nconst; ++i) {
            if (sh.const_cb0_map[i] == cb_idx) { idx = static_cast<uint8_t>(i); return true; }
        }
        if (nconst >= kPsMaxConsts) return false;
        idx = static_cast<uint8_t>(nconst);
        sh.const_cb0_map[nconst] = cb_idx;
        ++nconst; ++sh.cb0_const_count;
        return true;
    };

    uint32_t max_var = 0u;
    auto map_src = [&](const Src& s, PsSrc& out) -> bool {
        if (s.rel != kNoRel || s.abs) return false;
        out = PsSrc{};
        out.neg = s.neg;
        for (uint32_t c = 0; c < 4u; ++c) out.swizzle[c] = swz_comp(s.swizzle, c);
        switch (s.file) {
            case File::kTemp:
                if (s.index >= 32u) return false;
                out.file = PsFile::kTemp; out.index = static_cast<uint8_t>(s.index); return true;
            case File::kInput: {
                if (s.index >= ir.inputs.size()) return false;
                const auto& io = ir.inputs[s.index];
                if (io.sem == Sem::kColor && io.index == 0u) {
                    out.file = PsFile::kPrimary; out.index = 0u; return true;
                }
                if (io.sem == Sem::kFragCoord) {
                    out.file = PsFile::kPosition; out.index = 0u; return true;
                }
                if (io.sem == Sem::kTexCoord && io.index < kPsMaxVaryings) {
                    out.file = PsFile::kVarying; out.index = static_cast<uint8_t>(io.index);
                    if (io.index + 1u > max_var) max_var = io.index + 1u;
                    return true;
                }
                return false;
            }
            case File::kConst: {
                if (s.buf != 0u) return false;
                uint8_t idx = 0;
                if (!add_cb0(s.index, idx)) return false;
                out.file = PsFile::kConstant; out.index = idx; return true;
            }
            case File::kImm: {
                if (s.index * 4u + 3u >= ir.imm.size()) return false;
                uint8_t idx = 0;
                if (!add_lit(&ir.imm[s.index * 4u], idx)) return false;
                out.file = PsFile::kConstant; out.index = idx; return true;
            }
            default: return false;
        }
    };

    PsInst insns[kPsMaxAlu + kPsMaxTau]{};
    uint32_t n = 0u;
    uint32_t max_tex = 0u;
    uint8_t scratch_t = 28u;

    for (const auto& inst : ir.code) {
        if (n + 2u >= kPsMaxAlu + kPsMaxTau) return false;
        if (inst.op == Op::kNop || inst.op == Op::kRet) continue;

        auto map_dst = [&](PsDst& d) -> bool {
            if (inst.dst.rel != kNoRel) return false;
            d.writemask = inst.dst.mask;
            d.sat = inst.dst.sat;
            if (inst.dst.file == File::kTemp) {
                if (inst.dst.index >= 28u) return false;
                d.file = PsDstFile::kTemp; d.index = static_cast<uint8_t>(inst.dst.index); return true;
            }
            if (inst.dst.file == File::kOutput) {
                if (inst.dst.index >= ir.outputs.size()) return false;
                const auto& io = ir.outputs[inst.dst.index];
                if (io.sem == Sem::kColor && io.index < kMaxMrtTargets) {
                    d.file = PsDstFile::kColor; d.index = static_cast<uint8_t>(io.index); return true;
                }
                if (io.sem == Sem::kDepth) {
                    d.file = PsDstFile::kDepth; d.index = 0u; return true;
                }
            }
            return false;
        };

        // Composite lowerings: Floor = x - frc(x), Div = x * rcp(y), Sqrt = x * rsq(x), Pow = exp2(y * log2(x))
        if (inst.op == Op::kFloor) {
            PsSrc s0{}; PsDst dst{};
            if (!map_src(inst.src[0], s0) || !map_dst(dst)) return false;
            insns[n++] = {PsOp::kFrc, 0u, 0u, {PsDstFile::kTemp, scratch_t, 0xFu, false}, {s0, {}, {}}};
            insns[n++] = {PsOp::kSub, 0u, 0u, dst, {s0, {PsFile::kTemp, scratch_t, {0, 1, 2, 3}, false}, {}}};
            continue;
        }
        if (inst.op == Op::kDiv) {
            PsSrc s0{}, s1{}; PsDst dst{};
            if (!map_src(inst.src[0], s0) || !map_src(inst.src[1], s1) || !map_dst(dst)) return false;
            insns[n++] = {PsOp::kRcp, 0u, 0u, {PsDstFile::kTemp, scratch_t, 0xFu, false}, {s1, {}, {}}};
            insns[n++] = {PsOp::kMul, 0u, 0u, dst, {s0, {PsFile::kTemp, scratch_t, {0, 0, 0, 0}, false}, {}}};
            continue;
        }
        if (inst.op == Op::kSqrt) {
            PsSrc s0{}; PsDst dst{};
            if (!map_src(inst.src[0], s0) || !map_dst(dst)) return false;
            insns[n++] = {PsOp::kRsq, 0u, 0u, {PsDstFile::kTemp, scratch_t, 0xFu, false}, {s0, {}, {}}};
            insns[n++] = {PsOp::kMul, 0u, 0u, dst, {s0, {PsFile::kTemp, scratch_t, {0, 0, 0, 0}, false}, {}}};
            continue;
        }
        if (inst.op == Op::kPow) {
            PsSrc s0{}, s1{}; PsDst dst{};
            if (!map_src(inst.src[0], s0) || !map_src(inst.src[1], s1) || !map_dst(dst)) return false;
            if (n + 3u >= kPsMaxAlu + kPsMaxTau) return false;
            insns[n++] = {PsOp::kLog2, 0u, 0u, {PsDstFile::kTemp, scratch_t, 0xFu, false}, {s0, {}, {}}};
            insns[n++] = {PsOp::kMul,  0u, 0u, {PsDstFile::kTemp, scratch_t, 0xFu, false},
                          {s1, {PsFile::kTemp, scratch_t, {0, 0, 0, 0}, false}, {}}};
            insns[n++] = {PsOp::kExp2, 0u, 0u, dst, {{PsFile::kTemp, scratch_t, {0, 0, 0, 0}, false}, {}, {}}};
            continue;
        }

        PsInst pi{};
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
            case Op::kSel:   pi.op = PsOp::kCmp; break;
            case Op::kTex:
            case Op::kTxb:
            case Op::kTxp:
                if (inst.unit >= kPsMaxTextures) return false;
                pi.op = PsOp::kTex;
                pi.sampler = static_cast<uint8_t>(inst.unit);
                pi.flags = (inst.op == Op::kTxb) ? 1u : (inst.op == Op::kTxp) ? 2u : 0u;
                sh.tex_mask |= (1u << inst.unit);
                if (inst.unit + 1u > max_tex) max_tex = inst.unit + 1u;
                break;
            case Op::kKill:
                pi.op = PsOp::kKill;
                break;
            default:
                return false;
        }

        if (pi.op != PsOp::kKill && !map_dst(pi.dst)) return false;
        const uint32_t nsrc = ps_op_sources(pi.op);
        for (uint32_t s = 0; s < nsrc; ++s) {
            if (!map_src(inst.src[s], pi.src[s])) return false;
        }
        if ((pi.op == PsOp::kMul || pi.op == PsOp::kMin || pi.op == PsOp::kMax ||
             pi.op == PsOp::kDp3 || pi.op == PsOp::kDp4) && pi.src[1].neg && !pi.src[0].neg) {
            const PsSrc tmp = pi.src[0]; pi.src[0] = pi.src[1]; pi.src[1] = tmp;
        }
        insns[n++] = pi;
    }

    return ps_compile(insns, n, consts, nconst, max_tex, max_var, sh.ps);
}

} // namespace

gpu::pipe::Shader* pipe_shader_create(FbDev*, const gpu::shader::Module& ir) {
    using namespace gpu::shader;
    if (ir.stage != Stage::kFragment && ir.stage != Stage::kVertex) return nullptr;

    ShaderSlot* slot = nullptr;
    for (auto& s : g_shader_pool) {
        if (!s.in_use) { slot = &s; break; }
    }
    if (!slot) return nullptr;

    Chrome9Shader sh{};
    const bool ok = (ir.stage == Stage::kVertex) ? compile_ir_vs(ir, sh) : compile_ir_fs(ir, sh);
    if (!ok) return nullptr;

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
