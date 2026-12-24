// SM4 (VGPU10 / Direct3D 10 shader model 4.0/4.1) token stream decoder to the vendor-neutral shader IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

// Token layout from VGPU10ShaderTokens.h (cited as T:<line>), semantics those of Direct3D 10 where they differ from
// the IR, expressed with extra IR instructions. Register mapping:
// - VS: v# -> kGeneric #, VERTEX_ID / INSTANCE_ID -> kVertexId / kInstanceId; o# -> kGeneric #, POSITION ->
//   kPosition, CLIP_DISTANCE / CULL_DISTANCE -> kClipDist / kCullDist n: the n-th register (ascending register
//   number) declared with that name, components in place (o.z of register n is distance 4n + 2).
// - PS: v# -> kGeneric # with its interpolation, POSITION -> kFragCoord with w = 1 / IR w (D3D's w is the clip w),
//   IS_FRONT_FACE, PRIMITIVE_ID, SAMPLE_INDEX -> kFrontFace, kPrimitiveId, kSampleId; o# -> kColor #, oDepth -> kDepth.
// - GS: v[n]# -> kGeneric # (POSITION, CLIP / CULL_DISTANCE as for VS outputs) of vertex n, vPrim -> kPrimitiveId;
//   outputs as for the VS plus RENDERTARGET_ARRAY_INDEX, VIEWPORT_ARRAY_INDEX, PRIMITIVE_ID -> kLayer, kViewport,
//   kPrimitiveId. emit and cut of stream s -> kEmit and kEndPrim with unit s.
// - Scalar system values declared in another component than x, and registers holding several declarations of
//   different meaning, go through a temp: filled at the start (inputs) or copied out before every ret (outputs).
// - Relative constant buffer reads out of the declared size give 0 (bounds checked), static ones are an error.
// - resinfo: the IR Txs layout equals D3D's; an out-of-range mip level gives 0 in xyz and the level count in w.
#include "core/shader/ir.h"
#include <array>
#include <bit>
#include <cstdio>
#include <map>
#include <vector>

