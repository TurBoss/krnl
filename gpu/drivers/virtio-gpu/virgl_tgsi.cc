// gpu::shader::Module -> TGSI text compiler for VirtIO-GPU VirGL
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/virtio-gpu/virgl_internal.h"

namespace fb::virgl {
namespace {

using namespace gpu::shader;

struct Emitter {
    gpu::Vec<char>& out;
    bool ok = true;

    void ch(char c) {
        if (ok && !out.push(c)) ok = false;
    }
    void str(const char* s) {
        if (!ok || !s) return;
        size_t n = 0;
        while (s[n]) ++n;
        if (!out.append(s, n)) ok = false;
    }
    void u32(uint32_t v) {
        char buf[16];
        int n = 0;
        if (v == 0u) {
            ch('0');
            return;
        }
        while (v > 0u) {
            buf[n++] = static_cast<char>('0' + (v % 10u));
            v /= 10u;
        }
        while (n-- > 0) ch(buf[n]);
    }
    void nl() { ch('\n'); }
};

const char* tex_target_name(TexTarget t) {
    switch (t) {
        case TexTarget::k1D:            return "1D";
        case TexTarget::kBuffer:        return "1D"; // buffer textures are bound as 1D textures
        case TexTarget::k2D:            return "2D";
        case TexTarget::k3D:            return "3D";
        case TexTarget::kCube:          return "CUBE";
        case TexTarget::k1DArray:       return "1D_ARRAY";
        case TexTarget::k2DArray:       return "2D_ARRAY";
        case TexTarget::kCubeArray:     return "CUBEARRAY";
        case TexTarget::kRect:          return "RECT";
        case TexTarget::kShadow1D:      return "SHADOW1D";
        case TexTarget::kShadow2D:      return "SHADOW2D";
        case TexTarget::kShadowCube:    return "SHADOWCUBE";
        case TexTarget::kShadow2DArray: return "SHADOW2D_ARRAY";
        case TexTarget::kShadowRect:    return "SHADOWRECT";
        case TexTarget::kShadow1DArray: return "SHADOW1D_ARRAY";
        case TexTarget::kShadowCubeArray: return "SHADOWCUBEARRAY";
        default:                        return "2D";
    }
}

const char* interp_name(Interp in) {
    switch (in) {
        case Interp::kFlat:          return "CONSTANT";
        case Interp::kNoPerspective: return "LINEAR";
        default:                     return "PERSPECTIVE";
    }
}

void emit_sem(Emitter& e, Sem sem, uint8_t idx, bool is_fs_out) {
    switch (sem) {
        case Sem::kPosition:   e.str("POSITION"); break;
        case Sem::kColor:
            if (is_fs_out && idx == 0u) e.str("COLOR");
            else { e.str("COLOR["); e.u32(idx); e.ch(']'); }
            break;
        case Sem::kBackColor:  e.str("BCOLOR["); e.u32(idx); e.ch(']'); break;
        case Sem::kGeneric:    e.str("GENERIC["); e.u32(idx); e.ch(']'); break;
        case Sem::kTexCoord:   e.str("GENERIC["); e.u32(16u + idx); e.ch(']'); break;
        case Sem::kFog:        e.str("FOG"); break;
        case Sem::kPointSize:  e.str("PSIZE"); break;
        case Sem::kClipDist:   e.str("CLIPDIST["); e.u32(idx); e.ch(']'); break;
        case Sem::kFragCoord:  e.str("POSITION"); break;
        case Sem::kFrontFace:  e.str("FACE"); break;
        case Sem::kPointCoord: e.str("PCOORD"); break;
        case Sem::kDepth:      e.str("POSITION"); break; // handled explicitly as OUT[i], POSITION/DEPTH
        default:               e.str("GENERIC[0]"); break;
    }
}

constexpr char kComp[4] = {'x', 'y', 'z', 'w'};

void emit_mask(Emitter& e, uint8_t mask) {
    if ((mask & 0xFu) == 0xFu) return;
    e.ch('.');
    for (int c = 0; c < 4; ++c) {
        if ((mask >> c) & 1u) e.ch(kComp[c]);
    }
}

void emit_swizzle(Emitter& e, uint8_t sw) {
    if (sw == kSwzId) return;
    e.ch('.');
    for (int c = 0; c < 4; ++c) e.ch(kComp[swz_comp(sw, c)]);
}

void emit_rel_addr(Emitter& e, uint32_t reg, uint8_t comp) {
    e.str("UARL ADDR[0].x, TEMP[");
    e.u32(reg);
    e.str("].");
    e.ch(kComp[comp & 3u]);
    e.nl();
}

void emit_dst(Emitter& e, const Module& m, const Dst& d, bool force_depth_z) {
    switch (d.file) {
        case File::kTemp:
            e.str("TEMP[");
            if (d.rel != kNoRel) e.str("ADDR[0].x+");
            e.u32(d.index);
            e.ch(']');
            break;
        case File::kOutput:
            e.str("OUT[");
            e.u32(d.index);
            e.ch(']');
            if (force_depth_z || (d.index < m.outputs.size() && m.outputs[d.index].sem == Sem::kDepth)) {
                e.str(".z");
                return;
            }
            break;
        default:
            e.str("TEMP[0]");
            break;
    }
    emit_mask(e, d.mask);
}

void emit_src(Emitter& e, const Module& m, const Src& s, const uint32_t* sv_map, uint32_t fface_temp,
              bool allow_mods, uint8_t override_swz = 0xFFu) {
    const bool use_neg = allow_mods && s.neg;
    const bool use_abs = allow_mods && s.abs;
    if (use_neg) e.ch('-');
    if (use_abs) e.ch('|');
    switch (s.file) {
        case File::kTemp:
            e.str("TEMP[");
            if (s.rel != kNoRel) e.str("ADDR[0].x+");
            e.u32(s.index);
            e.ch(']');
            break;
        case File::kInput:
            if (s.index < m.inputs.size() && m.inputs[s.index].sem == Sem::kFrontFace && fface_temp != kNoRel) {
                e.str("TEMP["); e.u32(fface_temp); e.ch(']');
            } else if (s.index < m.inputs.size() && sv_map[s.index] != kNoRel) {
                e.str("SV["); e.u32(sv_map[s.index]); e.ch(']');
            } else {
                e.str("IN["); e.u32(s.index); e.ch(']');
            }
            break;
        case File::kConst:
            e.str("CONST[");
            e.u32(s.buf);
            e.str("][");
            if (s.rel != kNoRel) e.str("ADDR[0].x+");
            e.u32(s.index);
            e.ch(']');
            break;
        case File::kImm:
            e.str("IMM[");
            e.u32(s.index);
            e.ch(']');
            break;
        default:
            e.str("IMM[0]");
            break;
    }
    const uint8_t sw = (override_swz != 0xFFu) ? override_swz : s.swizzle;
    emit_swizzle(e, sw);
    if (use_abs) e.ch('|');
}

const char* simple_op_name(Op op, bool& swap_ab) {
    swap_ab = false;
    switch (op) {
        case Op::kMov:   return "MOV";
        case Op::kSel:   return "UCMP";
        case Op::kAdd:   return "ADD";
        case Op::kMul:   return "MUL";
        case Op::kMad:   return "MAD";
        case Op::kDiv:   return "DIV";
        case Op::kDp2:   return "DP2";
        case Op::kDp3:   return "DP3";
        case Op::kDp4:   return "DP4";
        case Op::kMin:   return "MIN";
        case Op::kMax:   return "MAX";
        case Op::kRcp:   return "RCP";
        case Op::kRsq:   return "RSQ";
        case Op::kSqrt:  return "SQRT";
        case Op::kExp2:  return "EX2";
        case Op::kLog2:  return "LG2";
        case Op::kPow:   return "POW";
        case Op::kSin:   return "SIN";
        case Op::kCos:   return "COS";
        case Op::kFloor: return "FLR";
        case Op::kCeil:  return "CEIL";
        case Op::kFract: return "FRC";
        case Op::kTrunc: return "TRUNC";
        case Op::kRound: return "ROUND";
        case Op::kSign:  return "SSG";
        case Op::kDdx:   return "DDX";
        case Op::kDdy:   return "DDY";
        case Op::kSlt:   return "FSLT";
        case Op::kSle:   swap_ab = true; return "FSGE";
        case Op::kSeq:   return "FSEQ";
        case Op::kSne:   return "FSNE";
        case Op::kSge:   return "FSGE";
        case Op::kSgt:   swap_ab = true; return "FSLT";
        case Op::kIAdd:  return "UADD";
        case Op::kIMul:  return "UMUL";
        case Op::kINeg:  return "INEG";
        case Op::kIAbs:  return "IABS";
        case Op::kIMin:  return "IMIN";
        case Op::kIMax:  return "IMAX";
        case Op::kUMin:  return "UMIN";
        case Op::kUMax:  return "UMAX";
        case Op::kIDiv:  return "IDIV";
        case Op::kUDiv:  return "UDIV";
        case Op::kIMod:  return "MOD";
        case Op::kUMod:  return "UMOD";
        case Op::kShl:   return "SHL";
        case Op::kIShr:  return "ISHR";
        case Op::kUShr:  return "USHR";
        case Op::kAnd:   return "AND";
        case Op::kOr:    return "OR";
        case Op::kXor:   return "XOR";
        case Op::kNot:   return "NOT";
        case Op::kILt:   return "ISLT";
        case Op::kIGe:   return "ISGE";
        case Op::kIEq:   return "USEQ";
        case Op::kINe:   return "USNE";
        case Op::kULt:   return "USLT";
        case Op::kUGe:   return "USGE";
        case Op::kI2F:   return "I2F";
        case Op::kU2F:   return "U2F";
        case Op::kF2I:   return "F2I";
        case Op::kF2U:   return "F2U";
        default:         return nullptr;
    }
}

} // namespace

bool compile_ir_to_tgsi(const gpu::shader::Module& m, gpu::Vec<char>& out) {
    out.clear();
    Emitter e{out, true};

    const bool is_vs = (m.stage == Stage::kVertex);
    e.str(is_vs ? "VERT\n" : "FRAG\n");
    if (!is_vs && m.color0_all) {
        e.str("PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n");
    }

    // Scan features needed: relative addressing, scratch temps, system values, front_face.
    bool need_addr = false;
    bool need_scr = false;
    uint32_t fface_in = kNoRel;
    for (const Inst& in : m.code) {
        if (in.dst.rel != kNoRel) need_addr = true;
        for (uint32_t k = 0; k < 3u; ++k) {
            if (in.src[k].rel != kNoRel) need_addr = true;
        }
        if (in.op == Op::kISub || in.op == Op::kTxb || in.op == Op::kTxl || in.op == Op::kTxf) {
            need_scr = true;
        }
    }

    gpu::Vec<uint32_t> sv_map;
    if (!sv_map.resize(m.inputs.size())) return false;
    for (uint32_t& v : sv_map) v = kNoRel;
    uint32_t nsv = 0u;
    for (uint32_t i = 0; i < m.inputs.size(); ++i) {
        const Io& io = m.inputs[i];
        if (is_vs && (io.sem == Sem::kVertexId || io.sem == Sem::kInstanceId)) {
            sv_map[i] = nsv++;
            e.str("DCL SV["); e.u32(sv_map[i]); e.str("], ");
            e.str(io.sem == Sem::kVertexId ? "VERTEXID\n" : "INSTANCEID\n");
            continue;
        }
        if (!is_vs && io.sem == Sem::kFrontFace) fface_in = i;
        e.str("DCL IN["); e.u32(i); e.ch(']');
        if (!is_vs) {
            e.str(", ");
            emit_sem(e, io.sem, io.index, false);
            e.str(", ");
            if (io.sem == Sem::kFragCoord)      e.str("LINEAR");
            else if (io.sem == Sem::kFrontFace) e.str("CONSTANT");
            else if (io.sem == Sem::kColor && io.interp == Interp::kSmooth) e.str("COLOR");
            else e.str(interp_name(io.interp));
        }
        e.nl();
    }

    for (uint32_t i = 0; i < m.outputs.size(); ++i) {
        const Io& io = m.outputs[i];
        e.str("DCL OUT["); e.u32(i); e.str("], ");
        if (!is_vs && io.sem == Sem::kDepth) {
            e.str("POSITION"); // TGSI FS depth output is OUT[i], POSITION (writes .z)
        } else {
            emit_sem(e, io.sem, io.index, !is_vs);
        }
        e.nl();
    }

    for (const ConstBuf& cb : m.cbufs) {
        if (cb.vec4s == 0u) continue;
        e.str("DCL CONST["); e.u32(cb.binding); e.str("][0");
        if (cb.vec4s > 1u) { e.str(".."); e.u32(cb.vec4s - 1u); }
        e.str("]\n");
    }

    for (const Sampler& s : m.samplers) {
        e.str("DCL SAMP["); e.u32(s.unit); e.str("]\n");
    }

    uint32_t total_temps = m.temps;
    const uint32_t scr_temp = need_scr ? total_temps++ : kNoRel;
    const uint32_t fface_temp = (fface_in != kNoRel) ? total_temps++ : kNoRel;
    if (total_temps > 0u) {
        e.str("DCL TEMP[0");
        if (total_temps > 1u) { e.str(".."); e.u32(total_temps - 1u); }
        e.str("]\n");
    }
    if (need_addr) e.str("DCL ADDR[0]\n");

    const uint32_t nimm = static_cast<uint32_t>(m.imm.size() / 4u);
    for (uint32_t i = 0; i < nimm; ++i) {
        e.str("IMM["); e.u32(i); e.str("] UINT32 {");
        for (uint32_t c = 0; c < 4u; ++c) {
            if (c > 0u) e.str(", ");
            e.u32(m.imm[i * 4u + c]);
        }
        e.str("}\n");
    }
    const uint32_t zero_imm = (fface_temp != kNoRel) ? nimm : kNoRel;
    if (zero_imm != kNoRel) {
        e.str("IMM["); e.u32(zero_imm); e.str("] FLT32 {0.0, 0.0, 0.0, 0.0}\n");
    }

    // Convert TGSI float FACE.x (+1/-1) to IR boolean (0xffffffff / 0) once at entry.
    if (fface_temp != kNoRel) {
        e.str("FSGE TEMP["); e.u32(fface_temp); e.str("], IN["); e.u32(fface_in);
        e.str("].xxxx, IMM["); e.u32(zero_imm); e.str("].xxxx\n");
    }

    for (const Inst& in : m.code) {
        if (!e.ok) return false;
        if (in.op == Op::kNop) continue;

        // Control flow
        switch (in.op) {
            case Op::kIf:
                if (in.src[0].rel != kNoRel) emit_rel_addr(e, in.src[0].rel, in.src[0].rel_comp);
                e.str("UIF ");
                emit_src(e, m, in.src[0], sv_map.data(), fface_temp, false,
                         swz_rep(swz_comp(in.src[0].swizzle, 0)));
                e.nl();
                continue;
            case Op::kElse:    e.str("ELSE\n"); continue;
            case Op::kEndIf:   e.str("ENDIF\n"); continue;
            case Op::kLoop:    e.str("BGNLOOP\n"); continue;
            case Op::kEndLoop: e.str("ENDLOOP\n"); continue;
            case Op::kBreak:   e.str("BRK\n"); continue;
            case Op::kCont:    e.str("CONT\n"); continue;
            case Op::kRet:     e.str("RET\n"); continue;
            case Op::kKill:
                if (in.src[0].file == File::kNone) {
                    e.str("KILL\n");
                } else {
                    if (in.src[0].rel != kNoRel) emit_rel_addr(e, in.src[0].rel, in.src[0].rel_comp);
                    e.str("UIF ");
                    emit_src(e, m, in.src[0], sv_map.data(), fface_temp, false,
                             swz_rep(swz_comp(in.src[0].swizzle, 0)));
                    e.str("\nKILL\nENDIF\n");
                }
                continue;
            default: break;
        }

        // Integer subtraction: a - b = UADD(a, INEG(b))
        if (in.op == Op::kISub) {
            if (in.src[1].rel != kNoRel) emit_rel_addr(e, in.src[1].rel, in.src[1].rel_comp);
            e.str("INEG TEMP["); e.u32(scr_temp); e.str("], ");
            emit_src(e, m, in.src[1], sv_map.data(), fface_temp, false);
            e.nl();
            if (in.src[0].rel != kNoRel) emit_rel_addr(e, in.src[0].rel, in.src[0].rel_comp);
            else if (in.dst.rel != kNoRel) emit_rel_addr(e, in.dst.rel, in.dst.rel_comp);
            e.str("UADD ");
            emit_dst(e, m, in.dst, false);
            e.str(", ");
            emit_src(e, m, in.src[0], sv_map.data(), fface_temp, false);
            e.str(", TEMP["); e.u32(scr_temp); e.str("]\n");
            continue;
        }

        // Texture ops
        const OpInfo& oi = op_info(in.op);
        if (oi.cls == OpClass::kTex) {
            const char* tname = tex_target_name(in.target);
            if (in.op == Op::kTg4) {
                // TG4 dst, coordinates, component, sampler (the IR component is an immediate)
                if (in.src[0].rel != kNoRel) emit_rel_addr(e, in.src[0].rel, in.src[0].rel_comp);
                e.str("TG4 ");
                emit_dst(e, m, in.dst, false);
                e.str(", ");
                emit_src(e, m, in.src[0], sv_map.data(), fface_temp, true);
                e.str(", ");
                if (in.target == TexTarget::kShadowCubeArray) // the reference takes the component operand's place
                    emit_src(e, m, in.src[1], sv_map.data(), fface_temp, true, swz_rep(swz_comp(in.src[1].swizzle, 1)));
                else
                    emit_src(e, m, in.src[1], sv_map.data(), fface_temp, false);
                e.str(", SAMP["); e.u32(in.unit); e.str("], "); e.str(tname); e.nl();
            } else if (in.op == Op::kTex || in.op == Op::kTxp || in.op == Op::kLodq) {
                if (in.src[0].rel != kNoRel) emit_rel_addr(e, in.src[0].rel, in.src[0].rel_comp);
                e.str(in.op == Op::kTex ? "TEX " : in.op == Op::kTxp ? "TXP " : "LODQ ");
                emit_dst(e, m, in.dst, false);
                e.str(", ");
                emit_src(e, m, in.src[0], sv_map.data(), fface_temp, true);
                e.str(", SAMP["); e.u32(in.unit); e.str("], "); e.str(tname); e.nl();
            } else if ((in.op == Op::kTxb || in.op == Op::kTxl) &&
                       (in.target == TexTarget::kCubeArray || in.target == TexTarget::kShadowCube ||
                        in.target == TexTarget::kShadow2DArray || in.target == TexTarget::kShadowCubeArray)) {
                // four coordinate components: TXB2 / TXL2 with bias / lod in src1.x (shadow cube array reference in .y)
                if (in.src[1].rel != kNoRel && in.src[0].rel != kNoRel) return false; // one address register
                if (in.src[0].rel != kNoRel) emit_rel_addr(e, in.src[0].rel, in.src[0].rel_comp);
                else if (in.src[1].rel != kNoRel) emit_rel_addr(e, in.src[1].rel, in.src[1].rel_comp);
                e.str(in.op == Op::kTxb ? "TXB2 " : "TXL2 ");
                emit_dst(e, m, in.dst, false);
                e.str(", ");
                emit_src(e, m, in.src[0], sv_map.data(), fface_temp, true);
                e.str(", ");
                if (in.target == TexTarget::kShadowCubeArray) emit_src(e, m, in.src[1], sv_map.data(), fface_temp, true);
                else emit_src(e, m, in.src[1], sv_map.data(), fface_temp, true, swz_rep(swz_comp(in.src[1].swizzle, 0)));
                e.str(", SAMP["); e.u32(in.unit); e.str("], "); e.str(tname); e.nl();
            } else if (in.op == Op::kTxb || in.op == Op::kTxl || in.op == Op::kTxf) {
                // Pack coords (.xyz) + bias/lod (.w) into scr_temp
                if (in.src[0].rel != kNoRel) emit_rel_addr(e, in.src[0].rel, in.src[0].rel_comp);
                e.str("MOV TEMP["); e.u32(scr_temp); e.str("].xyz, ");
                emit_src(e, m, in.src[0], sv_map.data(), fface_temp, in.op != Op::kTxf);
                e.nl();
                if (in.src[1].rel != kNoRel) emit_rel_addr(e, in.src[1].rel, in.src[1].rel_comp);
                e.str("MOV TEMP["); e.u32(scr_temp); e.str("].w, ");
                emit_src(e, m, in.src[1], sv_map.data(), fface_temp, in.op != Op::kTxf,
                         swz_rep(swz_comp(in.src[1].swizzle, 0)));
                e.nl();
                e.str(in.op == Op::kTxb ? "TXB " : (in.op == Op::kTxl ? "TXL " : "TXF "));
                emit_dst(e, m, in.dst, false);
                e.str(", TEMP["); e.u32(scr_temp); e.str("], SAMP[");
                e.u32(in.unit); e.str("], "); e.str(tname); e.nl();
            } else if (in.op == Op::kTxd) {
                e.str("TXD ");
                emit_dst(e, m, in.dst, false);
                e.str(", ");
                emit_src(e, m, in.src[0], sv_map.data(), fface_temp, true);
                e.str(", ");
                emit_src(e, m, in.src[1], sv_map.data(), fface_temp, true);
                e.str(", ");
                emit_src(e, m, in.src[2], sv_map.data(), fface_temp, true);
                e.str(", SAMP["); e.u32(in.unit); e.str("], "); e.str(tname); e.nl();
            } else if (in.op == Op::kTxs) {
                e.str("TXQ ");
                emit_dst(e, m, in.dst, false);
                e.str(", ");
                emit_src(e, m, in.src[0], sv_map.data(), fface_temp, false);
                e.str(", SAMP["); e.u32(in.unit); e.str("], "); e.str(tname); e.nl();
            }
            continue;
        }

        // Standard ALU op
        bool swap_ab = false;
        const char* opname = simple_op_name(in.op, swap_ab);
        if (!opname) return false;

        // Emit relative address load if any operand uses one (ir.h guarantees at most one per inst or same reg)
        if (in.dst.rel != kNoRel) emit_rel_addr(e, in.dst.rel, in.dst.rel_comp);
        else {
            for (uint32_t k = 0; k < oi.srcs; ++k) {
                if (in.src[k].rel != kNoRel) {
                    emit_rel_addr(e, in.src[k].rel, in.src[k].rel_comp);
                    break;
                }
            }
        }

        const bool float_mods = (oi.cls == OpClass::kF || in.op == Op::kMov);
        const bool is_depth_out = (in.dst.file == File::kOutput && in.dst.index < m.outputs.size() &&
                                   m.outputs[in.dst.index].sem == Sem::kDepth);

        e.str(opname);
        if (in.dst.sat && (oi.cls == OpClass::kF || in.op == Op::kMov)) e.str("_SAT");
        e.ch(' ');
        emit_dst(e, m, in.dst, is_depth_out);

        for (uint32_t k = 0; k < oi.srcs; ++k) {
            const uint32_t si = (swap_ab && k < 2u) ? (1u - k) : k;
            e.str(", ");
            const uint8_t ov = is_depth_out ? swz_rep(swz_comp(in.src[si].swizzle, 0)) : 0xFFu;
            emit_src(e, m, in.src[si], sv_map.data(), fface_temp, float_mods, ov);
        }
        e.nl();
    }

    e.str("END\n");
    e.ch('\0');
    return e.ok;
}

} // namespace fb::virgl
