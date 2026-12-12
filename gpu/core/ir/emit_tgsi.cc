// GfxIr to ASCII TGSI shader backend for VirtIO-VirGL
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/ir/ir.h"

namespace gpu::core::ir {
namespace {

struct StrBuf {
    char*  buf;
    size_t cap, pos;
    bool   overflow;

    void putc(char c) {
        if (pos + 1u < cap) buf[pos++] = c;
        else overflow = true;
    }

    void puts(const char* s) {
        while (*s != '\0') putc(*s++);
    }

    void put_u32(uint32_t v) {
        char tmp[12];
        size_t n = 0;
        if (v == 0u) { putc('0'); return; }
        while (v > 0u) {
            tmp[n++] = static_cast<char>('0' + (v % 10u));
            v /= 10u;
        }
        while (n > 0u) putc(tmp[--n]);
    }

    void put_hex32(uint32_t v) {
        static constexpr char kHex[] = "0123456789abcdef";
        puts("0x");
        for (int s = 28; s >= 0; s -= 4) putc(kHex[(v >> s) & 0xFu]);
    }
};

const char* sem_name(Semantic s) {
    switch (s) {
        case Semantic::kPosition: return "POSITION";
        case Semantic::kColor:    return "COLOR";
        case Semantic::kGeneric0: return "GENERIC[0]";
        case Semantic::kGeneric1: return "GENERIC[1]";
        default:                  return nullptr;
    }
}

const char* interp_name(InterpMode m) {
    switch (m) {
        case InterpMode::kColor:       return "COLOR";
        case InterpMode::kPerspective: return "PERSPECTIVE";
        case InterpMode::kFlat:        return "CONSTANT";
        default:                       return nullptr;
    }
}

uint32_t f32_bits(float f) {
    union { float fv; uint32_t uv; } x;
    x.fv = f;
    return x.uv;
}

} // namespace

size_t emit_tgsi(const IrModule& mod, char* out, size_t out_cap) {
    if (!out || out_cap < 16u) return 0u;
    StrBuf sb{out, out_cap, 0u, false};

    sb.puts(mod.stage == ShaderStage::kVertex ? "VERT\n" : "FRAG\n");

    // 1. Input declarations
    for (uint8_t i = 0; i < mod.in_count; ++i) {
        const IrIoDecl& d = mod.inputs[i];
        sb.puts("DCL IN["); sb.put_u32(d.slot); sb.putc(']');
        if (const char* sn = sem_name(d.sem)) {
            sb.puts(", "); sb.puts(sn);
            if (const char* in = interp_name(d.interp)) {
                sb.puts(", "); sb.puts(in);
            }
        }
        sb.putc('\n');
    }

    // 2. Output declarations
    for (uint8_t i = 0; i < mod.out_count; ++i) {
        const IrIoDecl& d = mod.outputs[i];
        sb.puts("DCL OUT["); sb.put_u32(d.slot); sb.putc(']');
        if (const char* sn = sem_name(d.sem)) {
            sb.puts(", "); sb.puts(sn);
        }
        sb.putc('\n');
    }

    // 3. Sampler & sampler view declarations
    for (uint8_t s = 0; s < 8u; ++s) {
        if ((mod.sampler_mask & (1u << s)) != 0u) {
            sb.puts("DCL SAMP["); sb.put_u32(s); sb.puts("]\n");
            sb.puts("DCL SVIEW["); sb.put_u32(s); sb.puts("], 2D, FLOAT\n");
        }
    }

    // 4. Assign TEMP indices & IMM indices to live SSA instructions.
    int16_t temp_of[kMaxInsts];
    int16_t imm_of[kMaxInsts];
    uint32_t temp_count = 0u, imm_count = 0u;
    for (uint16_t i = 0; i < mod.inst_count; ++i) {
        temp_of[i] = -1;
        imm_of[i]  = -1;
        const IrInst& ins = mod.insts[i];
        if (ins.op == IrOp::kConst) {
            imm_of[i] = static_cast<int16_t>(imm_count++);
        } else if (ins.op != IrOp::kNop && ins.op != IrOp::kLoadIn &&
                   ins.op != IrOp::kStoreOut && ins.op != IrOp::kKill) {
            // Check if result is only consumed by a single kStoreOut (can emit directly to OUT[])
            uint32_t uses = 0u;
            int16_t only_store = -1;
            for (uint16_t j = static_cast<uint16_t>(i + 1u); j < mod.inst_count; ++j) {
                const IrInst& u = mod.insts[j];
                if (u.src[0] == i || u.src[1] == i || u.src[2] == i) {
                    ++uses;
                    if (u.op == IrOp::kStoreOut && u.src[0] == i) only_store = static_cast<int16_t>(j);
                }
            }
            if (!(uses == 1u && only_store >= 0)) {
                temp_of[i] = static_cast<int16_t>(temp_count++);
            }
        }
    }

    if (temp_count == 1u) {
        sb.puts("DCL TEMP[0]\n");
    } else if (temp_count > 1u) {
        sb.puts("DCL TEMP[0.."); sb.put_u32(temp_count - 1u); sb.puts("]\n");
    }

    // 5. Emit IMM declarations
    for (uint16_t i = 0; i < mod.inst_count; ++i) {
        if (imm_of[i] >= 0) {
            const IrInst& ins = mod.insts[i];
            sb.puts("IMM["); sb.put_u32(static_cast<uint32_t>(imm_of[i]));
            sb.puts("] FLT32 {");
            for (int c = 0; c < 4; ++c) {
                if (c > 0) sb.puts(", ");
                sb.put_hex32(f32_bits(ins.imm[c]));
            }
            sb.puts("}\n");
        }
    }

    auto put_src = [&](uint16_t id) {
        if (id >= mod.inst_count) { sb.puts("TEMP[0]"); return; }
        const IrInst& s = mod.insts[id];
        if (s.op == IrOp::kLoadIn) {
            sb.puts("IN["); sb.put_u32(s.slot); sb.putc(']');
        } else if (imm_of[id] >= 0) {
            sb.puts("IMM["); sb.put_u32(static_cast<uint32_t>(imm_of[id])); sb.putc(']');
        } else if (temp_of[id] >= 0) {
            sb.puts("TEMP["); sb.put_u32(static_cast<uint32_t>(temp_of[id])); sb.putc(']');
        } else {
            sb.puts("TEMP[0]");
        }
    };

    // 6. Emit TGSI instructions
    uint32_t pc = 0u;
    bool emitted_direct[kMaxInsts]{};
    for (uint16_t i = 0; i < mod.inst_count; ++i) {
        const IrInst& ins = mod.insts[i];
        if (ins.op == IrOp::kNop || ins.op == IrOp::kConst || ins.op == IrOp::kLoadIn) continue;

        if (ins.op == IrOp::kStoreOut) {
            const uint16_t v = ins.src[0];
            if (v < mod.inst_count && emitted_direct[v]) continue;
            sb.put_u32(pc++); sb.puts(": MOV OUT["); sb.put_u32(ins.slot); sb.puts("], ");
            put_src(v); sb.putc('\n');
            continue;
        }

        // Determine destination: direct OUT[slot] if temp_of[i] < 0, else TEMP[temp_of[i]]
        int16_t out_slot = -1;
        if (temp_of[i] < 0 && ins.op != IrOp::kKill) {
            for (uint16_t j = static_cast<uint16_t>(i + 1u); j < mod.inst_count; ++j) {
                if (mod.insts[j].op == IrOp::kStoreOut && mod.insts[j].src[0] == i) {
                    out_slot = static_cast<int16_t>(mod.insts[j].slot);
                    emitted_direct[i] = true;
                    break;
                }
            }
        }

        auto put_dst = [&]() {
            if (out_slot >= 0) { sb.puts("OUT["); sb.put_u32(static_cast<uint32_t>(out_slot)); sb.putc(']'); }
            else               { sb.puts("TEMP["); sb.put_u32(static_cast<uint32_t>(temp_of[i])); sb.putc(']'); }
        };

        sb.put_u32(pc++); sb.puts(": ");
        switch (ins.op) {
            case IrOp::kMov:
                sb.puts("MOV "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.putc('\n');
                break;
            case IrOp::kAdd:
                sb.puts("ADD "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.puts(", "); put_src(ins.src[1]); sb.putc('\n');
                break;
            case IrOp::kSub:
                sb.puts("SUB "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.puts(", "); put_src(ins.src[1]); sb.putc('\n');
                break;
            case IrOp::kMul:
                sb.puts("MUL "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.puts(", "); put_src(ins.src[1]); sb.putc('\n');
                break;
            case IrOp::kMad:
                sb.puts("MAD "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.puts(", "); put_src(ins.src[1]); sb.puts(", "); put_src(ins.src[2]); sb.putc('\n');
                break;
            case IrOp::kDp3:
                sb.puts("DP3 "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.puts(", "); put_src(ins.src[1]); sb.putc('\n');
                break;
            case IrOp::kDp4:
                sb.puts("DP4 "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.puts(", "); put_src(ins.src[1]); sb.putc('\n');
                break;
            case IrOp::kRcp:
                sb.puts("RCP "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.putc('\n');
                break;
            case IrOp::kRsq:
                sb.puts("RSQ "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.putc('\n');
                break;
            case IrOp::kMin:
                sb.puts("MIN "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.puts(", "); put_src(ins.src[1]); sb.putc('\n');
                break;
            case IrOp::kMax:
                sb.puts("MAX "); put_dst(); sb.puts(", "); put_src(ins.src[0]); sb.puts(", "); put_src(ins.src[1]); sb.putc('\n');
                break;
            case IrOp::kTex2d:
                sb.puts("TEX "); put_dst(); sb.puts(", "); put_src(ins.src[0]);
                sb.puts(", SAMP["); sb.put_u32(ins.slot); sb.puts("], 2D\n");
                break;
            case IrOp::kKill:
                sb.puts("KILL_IF "); put_src(ins.src[0]); sb.putc('\n');
                break;
            default:
                break;
        }
    }

    sb.put_u32(pc); sb.puts(": END\n");
    if (sb.overflow) return 0u;
    out[sb.pos] = '\0';
    return sb.pos;
}

} // namespace gpu::core::ir