namespace svgaemu::sm4 {
namespace detail {
using namespace gpu::shader;

constexpr uint32_t bits(uint32_t v, unsigned lo, unsigned n) { return (v >> lo) & ((1u << n) - 1); }

// Opcodes, T:99
enum : uint32_t {
    kAdd = 0, kAnd = 1, kBreak = 2, kBreakc = 3, kContinue = 7, kContinuec = 8, kCut = 9, kDerivRtx = 11, kDerivRty = 12,
    kDiscard = 13, kDiv = 14, kDp2 = 15, kDp3 = 16, kDp4 = 17, kElse = 18, kEmit = 19, kEmitThenCut = 20, kEndif = 21,
    kEndloop = 22, kEq = 24,
    kExp = 25, kFrc = 26, kFtoi = 27, kFtou = 28, kGe = 29, kIadd = 30, kIf = 31, kIeq = 32, kIge = 33, kIlt = 34,
    kImad = 35, kImax = 36, kImin = 37, kImul = 38, kIne = 39, kIneg = 40, kIshl = 41, kIshr = 42, kItof = 43,
    kLd = 45, kLdMs = 46, kLog = 47, kLoop = 48, kLt = 49, kMad = 50, kMin = 51, kMax = 52, kCustomData = 53,
    kMov = 54, kMovc = 55, kMul = 56, kNe = 57, kNop = 58, kNot = 59, kOr = 60, kResinfo = 61, kRet = 62, kRetc = 63,
    kRoundNe = 64, kRoundNi = 65, kRoundPi = 66, kRoundZ = 67, kRsq = 68, kSample = 69, kSampleC = 70, kSampleCLz = 71,
    kSampleL = 72, kSampleD = 73, kSampleB = 74, kSqrt = 75, kSincos = 77, kUdiv = 78, kUlt = 79, kUge = 80,
    kUmax = 83, kUmin = 84, kUshr = 85, kUtof = 86, kXor = 87, kDclResource = 88, kDclConstantBuffer = 89,
    kDclSampler = 90, kDclGsOutputTopology = 92, kDclGsInputPrimitive = 93, kDclMaxOutputVertexCount = 94, kDclInput = 95, kDclInputSgv = 96, kDclInputSiv = 97, kDclInputPs = 98, kDclInputPsSgv = 99,
    kDclInputPsSiv = 100, kDclOutput = 101, kDclOutputSgv = 102, kDclOutputSiv = 103, kDclTemps = 104,
    kDclIndexableTemp = 105, kDclGlobalFlags = 106, kEmitStream = 117, kCutStream = 118, kEmitThenCutStream = 119,
    kDclStream = 143, kNumOpcodes = 218,
};

// Operand types, T:659
enum : uint32_t {
    kOTemp = 0, kOInput = 1, kOOutput = 2, kOIndexable = 3, kOImm32 = 4, kOImm64 = 5, kOSampler = 6, kOResource = 7,
    kOCb = 8, kOIcb = 9, kOPrimId = 11, kOOutDepth = 12, kONull = 13, kOStream = 16,
};

// System value names, T:802
enum : uint32_t {
    kNPosition = 1, kNClip = 2, kNCull = 3, kNLayer = 4, kNViewport = 5, kNVertexId = 6, kNPrimitiveId = 7,
    kNInstanceId = 8, kNFrontFace = 9, kNSampleIndex = 10,
};

inline const char* opcode_name(uint32_t opc) {
    static const char* const kNames[kNumOpcodes] = {
        "add", "and", "break", "breakc", "call", "callc", "case", "continue", "continuec", "cut", "default",
        "deriv_rtx", "deriv_rty", "discard", "div", "dp2", "dp3", "dp4", "else", "emit", "emitthencut", "endif",
        "endloop", "endswitch", "eq", "exp", "frc", "ftoi", "ftou", "ge", "iadd", "if", "ieq", "ige", "ilt", "imad",
        "imax", "imin", "imul", "ine", "ineg", "ishl", "ishr", "itof", "label", "ld", "ld_ms", "log", "loop", "lt",
        "mad", "min", "max", "customdata", "mov", "movc", "mul", "ne", "nop", "not", "or", "resinfo", "ret", "retc",
        "round_ne", "round_ni", "round_pi", "round_z", "rsq", "sample", "sample_c", "sample_c_lz", "sample_l",
        "sample_d", "sample_b", "sqrt", "switch", "sincos", "udiv", "ult", "uge", "umul", "umad", "umax", "umin",
        "ushr", "utof", "xor", "dcl_resource", "dcl_constantbuffer", "dcl_sampler", "dcl_index_range",
        "dcl_outputtopology", "dcl_inputprimitive", "dcl_maxout", "dcl_input", "dcl_input_sgv", "dcl_input_siv",
        "dcl_input_ps", "dcl_input_ps_sgv", "dcl_input_ps_siv", "dcl_output", "dcl_output_sgv", "dcl_output_siv",
        "dcl_temps", "dcl_indexable_temp", "dcl_global_flags", "vmware", "lod", "gather4", "sample_pos",
        "sample_info", "reserved1", "hs_decls", "hs_control_point_phase", "hs_fork_phase", "hs_join_phase",
        "emit_stream", "cut_stream", "emitthencut_stream", "fcall", "bufinfo", "deriv_rtx_coarse", "deriv_rtx_fine",
        "deriv_rty_coarse", "deriv_rty_fine", "gather4_c", "gather4_po", "gather4_po_c", "rcp", "f32tof16",
        "f16tof32", "uaddc", "usubb", "countbits", "firstbit_hi", "firstbit_lo", "firstbit_shi", "ubfe", "ibfe", "bfi",
        "bfrev", "swapc", "dcl_stream", "dcl_function_body", "dcl_function_table", "dcl_interface",
        "dcl_input_control_point_count", "dcl_output_control_point_count", "dcl_tessellator_domain",
        "dcl_tessellator_partitioning", "dcl_tessellator_output_primitive", "dcl_hs_max_tessfactor",
        "dcl_hs_fork_phase_instance_count", "dcl_hs_join_phase_instance_count", "dcl_thread_group", "dcl_uav_typed",
        "dcl_uav_raw", "dcl_uav_structured", "dcl_tgsm_raw", "dcl_tgsm_structured", "dcl_resource_raw",
        "dcl_resource_structured", "ld_uav_typed", "store_uav_typed", "ld_raw", "store_raw", "ld_structured",
        "store_structured", "atomic_and", "atomic_or", "atomic_xor", "atomic_cmp_store", "atomic_iadd", "atomic_imax",
        "atomic_imin", "atomic_umax", "atomic_umin", "imm_atomic_alloc", "imm_atomic_consume", "imm_atomic_iadd",
        "imm_atomic_and", "imm_atomic_or", "imm_atomic_xor", "imm_atomic_exch", "imm_atomic_cmp_exch",
        "imm_atomic_imax", "imm_atomic_imin", "imm_atomic_umax", "imm_atomic_umin", "sync", "dadd", "dmax", "dmin",
        "dmul", "deq", "dge", "dlt", "dne", "dmov", "dmovc", "dtof", "ftod", "eval_snapped", "eval_sample_index",
        "eval_centroid", "dcl_gs_instance_count", "abort", "debug_break", "reserved0", "ddiv", "dfma", "drcp", "msad",
        "dtoi", "dtou", "itod", "utod",
    };
    return opc < kNumOpcodes ? kNames[opc] : "(unknown)";
}

inline const char* op_error(uint32_t opc, const char* what) {
    static thread_local char buf[128];
    snprintf(buf, sizeof(buf), "%s (opcode %u): %s", opcode_name(opc), opc, what);
    return buf;
}

struct Index {
    uint32_t imm = 0;
    bool rel = false;
    uint32_t rtype = 0, rreg = 0, rarr = 0, rcomp = 0; // relative register r# or x#[imm], its component
};

struct Operand {
    uint32_t type = 0, ncomp = 0, mask = 0, mod = 0, dim = 0;
    uint8_t swz = kSwzId;
    bool sel_mask = false; // 4-component mask selection mode
    Index idx[3];
    uint32_t imm[4] = {};
};

// Operand token T:725, extended operand token T:764, index representations T:717
inline const char* parse_operand(const uint32_t* t, size_t& p, size_t end, Operand& o, bool nested) {
    if (p >= end) return "operand past the end of its instruction";
    const uint32_t tok = t[p++];
    o = Operand{};
    o.ncomp = bits(tok, 0, 2);
    if (o.ncomp == 3) return "N-component operand";
    if (o.ncomp == 2) {
        const uint32_t sel = bits(tok, 2, 2);
        if (sel == 0) o.sel_mask = true, o.mask = bits(tok, 4, 4);
        else if (sel == 1) o.swz = static_cast<uint8_t>(bits(tok, 4, 8));
        else if (sel == 2) o.swz = swz_rep(static_cast<uint8_t>(bits(tok, 4, 2)));
        else return "bad component selection mode";
    } else if (o.ncomp == 1) {
        o.swz = swz_rep(0), o.mask = 1;
    }
    o.type = bits(tok, 12, 8), o.dim = bits(tok, 20, 2);
    const uint32_t rep[3] = {bits(tok, 22, 3), bits(tok, 25, 3), bits(tok, 28, 3)};
    for (bool ext = tok >> 31; ext;) {
        if (p >= end) return "extended operand token past the end of its instruction";
        const uint32_t e = t[p++];
        const uint32_t et = bits(e, 0, 6);
        if (et == 1) {
            o.mod = bits(e, 6, 8);
            if (o.mod > 3) return "bad operand modifier";
        } else if (et != 0) {
            return "unsupported extended operand token";
        }
        ext = e >> 31;
    }
    if (o.type == kOImm32) {
        const uint32_t n = o.ncomp == 1 ? 1 : o.ncomp == 2 ? 4 : 0;
        if (o.dim || !n) return "bad immediate operand";
        if (end - p < n) return "immediate past the end of its instruction";
        uint32_t v[4] = {};
        for (uint32_t k = 0; k < n; ++k) v[k] = t[p++];
        for (uint8_t c = 0; c < 4; ++c) o.imm[c] = n == 1 ? v[0] : o.sel_mask ? v[c] : v[swz_comp(o.swz, c)];
        o.swz = kSwzId, o.sel_mask = false;
        return nullptr;
    }
    if (o.type == kOImm64) return "64-bit immediate operand";
    if (o.dim == 3) return "3D operand index";
    for (uint32_t i = 0; i < o.dim; ++i) {
        Index& x = o.idx[i];
        if (rep[i] == 0 || rep[i] == 3) {
            if (p >= end) return "operand index past the end of its instruction";
            x.imm = t[p++];
        } else if (rep[i] != 2) {
            return "64-bit operand index";
        }
        if (rep[i] == 2 || rep[i] == 3) {
            if (nested) return "nested relative index";
            Operand r;
            if (const char* e = parse_operand(t, p, end, r, true)) return e;
            const bool shape = r.type == kOTemp ? r.dim == 1 : r.type == kOIndexable && r.dim == 2;
            if (!shape || r.mod || r.sel_mask || !r.ncomp) return "bad relative index register";
            x.rel = true, x.rtype = r.type, x.rreg = r.idx[0].imm, x.rarr = r.idx[1].imm, x.rcomp = swz_comp(r.swz, 0);
        }
    }
    return nullptr;
}

constexpr bool scalar_sem(Sem s) {
    return s == Sem::kVertexId || s == Sem::kInstanceId || s == Sem::kFrontFace || s == Sem::kPrimitiveId ||
           s == Sem::kSampleId || s == Sem::kLayer || s == Sem::kViewport;
}

// Resource dimension T:344 plus sampler mode T:362 -> IR target
inline bool tex_target(uint32_t dim, bool cmp, TexTarget& t) {
    switch (dim) {
    case 1: t = TexTarget::kBuffer; return !cmp;
    case 2: t = cmp ? TexTarget::kShadow1D : TexTarget::k1D; return true;
    case 3: t = cmp ? TexTarget::kShadow2D : TexTarget::k2D; return true;
    case 4: t = TexTarget::k2DMS; return !cmp;
    case 5: t = TexTarget::k3D; return !cmp;
    case 6: t = cmp ? TexTarget::kShadowCube : TexTarget::kCube; return true;
    case 7: t = cmp ? TexTarget::kShadow1DArray : TexTarget::k1DArray; return true;
    case 8: t = cmp ? TexTarget::kShadow2DArray : TexTarget::k2DArray; return true;
    case 9: t = TexTarget::k2DMSArray; return !cmp;
    case 10: t = cmp ? TexTarget::kShadowCubeArray : TexTarget::kCubeArray; return true;
    default: return false;
    }
}

// IR s0 component of the depth reference: after the coordinates and the array layer
inline uint8_t ref_comp(TexTarget t) {
    switch (t) {
    case TexTarget::kShadow1D: return 1;
    case TexTarget::kShadow2D: case TexTarget::kShadow1DArray: return 2;
    default: return 3;
    }
}

constexpr bool is_cube(TexTarget t) {
    return t == TexTarget::kCube || t == TexTarget::kCubeArray || t == TexTarget::kShadowCube ||
           t == TexTarget::kShadowCubeArray;
}

enum class Mods { kFloat, kInt, kNone, kFloatPre }; // IR float modifiers, integer negate, none allowed, applied by a Mov

class Decoder {
public:
    explicit Decoder(Module& m) : m_(m) {}

    const char* run(const uint32_t* t, size_t count) {
        m_ = Module{};
        if (!t || count < 2) return "program shorter than its version and length tokens";
        const uint32_t ver = t[0]; // T:89
        const uint32_t type = ver >> 16, major = bits(ver, 4, 4), minor = bits(ver, 0, 4);
        if (type == 1) m_.stage = Stage::kVertex;
        else if (type == 0) m_.stage = Stage::kFragment;
        else if (type == 2) m_.stage = Stage::kGeometry;
        else return "unsupported program type: only vertex, geometry and pixel shaders";
        if (major != 4 || minor > 1) return "unsupported shader model: 4.0 and 4.1 only";
        ps_ = m_.stage == Stage::kFragment, gs_ = m_.stage == Stage::kGeometry;
        const uint32_t len = t[1];
        if (len < 2) return "bad length token";
        if (len > count) return "program truncated: its length token exceeds the stream";
        for (size_t p = 2; p < len;) {
            const uint32_t tok = t[p], opc = bits(tok, 0, 11); // T:479
            if (opc == kCustomData) { // length in the next token, T:435
                if (len - p < 2) return "custom data truncated";
                const uint32_t n = t[p + 1];
                if (n < 2 || n > len - p) return "bad custom data length";
                if (bits(tok, 11, 21) == 3) return "immediate constant buffer not supported";
                p += n;
                continue;
            }
            const uint32_t n = bits(tok, 24, 7);
            if (!n) return op_error(opc, "instruction length 0");
            if (n > len - p) return op_error(opc, "instruction truncated");
            if (const char* e = inst(t, p, p + n, opc, tok)) return e;
            p += n;
        }
        if (!decl_done_)
            if (const char* e = finalize()) return e;
        if (gs_ && (!m_.gs_max_vertices || !gs_in_set_ || !gs_out_set_)) return "geometry shader without its primitives or vertex limit";
        emit_exit();
        if (m_.failed()) return "out of memory";
        const char* err = "IR validation failed";
        return validate(m_, &err) ? nullptr : err;
    }

private:
    struct IoDecl {
        uint32_t reg;
        Sem sem;
        uint8_t mask;
        Interp interp;
        bool centroid, sample;
        uint32_t slot;
    };
    struct RegMap {
        uint32_t reg;
        bool temp;
        uint32_t index; // IR input / output slot or temp
    };
    struct XArr {
        uint32_t num, len, first;
    };
    struct Res {
        uint32_t reg, dim;
        TexRet ret;
        TexTarget target;
        bool cmp;
    };
    struct Samp {
        uint32_t reg, mode;
    };
    struct Exit {
        uint32_t slot, temp;
        uint8_t mask;
    };

    static constexpr uint32_t kPrimReg = 0xfffffffeu; // vPrim of a GS
    Module& m_;
    bool ps_ = false, gs_ = false, decl_done_ = false, temps_declared_ = false, gs_in_set_ = false, gs_out_set_ = false;
    uint32_t gs_verts_ = 0; // input vertices of a GS primitive
    uint32_t ntemps_ = 0;
    std::vector<XArr> xarrs_;
    std::vector<IoDecl> ins_, outs_;
    std::vector<RegMap> in_map_, out_map_;
    std::vector<Res> res_;
    std::vector<Samp> samps_;
    std::vector<Exit> exits_;
    std::vector<uint32_t> pool_;
    size_t pool_used_ = 0;
    std::vector<Operand> ops_;
    std::map<std::array<uint32_t, 4>, uint32_t> imms_;

    // Scratch temps live within the expansion of one SM4 instruction
    uint32_t scratch() {
        if (pool_used_ == pool_.size()) pool_.push_back(m_.temp());
        return pool_[pool_used_++];
    }

    uint32_t imm(uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
        const std::array<uint32_t, 4> k{x, y, z, w};
        const auto it = imms_.find(k);
        if (it != imms_.end()) return it->second;
        const uint32_t i = static_cast<uint32_t>(m_.imm.size() / 4);
        m_.imm.append(k.data(), 4);
        imms_.emplace(k, i);
        return i;
    }
    Src zero() { return msrc(imm(0, 0, 0, 0)); }
    // 1.0f for divisions: IR Rcp may be approximate
    Src one() { return msrc(imm(0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u)); }

    const XArr* xarr(uint32_t num) const {
        for (const XArr& a : xarrs_)
            if (a.num == num) return &a;
        return nullptr;
    }
    Res* res(uint32_t reg) {
        for (Res& r : res_)
            if (r.reg == reg) return &r;
        return nullptr;
    }
    const Samp* samp(uint32_t reg) const {
        for (const Samp& s : samps_)
            if (s.reg == reg) return &s;
        return nullptr;
    }
    static const RegMap* find(const std::vector<RegMap>& v, uint32_t reg) {
        for (const RegMap& r : v)
            if (r.reg == reg) return &r;
        return nullptr;
    }

    void emit_exit() {
        for (const Exit& e : exits_) m_.emit(Op::kMov, odst(e.slot, e.mask), rsrc(e.temp));
    }

    // ---- declarations

    const char* add_io(std::vector<IoDecl>& v, uint32_t reg, Sem sem, uint8_t mask, Interp in, bool centroid, bool sample) {
        if (!mask) return "declaration with an empty component mask";
        if (reg > 255 && sem != Sem::kDepth && reg != kPrimReg) return "register number out of range";
        for (IoDecl& d : v)
            if (d.reg == reg && d.sem == sem) {
                if (d.interp != in || d.centroid != centroid || d.sample != sample) return "conflicting interpolation modes";
                d.mask |= mask;
                return nullptr;
            }
        v.push_back({reg, sem, mask, in, centroid, sample, 0});
        return nullptr;
    }

    static const char* io_operand(const Operand& o, uint32_t type, uint32_t& reg, uint8_t& mask) {
        if (o.type != type || o.dim != 1 || o.idx[0].rel || o.mod) return "bad register in an input or output declaration";
        if (o.ncomp == 2 && !o.sel_mask) return "input or output declaration without a component mask";
        if (o.ncomp == 0) return "input or output declaration without components";
        reg = o.idx[0].imm, mask = static_cast<uint8_t>(o.mask);
        return nullptr;
    }

    // Interpolation mode, T:333
    static bool interp_mode(uint32_t mode, Interp& in, bool& centroid, bool& sample) {
        centroid = mode == 3 || mode == 5, sample = mode == 6 || mode == 7;
        switch (mode) {
        case 1: in = Interp::kFlat; return true;
        case 2: case 3: case 6: in = Interp::kSmooth; return true;
        case 4: case 5: case 7: in = Interp::kNoPerspective; return true;
        default: return false;
        }
    }

    // GS inputs: vPrim (no components), or v[n]# of all n vertices of the input primitive
    const char* gs_input(const Operand& o, uint32_t opc, size_t q, size_t end, const uint32_t* t) {
        if (o.type == kOPrimId) {
            if (opc != kDclInput || q != end || o.dim || o.mod) return op_error(opc, "bad vPrim declaration");
            return add_io(ins_, kPrimReg, Sem::kPrimitiveId, 1, Interp::kFlat, false, false);
        }
        if (o.type != kOInput || o.dim != 2 || o.idx[0].rel || o.idx[1].rel || o.mod || o.ncomp != 2 || !o.sel_mask)
            return op_error(opc, "bad geometry shader input");
        if (!gs_in_set_ || o.idx[0].imm != gs_verts_) return op_error(opc, "vertex count not that of the input primitive");
        const uint32_t reg = o.idx[1].imm;
        const uint8_t mask = static_cast<uint8_t>(o.mask);
        if (opc == kDclInput) {
            if (q != end) return op_error(opc, "extra tokens");
            return add_io(ins_, reg, Sem::kGeneric, mask, Interp::kSmooth, false, false);
        }
        if (opc != kDclInputSiv || end - q != 1) return op_error(opc, "bad geometry shader input system value");
        const uint32_t name = bits(t[q], 0, 16);
        if (name == kNPosition) return add_io(ins_, reg, Sem::kPosition, mask, Interp::kSmooth, false, false);
        if (name == kNClip) return add_io(ins_, reg, Sem::kClipDist, mask, Interp::kSmooth, false, false);
        if (name == kNCull) return add_io(ins_, reg, Sem::kCullDist, mask, Interp::kSmooth, false, false);
        return "unsupported geometry shader input system value";
    }

    const char* decl(const uint32_t* t, size_t q, size_t end, uint32_t opc, uint32_t tok) {
        Operand o;
        auto operand = [&]() { return parse_operand(t, q, end, o, false); };
        auto name_token = [&](uint32_t& name) -> const char* {
            if (end - q != 1) return op_error(opc, "missing or extra system value name token");
            name = bits(t[q++], 0, 16); // T:834
            return nullptr;
        };
        uint32_t reg = 0, name = 0;
        uint8_t mask = 0;
        Interp in = Interp::kSmooth;
        bool centroid = false, sample = false;
        switch (opc) {
        case kDclGlobalFlags: // T:525
            if (q != end) return op_error(opc, "unexpected operands");
            if (bits(tok, 12, 1)) return "double precision not supported";
            if (bits(tok, 13, 1) && ps_) m_.early_depth = true;
            return nullptr;
        case kDclTemps:
            if (end - q != 1) return op_error(opc, "wrong length");
            if (temps_declared_) return "second dcl_temps";
            if (t[q] > kMaxCode) return "too many temps";
            ntemps_ = t[q], temps_declared_ = true;
            return nullptr;
        case kDclIndexableTemp: {
            if (end - q != 3) return op_error(opc, "wrong length");
            const uint32_t num = t[q], len = t[q + 1], comps = t[q + 2];
            if (!len || len > kMaxCode || !comps || comps > 4) return "bad indexable temp size";
            if (xarr(num)) return "indexable temp declared twice";
            uint64_t total = len;
            for (const XArr& a : xarrs_) total += a.len;
            if (total > kMaxCode) return "too many indexable temps";
            xarrs_.push_back({num, len, 0});
            return nullptr;
        }
        case kDclConstantBuffer:
            if (const char* e = operand()) return e;
            if (q != end || o.type != kOCb || o.dim != 2 || o.idx[0].rel || o.idx[1].rel) return op_error(opc, "bad operand");
            if (o.idx[0].imm > 0xffff) return "constant buffer slot out of range";
            for (const ConstBuf& c : m_.cbufs)
                if (c.binding == o.idx[0].imm) return "constant buffer declared twice";
            m_.cbuf(static_cast<uint16_t>(o.idx[0].imm), o.idx[1].imm);
            return nullptr;
        case kDclResource: {
            if (const char* e = operand()) return e;
            if (o.type != kOResource || o.dim != 1 || o.idx[0].rel) return op_error(opc, "bad operand");
            if (end - q != 1) return op_error(opc, "missing return type token");
            const uint32_t rt = t[q], r0 = bits(rt, 0, 4); // T:792
            for (unsigned c = 1; c < 4; ++c)
                if (bits(rt, 4 * c, 4) != r0) return "mixed resource return types";
            TexRet ret;
            if (r0 == 1 || r0 == 2 || r0 == 5) ret = TexRet::kFloat;
            else if (r0 == 3) ret = TexRet::kInt;
            else if (r0 == 4) ret = TexRet::kUint;
            else return "unsupported resource return type";
            if (o.idx[0].imm > 255 || res(o.idx[0].imm)) return "resource register out of range or declared twice";
            res_.push_back({o.idx[0].imm, bits(tok, 11, 5), ret, TexTarget::k2D, false});
            return nullptr;
        }
        case kDclSampler:
            if (const char* e = operand()) return e;
            if (q != end || o.type != kOSampler || o.dim != 1 || o.idx[0].rel) return op_error(opc, "bad operand");
            if (bits(tok, 11, 4) > 1) return "mono sampler mode not supported";
            if (samp(o.idx[0].imm)) return "sampler declared twice";
            samps_.push_back({o.idx[0].imm, bits(tok, 11, 4)});
            return nullptr;
        case kDclGsInputPrimitive: { // T:508
            static constexpr GsPrim kIn[8] = {GsPrim::kPoints, GsPrim::kPoints, GsPrim::kLines, GsPrim::kTriangles,
                                              GsPrim::kPoints, GsPrim::kPoints, GsPrim::kLinesAdj, GsPrim::kTrianglesAdj};
            const uint32_t pr = bits(tok, 11, 6);
            if (!gs_ || q != end || gs_in_set_) return op_error(opc, "outside a geometry shader, with operands or twice");
            if (pr < 1 || pr > 7 || pr == 4 || pr == 5) return "unsupported geometry shader input primitive";
            m_.gs_in = kIn[pr], gs_verts_ = gs_prim_vertices(m_.gs_in), gs_in_set_ = true;
            return nullptr;
        }
        case kDclGsOutputTopology: { // T:512: point list, line strip or triangle strip
            const uint32_t tp = bits(tok, 11, 7);
            if (!gs_ || q != end || gs_out_set_) return op_error(opc, "outside a geometry shader, with operands or twice");
            if (tp != 1 && tp != 3 && tp != 5) return "unsupported geometry shader output topology";
            m_.gs_out = tp == 1 ? GsPrim::kPoints : tp == 3 ? GsPrim::kLines : GsPrim::kTriangles, gs_out_set_ = true;
            return nullptr;
        }
        case kDclMaxOutputVertexCount:
            if (!gs_ || end - q != 1 || !t[q] || t[q] > 1024 || m_.gs_max_vertices) return op_error(opc, "bad vertex limit");
            m_.gs_max_vertices = static_cast<uint16_t>(t[q]);
            return nullptr;
        case kDclStream:
            if (const char* e = operand()) return e;
            if (!gs_ || q != end || o.type != kOStream || o.dim != 1 || o.idx[0].rel || o.idx[0].imm >= kMaxVertexStreams)
                return op_error(opc, "bad stream");
            return nullptr;
        case kDclInput:
        case kDclInputSgv:
        case kDclInputSiv:
            if (ps_) return op_error(opc, "not a pixel shader declaration");
            if (const char* e = operand()) return e;
            if (gs_) return gs_input(o, opc, q, end, t);
            if (const char* e = io_operand(o, kOInput, reg, mask)) return e;
            if (opc == kDclInput) {
                if (q != end) return op_error(opc, "extra tokens");
                return add_io(ins_, reg, Sem::kGeneric, mask, Interp::kSmooth, false, false);
            }
            if (opc == kDclInputSiv) return op_error(opc, "not a vertex shader declaration");
            if (const char* e = name_token(name)) return e;
            if (name == kNVertexId) return add_io(ins_, reg, Sem::kVertexId, mask, Interp::kFlat, false, false);
            if (name == kNInstanceId) return add_io(ins_, reg, Sem::kInstanceId, mask, Interp::kFlat, false, false);
            return "unsupported vertex shader input system value";
        case kDclInputPs:
        case kDclInputPsSiv:
        case kDclInputPsSgv: {
            if (!ps_) return op_error(opc, "not a vertex shader declaration");
            if (const char* e = operand()) return e;
            if (const char* e = io_operand(o, kOInput, reg, mask)) return e;
            const bool interp_ok = interp_mode(bits(tok, 11, 4), in, centroid, sample);
            if (opc == kDclInputPs) {
                if (q != end) return op_error(opc, "extra tokens");
                if (!interp_ok) return "pixel shader input without interpolation mode";
                return add_io(ins_, reg, Sem::kGeneric, mask, in, centroid, sample);
            }
            if (const char* e = name_token(name)) return e;
            if (!interp_ok || opc == kDclInputPsSgv) in = Interp::kFlat, centroid = sample = false;
            Sem s;
            switch (name) {
            case kNPosition: s = Sem::kFragCoord; break;
            case kNClip: s = Sem::kClipDist; break;
            case kNCull: s = Sem::kCullDist; break;
            case kNLayer: s = Sem::kLayer; break;
            case kNViewport: s = Sem::kViewport; break;
            case kNFrontFace: s = Sem::kFrontFace; break;
            case kNPrimitiveId: s = Sem::kPrimitiveId; break;
            case kNSampleIndex: s = Sem::kSampleId; break;
            default: return "unsupported pixel shader input system value";
            }
            if (scalar_sem(s)) in = Interp::kFlat, centroid = sample = false;
            return add_io(ins_, reg, s, mask, in, centroid, sample);
        }
        case kDclOutput:
        case kDclOutputSiv:
        case kDclOutputSgv:
            if (const char* e = operand()) return e;
            if (opc == kDclOutput && ps_ && o.type == kOOutDepth) {
                if (q != end || o.dim || o.mod) return op_error(opc, "bad depth output");
                return add_io(outs_, ~0u, Sem::kDepth, 1, Interp::kSmooth, false, false);
            }
            if (const char* e = io_operand(o, kOOutput, reg, mask)) return e;
            if (opc == kDclOutput) {
                if (q != end) return op_error(opc, "extra tokens");
                return add_io(outs_, reg, ps_ ? Sem::kColor : Sem::kGeneric, mask, Interp::kSmooth, false, false);
            }
            if (ps_) return op_error(opc, "not a pixel shader declaration");
            if (const char* e = name_token(name)) return e;
            if (opc == kDclOutputSgv) {
                if (!gs_ || name != kNPrimitiveId) return "unsupported output system value";
                return add_io(outs_, reg, Sem::kPrimitiveId, mask, Interp::kSmooth, false, false);
            }
            if (gs_ && (name == kNLayer || name == kNViewport))
                return add_io(outs_, reg, name == kNLayer ? Sem::kLayer : Sem::kViewport, mask, Interp::kSmooth, false, false);
            if (name == kNPosition) return add_io(outs_, reg, Sem::kPosition, mask, Interp::kSmooth, false, false);
            if (name == kNClip) return add_io(outs_, reg, Sem::kClipDist, mask, Interp::kSmooth, false, false);
            if (name == kNCull) return add_io(outs_, reg, Sem::kCullDist, mask, Interp::kSmooth, false, false);
            return "unsupported vertex shader output system value";
        default: return op_error(opc, "unsupported declaration");
        }
    }

    // IR index of a declaration: register number, or rank among the registers holding clip or cull distances
    static uint8_t io_index(const std::vector<IoDecl>& v, const IoDecl& d) {
        if (d.sem == Sem::kGeneric || d.sem == Sem::kColor) return static_cast<uint8_t>(d.reg);
        if (d.sem != Sem::kClipDist && d.sem != Sem::kCullDist) return 0;
        uint32_t rank = 0;
        for (const IoDecl& e : v) rank += e.sem == d.sem && e.reg < d.reg;
        return static_cast<uint8_t>(rank);
    }

    const char* finalize() {
        decl_done_ = true;
        m_.temp(ntemps_);
        for (XArr& a : xarrs_) a.first = m_.temp(a.len), m_.array(a.first, a.len);
        for (Res& r : res_) {
            const Samp* s = samp(r.reg);
            r.cmp = s && s->mode == 1;
            if (!tex_target(r.dim, r.cmp, r.target)) return "unsupported resource dimension or comparison sampler on it";
            m_.sampler(static_cast<uint8_t>(r.reg), r.target, r.ret);
        }
        for (IoDecl& d : ins_) {
            d.slot = static_cast<uint32_t>(m_.inputs.size());
            m_.inputs.push({d.sem, io_index(ins_, d), d.interp, d.centroid, d.mask, d.sample});
        }
        for (IoDecl& d : outs_) {
            d.slot = static_cast<uint32_t>(m_.outputs.size());
            m_.outputs.push({d.sem, io_index(outs_, d), Interp::kSmooth, false, d.mask, false});
        }
        for (const IoDecl& d : ins_) {
            if (find(in_map_, d.reg)) continue;
            uint32_t n = 0;
            bool fix = false;
            for (const IoDecl& e : ins_)
                if (e.reg == d.reg)
                    ++n, fix |= (scalar_sem(e.sem) && e.mask != 1) || (e.sem == Sem::kFragCoord && (e.mask & 8));
            if (n == 1 && !fix) {
                in_map_.push_back({d.reg, false, d.slot});
                continue;
            }
            if (gs_) return "geometry shader input register with several declarations";
            const uint32_t t = m_.temp();
            in_map_.push_back({d.reg, true, t});
            for (const IoDecl& e : ins_) {
                if (e.reg != d.reg) continue;
                m_.emit(Op::kMov, rdst(t, e.mask), isrc(e.slot, scalar_sem(e.sem) ? swz_rep(0) : kSwzId));
                if (e.sem == Sem::kFragCoord && (e.mask & 8)) m_.emit(Op::kDiv, rdst(t, 8), one(), isrc(e.slot, swz_rep(3)));
            }
        }
        for (const IoDecl& d : outs_) {
            if (d.sem == Sem::kDepth || find(out_map_, d.reg)) continue;
            uint32_t n = 0;
            for (const IoDecl& e : outs_) n += e.reg == d.reg && e.sem != Sem::kDepth;
            if (n == 1) {
                out_map_.push_back({d.reg, false, d.slot});
                continue;
            }
            const uint32_t t = m_.temp();
            out_map_.push_back({d.reg, true, t});
            for (const IoDecl& e : outs_)
                if (e.reg == d.reg && e.sem != Sem::kDepth) exits_.push_back({e.slot, t, e.mask});
        }
        return nullptr;
    }

    // ---- operands

    const char* rel_reg(const Index& x, uint32_t& rt, uint8_t& rc) {
        rc = static_cast<uint8_t>(x.rcomp);
        if (x.rtype == kOTemp) {
            if (x.rreg >= ntemps_) return "relative index register beyond dcl_temps";
            rt = x.rreg;
            return nullptr;
        }
        const XArr* a = xarr(x.rreg);
        if (!a || x.rarr >= a->len) return "relative index register in an undeclared or too small indexable temp";
        rt = scratch();
        m_.emit(Op::kMov, rdst(rt), rsrc(a->first + x.rarr));
        return nullptr;
    }

    // x#[imm] or x#[imm + r.c] -> IR temp index and relative register
    const char* xindex(const Operand& o, uint32_t& index, uint32_t& rel, uint8_t& rc) {
        if (o.dim != 2 || o.idx[0].rel) return "bad indexable temp operand";
        const XArr* a = xarr(o.idx[0].imm);
        if (!a) return "undeclared indexable temp";
        const Index& x = o.idx[1];
        rel = kNoRel, rc = 0;
        if (!x.rel) {
            if (x.imm >= a->len) return "indexable temp index out of range";
            index = a->first + x.imm;
            return nullptr;
        }
        uint32_t rt;
        if (const char* e = rel_reg(x, rt, rc)) return e;
        if (x.imm < a->len) {
            index = a->first + x.imm, rel = rt;
            return nullptr;
        }
        const uint32_t s = scratch(); // base outside the array: fold it into the relative register
        m_.emit(Op::kIAdd, rdst(s, 1), rsrc(rt, swz_rep(rc)), msrc(imm(x.imm, x.imm, x.imm, x.imm)));
        index = a->first, rel = s, rc = 0;
        return nullptr;
    }

    const char* src(const Operand& o, Mods md, Src& s) {
        switch (o.type) {
        case kOTemp:
            if (o.dim != 1 || o.idx[0].rel) return "bad temp operand";
            if (o.idx[0].imm >= ntemps_) return "temp register beyond dcl_temps";
            s = rsrc(o.idx[0].imm);
            break;
        case kOPrimId: {
            const RegMap* r = gs_ ? find(in_map_, kPrimReg) : nullptr;
            if (!r || o.dim) return "read of an undeclared vPrim";
            s = isrc(r->index, swz_rep(0));
            if (o.mod) return "modifier on vPrim";
            return nullptr;
        }
        case kOInput: {
            if (gs_) { // v[vertex][register], the vertex relatively indexed
                if (o.dim != 2 || o.idx[1].rel) return "bad geometry shader input operand";
                const RegMap* r = find(in_map_, o.idx[1].imm);
                if (!r) return "read of an undeclared input register";
                if (o.idx[0].imm >= gs_verts_ && !o.idx[0].rel) return "input vertex out of range";
                s = gsrc(o.idx[0].imm, r->index);
                if (o.idx[0].rel) {
                    uint32_t rt;
                    uint8_t rc;
                    if (const char* e = rel_reg(o.idx[0], rt, rc)) return e;
                    s.rel = rt, s.rel_comp = rc;
                }
                break;
            }
            if (o.dim != 1) return "bad input operand";
            if (o.idx[0].rel) return "relatively indexed input not supported";
            const RegMap* r = find(in_map_, o.idx[0].imm);
            if (!r) return "read of an undeclared input register";
            s = r->temp ? rsrc(r->index) : isrc(r->index);
            break;
        }
        case kOIndexable:
            s = Src{};
            s.file = File::kTemp;
            if (const char* e = xindex(o, s.index, s.rel, s.rel_comp)) return e;
            break;
        case kOCb: {
            if (o.dim != 2 || o.idx[0].rel) return "bad constant buffer operand";
            uint32_t n = 0;
            for (const ConstBuf& c : m_.cbufs)
                if (c.binding == o.idx[0].imm) n = c.vec4s;
            if (!n) return "undeclared constant buffer";
            const uint16_t buf = static_cast<uint16_t>(o.idx[0].imm);
            const Index& x = o.idx[1];
            if (!x.rel) {
                if (x.imm >= n) return "constant buffer index beyond its declared size";
                s = csrc(buf, x.imm);
                break;
            }
            // D3D10: out-of-range reads give 0
            uint32_t a;
            uint8_t ac;
            if (const char* e = rel_reg(x, a, ac)) return e;
            if (x.imm) {
                const uint32_t sum = scratch();
                m_.emit(Op::kIAdd, rdst(sum, 1), rsrc(a, swz_rep(ac)), msrc(imm(x.imm, x.imm, x.imm, x.imm)));
                a = sum, ac = 0;
            }
            const uint32_t v = scratch(), c = scratch();
            Src cs = csrc(buf, 0);
            cs.rel = a, cs.rel_comp = ac;
            m_.emit(Op::kMov, rdst(v), cs);
            m_.emit(Op::kULt, rdst(c, 1), rsrc(a, swz_rep(ac)), msrc(imm(n, n, n, n)));
            m_.emit(Op::kAnd, rdst(v), rsrc(v), rsrc(c, swz_rep(0)));
            s = rsrc(v);
            break;
        }
        case kOImm32: s = msrc(imm(o.imm[0], o.imm[1], o.imm[2], o.imm[3])); break;
        case kOIcb: return "immediate constant buffer not supported";
        default: return "unsupported source operand type";
        }
        if (o.ncomp == 0) return "source operand without components";
        if (o.sel_mask) return "source operand in mask selection mode";
        s.swizzle = o.swz;
        const bool neg = o.mod & 1, abs = o.mod & 2; // T:757
        switch (md) {
        case Mods::kFloat: s.neg = neg, s.abs = abs; break;
        case Mods::kNone:
            if (o.mod) return "modifier on an operand that takes none";
            break;
        case Mods::kInt:
            if (abs) return "abs modifier on an integer operand";
            if (neg) { // two's complement negate
                const uint32_t t = scratch();
                m_.emit(Op::kINeg, rdst(t), s);
                s = rsrc(t);
            }
            break;
        case Mods::kFloatPre:
            if (o.mod) {
                const uint32_t t = scratch();
                s.neg = neg, s.abs = abs;
                m_.emit(Op::kMov, rdst(t), s);
                s = rsrc(t);
            }
            break;
        }
        return nullptr;
    }

    // File kNone for the null register
    const char* dst(const Operand& o, bool sat, Dst& d) {
        d = Dst{};
        if (o.type == kONull) {
            d.file = File::kNone;
            return nullptr;
        }
        uint8_t mask;
        if (o.ncomp == 2) {
            if (!o.sel_mask) return "destination operand not in mask selection mode";
            mask = static_cast<uint8_t>(o.mask);
        } else if (o.ncomp == 1) {
            mask = 1;
        } else {
            return "destination operand without components";
        }
        if (!mask) return "empty destination mask";
        if (o.mod) return "modifier on a destination operand";
        switch (o.type) {
        case kOTemp:
            if (o.dim != 1 || o.idx[0].rel) return "bad temp operand";
            if (o.idx[0].imm >= ntemps_) return "temp register beyond dcl_temps";
            d = rdst(o.idx[0].imm, mask);
            break;
        case kOIndexable:
            d.file = File::kTemp, d.mask = mask;
            if (const char* e = xindex(o, d.index, d.rel, d.rel_comp)) return e;
            break;
        case kOOutput: {
            if (o.dim != 1 || o.idx[0].rel) return "bad output operand";
            const RegMap* r = find(out_map_, o.idx[0].imm);
            if (!r) return "write to an undeclared output register";
            d = r->temp ? rdst(r->index, mask) : odst(r->index, mask);
            break;
        }
        case kOOutDepth: {
            const IoDecl* dd = nullptr;
            for (const IoDecl& e : outs_)
                if (e.sem == Sem::kDepth) dd = &e;
            if (!dd || o.dim) return "write to an undeclared depth output";
            d = odst(dd->slot, mask);
            break;
        }
        default: return "unsupported destination operand type";
        }
        d.sat = sat;
        return nullptr;
    }

    const char* cond(const Operand& o, bool nz, Src& c) {
        if (const char* e = src(o, Mods::kNone, c)) return e;
        c = swizzled(c, swz_rep(0));
        if (!nz) {
            const uint32_t t = scratch();
            m_.emit(Op::kIEq, rdst(t, 1), c, zero());
            c = rsrc(t, swz_rep(0));
        }
        return nullptr;
    }

    // ---- instructions

    const char* inst(const uint32_t* t, size_t p, size_t end, uint32_t opc, uint32_t tok) {
        pool_used_ = 0;
        const bool is_dcl = (opc >= kDclResource && opc <= kDclGlobalFlags) || opc == kDclStream;
        if (is_dcl && decl_done_) return op_error(opc, "declaration after the first instruction");
        if (!is_dcl && !decl_done_)
            if (const char* e = finalize()) return e;
        size_t q = p + 1;
        int8_t off[3] = {};
        bool controls = false;
        for (bool ext = tok >> 31; ext;) { // T:583
            if (q >= end) return op_error(opc, "extended opcode token past the end");
            const uint32_t e = t[q++];
            const uint32_t et = bits(e, 0, 6);
            if (et == 1) {
                for (unsigned k = 0; k < 3; ++k)
                    off[k] = static_cast<int8_t>(static_cast<int32_t>(bits(e, 9 + 4 * k, 4) << 28) >> 28);
                controls = true;
            } else if (et != 0) {
                return op_error(opc, "unsupported extended opcode token");
            }
            ext = e >> 31;
        }
        if (is_dcl) {
            if (controls) return op_error(opc, "extended opcode token on a declaration");
            return decl(t, q, end, opc, tok);
        }
        ops_.clear();
        while (q < end) {
            Operand o;
            if (const char* e = parse_operand(t, q, end, o, false)) return op_error(opc, e);
            ops_.push_back(o);
        }
        const bool tex = opc == kSample || opc == kSampleB || opc == kSampleL || opc == kSampleD || opc == kSampleC ||
                         opc == kSampleCLz || opc == kLd || opc == kLdMs;
        if (controls && !tex) return op_error(opc, "sample controls on an instruction that takes no texel offsets");
        const char* e = exec(opc, tok, off);
        return e ? op_error(opc, e) : nullptr;
    }

    struct Alu {
        uint32_t opc;
        Op op;
        uint8_t srcs;
        Mods md;
    };

    const char* exec(uint32_t opc, uint32_t tok, const int8_t off[3]) {
        constexpr Mods F = Mods::kFloat, I = Mods::kInt;
        static constexpr Alu kAlu[] = {
            {kAdd, Op::kAdd, 2, F}, {kAnd, Op::kAnd, 2, I}, {kDerivRtx, Op::kDdx, 1, F}, {kDerivRty, Op::kDdy, 1, F},
            {kDiv, Op::kDiv, 2, F}, {kDp2, Op::kDp2, 2, F}, {kDp3, Op::kDp3, 2, F}, {kDp4, Op::kDp4, 2, F},
            {kEq, Op::kSeq, 2, F}, {kExp, Op::kExp2, 1, F}, {kFrc, Op::kFract, 1, F}, {kGe, Op::kSge, 2, F},
            {kIadd, Op::kIAdd, 2, I}, {kIeq, Op::kIEq, 2, I}, {kIge, Op::kIGe, 2, I}, {kIlt, Op::kILt, 2, I},
            {kImax, Op::kIMax, 2, I}, {kImin, Op::kIMin, 2, I}, {kIne, Op::kINe, 2, I}, {kIneg, Op::kINeg, 1, I},
            {kIshl, Op::kShl, 2, I}, {kIshr, Op::kIShr, 2, I}, {kItof, Op::kI2F, 1, I}, {kLog, Op::kLog2, 1, F},
            {kLt, Op::kSlt, 2, F}, {kMad, Op::kMad, 3, F}, {kMin, Op::kMin, 2, F}, {kMax, Op::kMax, 2, F},
            {kMov, Op::kMov, 1, F}, {kMul, Op::kMul, 2, F}, {kNe, Op::kSne, 2, F}, {kNot, Op::kNot, 1, I},
            {kOr, Op::kOr, 2, I}, {kRoundNe, Op::kRound, 1, F}, {kRoundNi, Op::kFloor, 1, F}, {kRoundPi, Op::kCeil, 1, F},
            {kRoundZ, Op::kTrunc, 1, F}, {kRsq, Op::kRsq, 1, F}, {kSqrt, Op::kSqrt, 1, F}, {kUlt, Op::kULt, 2, I},
            {kUge, Op::kUGe, 2, I}, {kUmax, Op::kUMax, 2, I}, {kUmin, Op::kUMin, 2, I}, {kUshr, Op::kUShr, 2, I},
            {kUtof, Op::kU2F, 1, I}, {kXor, Op::kXor, 2, I},
        };
        const bool sat = bits(tok, 13, 1);        // T:523
        const bool nz = bits(tok, 18, 1);         // T:484, VGPU10_INSTRUCTION_TEST_NONZERO
        const std::vector<Operand>& o = ops_;
        auto want = [&](size_t n) { return o.size() == n; };
        Src c;
        Dst d, d2;
        switch (opc) {
        case kNop: return want(0) ? nullptr : "wrong operand count";
        case kLoop: case kEndloop: case kBreak: case kContinue: case kElse: case kEndif: case kRet: {
            if (!want(0)) return "wrong operand count";
            const Op op = opc == kLoop ? Op::kLoop : opc == kEndloop ? Op::kEndLoop : opc == kBreak ? Op::kBreak :
                          opc == kContinue ? Op::kCont : opc == kElse ? Op::kElse : opc == kEndif ? Op::kEndIf : Op::kRet;
            if (op == Op::kRet) emit_exit();
            m_.emit(op);
            return nullptr;
        }
        case kIf: case kBreakc: case kContinuec: case kRetc: case kDiscard: {
            if (!want(1)) return "wrong operand count";
            if (opc == kDiscard && !ps_) return "discard outside the pixel shader";
            if (const char* e = cond(o[0], nz, c)) return e;
            if (opc == kDiscard) { // the pixel goes on for the derivatives of the others (discard, sm4 asm)
                m_.emit(Op::kDemote, {}, c);
            } else {
                m_.emit(Op::kIf, {}, c);
                if (opc == kIf) return nullptr;
                if (opc == kRetc) emit_exit();
                m_.emit(opc == kBreakc ? Op::kBreak : opc == kContinuec ? Op::kCont : Op::kRet);
                m_.emit(Op::kEndIf);
            }
            return nullptr;
        }
        case kEmit: case kCut: case kEmitThenCut: case kEmitStream: case kCutStream: case kEmitThenCutStream: {
            if (!gs_) return "outside a geometry shader";
            const bool stream = opc >= kEmitStream;
            if (!want(stream ? 1 : 0)) return "wrong operand count";
            uint8_t unit = 0;
            if (stream) {
                if (o[0].type != kOStream || o[0].dim != 1 || o[0].idx[0].rel || o[0].idx[0].imm >= kMaxVertexStreams)
                    return "bad stream operand";
                unit = static_cast<uint8_t>(o[0].idx[0].imm);
            }
            if (opc != kCut && opc != kCutStream) {
                emit_exit();
                m_.emit(Op::kEmit).unit = unit;
            }
            if (opc != kEmit && opc != kEmitStream) m_.emit(Op::kEndPrim).unit = unit;
            return nullptr;
        }
        case kMovc: {
            if (!want(4)) return "wrong operand count";
            Src a, b;
            if (const char* e = src(o[1], Mods::kNone, c)) return e;
            if (const char* e = src(o[2], Mods::kFloat, a)) return e;
            if (const char* e = src(o[3], Mods::kFloat, b)) return e;
            if (const char* e = dst(o[0], sat, d)) return e;
            if (d.file != File::kNone) m_.emit(Op::kSel, d, c, a, b);
            return nullptr;
        }
        case kFtoi: case kFtou: { // saturating, NaN -> 0
            if (!want(2)) return "wrong operand count";
            if (sat) return "saturate on an integer result";
            if (const char* e = src(o[1], Mods::kFloatPre, c)) return e;
            if (const char* e = dst(o[0], false, d)) return e;
            if (d.file == File::kNone) return nullptr;
            const uint32_t v = scratch(), ord = scratch();
            m_.emit(opc == kFtoi ? Op::kF2I : Op::kF2U, rdst(v, d.mask), c);
            m_.emit(Op::kSeq, rdst(ord, d.mask), c, c);
            m_.emit(Op::kAnd, d, rsrc(v), rsrc(ord));
            return nullptr;
        }
        case kImul: {
            if (!want(4)) return "wrong operand count";
            if (sat) return "saturate on an integer result";
            if (o[0].type != kONull) return "high result of imul not supported";
            Src a, b;
            if (const char* e = src(o[2], Mods::kInt, a)) return e;
            if (const char* e = src(o[3], Mods::kInt, b)) return e;
            if (const char* e = dst(o[1], false, d)) return e;
            if (d.file != File::kNone) m_.emit(Op::kIMul, d, a, b);
            return nullptr;
        }
        case kImad: {
            if (!want(4)) return "wrong operand count";
            if (sat) return "saturate on an integer result";
            Src a, b;
            if (const char* e = src(o[1], Mods::kInt, a)) return e;
            if (const char* e = src(o[2], Mods::kInt, b)) return e;
            if (const char* e = src(o[3], Mods::kInt, c)) return e;
            if (const char* e = dst(o[0], false, d)) return e;
            if (d.file == File::kNone) return nullptr;
            const uint32_t t = scratch();
            m_.emit(Op::kIMul, rdst(t, d.mask), a, b);
            m_.emit(Op::kIAdd, d, rsrc(t), c);
            return nullptr;
        }
        case kUdiv: { // division by 0 gives 0xffffffff in quotient and remainder
            if (!want(4)) return "wrong operand count";
            if (sat) return "saturate on an integer result";
            Src a, b;
            if (const char* e = src(o[2], Mods::kInt, a)) return e;
            if (const char* e = src(o[3], Mods::kInt, b)) return e;
            if (const char* e = dst(o[0], false, d)) return e;
            if (const char* e = dst(o[1], false, d2)) return e;
            const bool q = d.file != File::kNone, r = d2.file != File::kNone;
            const uint8_t mask = static_cast<uint8_t>((q ? d.mask : 0) | (r ? d2.mask : 0));
            if (!mask) return nullptr;
            const uint32_t z = scratch(), tq = scratch(), tr = scratch();
            m_.emit(Op::kIEq, rdst(z, mask), b, zero());
            if (q) m_.emit(Op::kUDiv, rdst(tq, d.mask), a, b);
            if (r) m_.emit(Op::kUMod, rdst(tr, d2.mask), a, b);
            if (q) m_.emit(Op::kOr, d, rsrc(tq), rsrc(z));
            if (r) m_.emit(Op::kOr, d2, rsrc(tr), rsrc(z));
            return nullptr;
        }
        case kSincos: {
            if (!want(3)) return "wrong operand count";
            if (const char* e = src(o[2], Mods::kFloat, c)) return e;
            if (const char* e = dst(o[0], sat, d)) return e;
            if (const char* e = dst(o[1], sat, d2)) return e;
            const bool s = d.file != File::kNone, k = d2.file != File::kNone;
            if (s && k) { // the sine may overwrite the source
                const uint32_t t = scratch();
                m_.emit(Op::kCos, rdst(t, d2.mask), c);
                m_.emit(Op::kSin, d, c);
                m_.emit(Op::kMov, d2, rsrc(t));
            } else if (s) {
                m_.emit(Op::kSin, d, c);
            } else if (k) {
                m_.emit(Op::kCos, d2, c);
            }
            return nullptr;
        }
        case kSample: case kSampleB: case kSampleL: case kSampleD: case kSampleC: case kSampleCLz:
            return sample(opc, sat, off);
        case kLd: case kLdMs: return load(opc, sat, off);
        case kResinfo: return resinfo(tok, sat);
        default: break;
        }
        for (const Alu& a : kAlu) {
            if (a.opc != opc) continue;
            if (!want(1u + a.srcs)) return "wrong operand count";
            const OpClass cls = op_info(a.op).cls;
            const bool int_result = (cls == OpClass::kI && a.op != Op::kI2F && a.op != Op::kU2F) ||
                                    (a.op >= Op::kSlt && a.op <= Op::kSgt);
            if (sat && int_result) return "saturate on an integer result";
            if ((a.op == Op::kDdx || a.op == Op::kDdy) && !ps_) return "derivative outside the pixel shader";
            Src s[3];
            for (uint8_t k = 0; k < a.srcs; ++k)
                if (const char* e = src(o[1 + k], a.md, s[k])) return e;
            if (const char* e = dst(o[0], sat, d)) return e;
            if (d.file != File::kNone) m_.emit(a.op, d, s[0], s[1], s[2]);
            return nullptr;
        }
        return "unsupported instruction";
    }

    const char* resource(const Operand& o, Res*& r) {
        if (o.type != kOResource || o.dim != 1 || o.idx[0].rel || o.mod || o.sel_mask) return "bad resource operand";
        r = res(o.idx[0].imm);
        return r ? nullptr : "undeclared resource";
    }

    // Texture op into dst through the resource operand's swizzle
    void tex_out(Op op, const Res& r, const Operand& ro, const Dst& d, const Src& a, const Src& b, const Src& c,
                 const int8_t off[3]) {
        const bool direct = ro.swz == kSwzId;
        const uint32_t t = direct ? 0 : scratch();
        Inst& in = m_.emit(op, direct ? d : rdst(t), a, b, c);
        in.unit = static_cast<uint8_t>(r.reg), in.target = r.target;
        for (unsigned k = 0; k < 3; ++k) in.offset[k] = off[k];
        if (!direct) m_.emit(Op::kMov, d, rsrc(t, ro.swz));
    }

    static const char* check_offsets(TexTarget t, const int8_t off[3]) {
        for (uint8_t k = offset_axes(t); k < 3; ++k)
            if (off[k]) return "texel offset on an axis the resource does not have";
        return nullptr;
    }

    const char* sample(uint32_t opc, bool sat, const int8_t off[3]) {
        const size_t n = opc == kSample ? 4 : opc == kSampleD ? 6 : 5;
        if (ops_.size() != n) return "wrong operand count";
        const std::vector<Operand>& o = ops_;
        Res* r;
        if (const char* e = resource(o[2], r)) return e;
        if (o[3].type != kOSampler || o[3].dim != 1 || o[3].idx[0].rel) return "bad sampler operand";
        if (o[3].idx[0].imm != r->reg) return "resource and sampler registers differ";
        if (!samp(r->reg)) return "undeclared sampler";
        const bool cmp = opc == kSampleC || opc == kSampleCLz;
        if (cmp != r->cmp)
            return cmp ? "depth compare with a default-mode sampler" : "comparison sampler without depth compare";
        if (r->target == TexTarget::kBuffer || is_ms(r->target)) return "sampling a buffer or multisampled resource";
        if ((opc == kSample || opc == kSampleB || opc == kSampleC) && !ps_)
            return "implicit LOD sampling outside the pixel shader";
        if (const char* e = check_offsets(r->target, off)) return e;
        Src a, b, c;
        if (const char* e = src(o[1], Mods::kFloat, a)) return e;
        if (opc == kSampleB || opc == kSampleL || opc == kSampleC || opc == kSampleCLz) {
            if (const char* e = src(o[4], Mods::kFloat, b)) return e;
            b = swizzled(b, swz_rep(0));
            if (opc == kSampleB) { // D3D10 clamps the bias to [-16, 15.99]
                const uint32_t t = scratch(), lo = std::bit_cast<uint32_t>(-16.0f), hi = std::bit_cast<uint32_t>(15.99f);
                m_.emit(Op::kMax, rdst(t, 1), b, msrc(imm(lo, lo, lo, lo)));
                m_.emit(Op::kMin, rdst(t, 1), rsrc(t), msrc(imm(hi, hi, hi, hi)));
                b = rsrc(t, swz_rep(0));
            }
        } else if (opc == kSampleD) {
            if (const char* e = src(o[4], Mods::kFloat, b)) return e;
            if (const char* e = src(o[5], Mods::kFloat, c)) return e;
        }
        Dst d;
        if (const char* e = dst(o[0], sat, d)) return e;
        if (d.file == File::kNone) return nullptr;
        switch (opc) {
        case kSample: tex_out(Op::kTex, *r, o[2], d, a, {}, {}, off); break;
        case kSampleB: tex_out(Op::kTxb, *r, o[2], d, a, b, {}, off); break;
        case kSampleL: tex_out(Op::kTxl, *r, o[2], d, a, b, {}, off); break;
        case kSampleD: tex_out(Op::kTxd, *r, o[2], d, a, b, c, off); break;
        default: {
            if (r->target == TexTarget::kShadowCubeArray) { // reference in s1.y, lod in s1.x
                if (opc == kSampleC) return "implicit LOD compare on a cube array (no IR form)";
                const uint32_t l = scratch();
                m_.emit(Op::kMov, rdst(l, 1), zero());
                m_.emit(Op::kMov, rdst(l, 2), b);
                tex_out(Op::kTxl, *r, o[2], d, a, rsrc(l), {}, off);
                break;
            }
            const uint8_t rc = ref_comp(r->target);
            const uint32_t s0 = scratch();
            m_.emit(Op::kMov, rdst(s0, static_cast<uint8_t>((1u << rc) - 1)), a);
            m_.emit(Op::kMov, rdst(s0, static_cast<uint8_t>(1u << rc)), b);
            if (opc == kSampleC) tex_out(Op::kTex, *r, o[2], d, rsrc(s0), {}, {}, off);
            else tex_out(Op::kTxl, *r, o[2], d, rsrc(s0), zero(), {}, off);
            break;
        }
        }
        return nullptr;
    }

    const char* load(uint32_t opc, bool sat, const int8_t off[3]) {
        if (ops_.size() != (opc == kLd ? 3u : 4u)) return "wrong operand count";
        const std::vector<Operand>& o = ops_;
        Res* r;
        if (const char* e = resource(o[2], r)) return e;
        if (is_ms(r->target) != (opc == kLdMs))
            return opc == kLd ? "ld on a multisampled resource" : "ld_ms on a single-sampled resource";
        if (is_cube(r->target)) return "texel load from a cube resource";
        if (const char* e = check_offsets(r->target, off)) return e;
        Src a, l;
        if (const char* e = src(o[1], Mods::kInt, a)) return e;
        if (opc == kLdMs) {
            if (const char* e = src(o[3], Mods::kInt, l)) return e;
            l = swizzled(l, swz_rep(0));
        } else {
            l = r->target == TexTarget::kBuffer ? zero() : swizzled(a, swz_rep(3)); // mip level in the address's w
        }
        Dst d;
        if (const char* e = dst(o[0], sat, d)) return e;
        if (d.file != File::kNone) tex_out(Op::kTxf, *r, o[2], d, a, l, {}, off);
        return nullptr;
    }

    const char* resinfo(uint32_t tok, bool sat) {
        if (ops_.size() != 3) return "wrong operand count";
        const std::vector<Operand>& o = ops_;
        const uint32_t mode = bits(tok, 11, 2); // T:442
        if (mode > 2) return "bad resinfo return type";
        Res* r;
        if (const char* e = resource(o[2], r)) return e;
        if (r->target == TexTarget::kBuffer) return "resinfo on a buffer";
        Src l;
        if (const char* e = src(o[1], Mods::kInt, l)) return e;
        l = swizzled(l, swz_rep(0));
        Dst d;
        if (const char* e = dst(o[0], sat, d)) return e;
        if (d.file == File::kNone) return nullptr;
        const uint32_t lv = scratch(), v = scratch(), in = scratch();
        auto txs = [&](const Dst& td, const Src& s) {
            Inst& i = m_.emit(Op::kTxs, td, s);
            i.unit = static_cast<uint8_t>(r->reg), i.target = r->target;
        };
        txs(rdst(lv, 8), zero());
        txs(rdst(v, 7), is_ms(r->target) ? zero() : l);
        m_.emit(Op::kULt, rdst(in, 7), l, rsrc(lv, swz_rep(3)));
        m_.emit(Op::kAnd, rdst(v, 7), rsrc(v), rsrc(in));
        m_.emit(Op::kMov, rdst(v, 8), rsrc(lv));
        if (mode != 2) m_.emit(Op::kU2F, rdst(v), rsrc(v));
        if (mode == 1) m_.emit(Op::kDiv, rdst(v, 7), one(), rsrc(v));
        m_.emit(Op::kMov, d, rsrc(v, o[2].swz));
        return nullptr;
    }
};

} // namespace detail

// Decodes a whole program (version token, length token, declarations, instructions). nullptr on success, else error text.
inline const char* decode(const uint32_t* tok, size_t count, gpu::shader::Module& out) {
    detail::Decoder d(out);
    return d.run(tok, count);
}

} // namespace svgaemu::sm4
