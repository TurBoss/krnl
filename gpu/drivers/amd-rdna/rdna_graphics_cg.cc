// RDNA hardware graphics shader generation for transformed vertices
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-rdna/rdna_graphics_cg.h"
#include "drivers/amd-rdna/rdna_format.h"
#include "drivers/amd-rdna/rdna_isa.h"

namespace fb::rdna {
namespace {
using namespace isa;

constexpr uint32_t kMrt0 = 0, kPos0 = 12, kParam0 = 32;
constexpr uint32_t kVertexBytes = 32;

struct GraphicsEncoder : Encoder {
    // Raw MUBUF loads with byte offsets. Bypass the per-CU and per-array
    // caches since the CPU can have uploaded new data since the previous draw.
    void fetch4(uint32_t dst, uint32_t byte_offset) {
        word((gfx11() ? 0xe05c6000u : 0xe038d000u) | byte_offset); // BUFFER_LOAD_DWORDX4 OFFEN GLC DLC
        word((gfx11() ? 0x80400000u : 0x80000000u) | dst << 8); // v0, s[0:3], SOFFSET = 0
    }

    void vertex() {
        if (gfx11()) ngg_begin();
        v2_imm(Shl, 0, 5, 0);
        fetch4(1, 0);
        fetch4(5, 16);
        wait_vm();
        if (gfx11()) return ngg_end(1, 5, 9);
        export4(kPos0, 1);
        export4(kParam0, 5);
        end();
    }

    void pixel(bool flat, bool sample) {
        interp_begin(sample ? 12 : 0);
        for (uint32_t c = 0; c < (sample ? 2u : 4u); ++c) interpolate(2 + c, 0, c, flat, 0, 6 + c);
        if (sample) emit_sample_2d_lz(*this, 2, 2, 0, 8);
        interp_end();
        export4(kMrt0, 2);
        end();
    }
};
bool compile(Isa target, bool flat, bool sample, GraphicsShaders& out) {
    out = {};
    GraphicsEncoder vs{{target, out.vs}}, ps{{target, out.ps}};
    vs.vertex();
    ps.pixel(flat, sample);
    if (vs.ok && ps.ok) return true;
    out = {};
    return false;
}

uint32_t clamp_code(abi::PipeWrap wrap) {
    switch (wrap) {
    case abi::PipeWrap::kRepeat: return 0;
    case abi::PipeWrap::kMirroredRepeat: return 1;
    case abi::PipeWrap::kClampToEdge: return 2;
    case abi::PipeWrap::kMirrorClampToEdge: return 3;
    default: return UINT32_MAX;
    }
}
namespace S = gpu::shader;
constexpr uint32_t kPrimMask = kPixelUserSgprs, kLive = kPixelUserSgprs + 1;
constexpr uint32_t kImage = 88, kSampler = 96, kScratch = 10;

// Address components per target: coordinates, layer index and MIMG DIM.
struct ImageDims {
    uint8_t coords, layer, dim;
    int8_t ref;
    bool cube, ms;
};
bool image_dims(S::TexTarget t, ImageDims& out) {
    switch (t) {
    case S::TexTarget::k1D: out = {1, 0, 0, -1, false, false}; return true;
    case S::TexTarget::k2D: case S::TexTarget::kRect: out = {2, 0, 1, -1, false, false}; return true;
    case S::TexTarget::k3D: out = {3, 0, 2, -1, false, false}; return true;
    case S::TexTarget::kCube: out = {3, 0, 3, -1, true, false}; return true;
    case S::TexTarget::k1DArray: out = {1, 1, 4, -1, false, false}; return true;
    case S::TexTarget::k2DArray: out = {2, 1, 5, -1, false, false}; return true;
    case S::TexTarget::kCubeArray: out = {3, 1, 3, -1, true, false}; return true;
    case S::TexTarget::k2DMS: out = {2, 0, 6, -1, false, true}; return true;
    case S::TexTarget::k2DMSArray: out = {2, 1, 7, -1, false, true}; return true;
    case S::TexTarget::kShadow1D: out = {1, 0, 0, 1, false, false}; return true;
    case S::TexTarget::kShadow2D: case S::TexTarget::kShadowRect: out = {2, 0, 1, 2, false, false}; return true;
    case S::TexTarget::kShadowCube: out = {3, 0, 3, 3, true, false}; return true;
    case S::TexTarget::kShadow1DArray: out = {1, 1, 4, 2, false, false}; return true;
    case S::TexTarget::kShadow2DArray: out = {2, 1, 5, 3, false, false}; return true;
    default: return false;
    }
}

struct PixelIo final : FragmentIo {
    const PixelKey& key;
    PixelShader& out;
    const char* why = nullptr;
    PixelIo(const PixelKey& k, PixelShader& o) : key(k), out(o) {}

    bool inputs(isa::Encoder& enc, const S::Module& ir, uint32_t first) override {
        bool linear = false, pos = false, face = false;
        for (const auto& in : ir.inputs) {
            linear |= in.interp == S::Interp::kNoPerspective;
            pos |= in.sem == S::Sem::kFragCoord;
            face |= in.sem == S::Sem::kFrontFace;
        }
        // PERSP_CENTER, LINEAR_CENTER, POS_{X,Y,Z,W}_FLOAT, FRONT_FACE in VGPR order.
        out.input_ena = 2u | (linear ? 1u << 5 : 0) | (pos ? 0xfu << 8 : 0) | (face ? 1u << 12 : 0);
        const uint32_t lin = 2, xyzw = linear ? 4 : 2, facing = xyzw + (pos ? 4 : 0);
        enc.smov(enc.gfx11() ? 125 : 124, kPrimMask); // M0
        for (uint32_t n = 0; n < ir.inputs.size(); ++n) {
            const auto& in = ir.inputs[n];
            const uint32_t dst = first + 4 * n;
            switch (in.sem) {
            case S::Sem::kFragCoord:
                enc.copy(dst, xyzw);
                enc.v2(isa::Mul, dst + 1, 4, xyzw + 1);
                enc.v2(isa::Add, dst + 1, 5, dst + 1);
                enc.copy(dst + 2, xyzw + 2);
                enc.copy(dst + 3, xyzw + 3);
                continue;
            case S::Sem::kFrontFace:
                enc.cmp(isa::FLt, isa::kZero, facing);
                enc.v1(isa::Mov, dst, isa::kMinusOne);
                enc.v2(isa::Select, dst, isa::kZero, dst);
                for (uint32_t c = 1; c < 4; ++c) enc.imm(dst + c, 0);
                continue;
            case S::Sem::kGeneric: case S::Sem::kColor: case S::Sem::kTexCoord: case S::Sem::kFog: break;
            default: return (why = "pixel input semantic"), false;
            }
            const uint32_t attr = static_cast<uint32_t>(out.params.size());
            const bool flat = in.interp == S::Interp::kFlat || (key.flat_colors && in.sem == S::Sem::kColor);
            if (attr >= kMaxParams || !out.params.push(static_cast<uint8_t>(n)) || !out.flat.push(flat))
                return (why = "pixel inputs"), false;
            const bool noperspective = in.interp == S::Interp::kNoPerspective;
            for (uint32_t c = 0; c < 4; ++c) {
                if (in.mask >> c & 1u) enc.interpolate(dst + c, attr, c, flat, noperspective ? lin : 0, kScratch);
                else enc.imm(dst + c, 0);
            }
        }
        return enc.ok;
    }

    bool texture(isa::Encoder& enc, const S::Inst& i, uint32_t ops, uint32_t dst) override {
        using S::Op;
        ImageDims d;
        const bool offset = S::has_tex_offset(i);
        if (!image_dims(i.target, d) || (offset && (i.op == Op::kTxs || i.op == Op::kTxp))) return (why = "texture target"), false;
        uint32_t op10, op11;
        bool sampled = true;
        switch (i.op) {
        case Op::kTex: case Op::kTxp: op10 = offset ? 48 : 32, op11 = offset ? 37 : 27; break;
        case Op::kTxd: op10 = offset ? 50 : 34, op11 = offset ? 38 : 28; break;
        case Op::kTxl: op10 = offset ? 52 : 36, op11 = offset ? 39 : 29; break;
        case Op::kTxb: op10 = offset ? 53 : 37, op11 = offset ? 40 : 30; break;
        case Op::kTxf: op10 = op11 = d.ms ? 0u : 1u, sampled = false; break; // IMAGE_LOAD (MS) or IMAGE_LOAD_MIP
        case Op::kTxs: op10 = 14, op11 = 23, sampled = false; break; // IMAGE_GET_RESINFO
        default: return false;
        }
        if (d.ms && sampled) return (why = "msaa texture op"), false;
        if (d.cube && (i.op == Op::kTxf || i.op == Op::kTxd || i.op == Op::kTxp || (d.layer && i.op == Op::kTxs)))
            return (why = "cube texture op"), false;
        if (d.ref >= 0) {
            if (!sampled || (i.op == Op::kTxp && d.ref >= 3)) return (why = "shadow texture op"), false;
            op10 += 8, op11 += 5; // IMAGE_SAMPLE_C*
        }
        // Address order: offset, bias, z_compare, derivatives, coordinates, layer, LOD.
        const uint32_t base = ops + 12;
        uint32_t n = 0;
        auto at = [&] { return base + n++; };
        if (i.op == Op::kTxs) {
            if (d.ms) enc.imm(at(), 0);
            else enc.copy(at(), ops);
        } else {
            if (i.op == Op::kTxp) enc.v1(isa::Rcp, kScratch, isa::v(ops + 3));
            if (offset && sampled)
                enc.imm(at(), (uint32_t(i.offset[0]) & 63) | (uint32_t(i.offset[1]) & 63) << 8 | (uint32_t(i.offset[2]) & 63) << 16);
            if (i.op == Op::kTxb) enc.copy(at(), ops + 4);
            if (d.ref >= 0) {
                const uint32_t r = at();
                if (i.op == Op::kTxp) enc.v2(isa::Mul, r, isa::v(ops + d.ref), kScratch);
                else enc.copy(r, ops + d.ref);
            }
            if (i.op == Op::kTxd) {
                for (uint32_t k = 0; k < d.coords; ++k) enc.copy(at(), ops + 4 + k);
                for (uint32_t k = 0; k < d.coords; ++k) enc.copy(at(), ops + 8 + k);
            }
            if (d.cube) {
                const uint32_t u = at(), vr = at(), id = at();
                enc.cube(3, kScratch, ops, ops + 1, ops + 2); // ma = 2 * max(|x|,|y|,|z|)
                enc.v1(isa::Rcp, kScratch, isa::v(kScratch));
                enc.cube(1, u, ops, ops + 1, ops + 2); // sc
                enc.cube(2, vr, ops, ops + 1, ops + 2); // tc
                enc.cube(0, id, ops, ops + 1, ops + 2); // face id
                enc.v2(isa::Mul, u, isa::v(u), kScratch);
                enc.v2_imm(isa::Add, u, 0x3fc00000u, u); // + 1.5
                enc.v2(isa::Mul, vr, isa::v(vr), kScratch);
                enc.v2_imm(isa::Add, vr, 0x3fc00000u, vr); // + 1.5
                if (d.layer) {
                    enc.v2_imm(isa::Add, kScratch, 0x3f000000u, ops + 3);
                    enc.v1(isa::Floor, kScratch, isa::v(kScratch));
                    enc.v2_imm(isa::Mul, kScratch, 0x41000000u, kScratch); // * 8.0
                    enc.v2(isa::Add, id, isa::v(kScratch), id);
                }
            } else {
                for (uint32_t k = 0; k < d.coords; ++k) {
                    const uint32_t r = at();
                    if (i.op == Op::kTxp) enc.v2(isa::Mul, r, isa::v(ops + k), kScratch);
                    else if (i.op == Op::kTxf && i.offset[k]) enc.v2_imm(isa::IAdd, r, uint32_t(int32_t(i.offset[k])), ops + k);
                    else enc.copy(r, ops + k);
                }
                if (d.layer) {
                    const uint32_t r = at();
                    if (sampled) {
                        // Nearest layer as in gpu::sw. Clamping is part of the descriptor.
                        enc.v2_imm(isa::Add, r, 0x3f000000u, ops + d.coords);
                        enc.v1(isa::Floor, r, isa::v(r));
                    } else enc.copy(r, ops + d.coords);
                }
            }
            if (i.op == Op::kTxl || i.op == Op::kTxf) enc.copy(at(), ops + 4);
        }
        const uint32_t table = i.unit * kImageStride;
        enc.word(0xf40c0000u | kImage << 6); // S_LOAD_DWORDX8 s[88:95], s[0:1]
        enc.word((enc.gfx11() ? 0xf8000000u : 0xfa000000u) | table);
        if (sampled) {
            enc.word(0xf4080000u | kSampler << 6); // S_LOAD_DWORDX4 s[96:99], s[0:1]
            enc.word((enc.gfx11() ? 0xf8000000u : 0xfa000000u) | (table + 32));
        }
        enc.wait_lgkm();
        const uint32_t samp = sampled ? kSampler / 4 : 0;
        if (enc.gfx11()) {
            enc.word(0xf0000f00u | op11 << 18 | uint32_t{d.dim} << 2 | (sampled ? 0 : 1u << 7));
            enc.word(base | dst << 8 | (kImage / 4) << 16 | samp << 26);
        } else {
            enc.word(0xf0000f00u | op10 << 18 | uint32_t{d.dim} << 3 | (sampled ? 0 : 1u << 12));
            enc.word(base | dst << 8 | (kImage / 4) << 16 | samp << 21);
        }
        enc.wait_vm();
        return enc.ok;
    }

    void export4(isa::Encoder& enc, uint32_t target, uint32_t first, uint32_t en, bool done) {
        const uint32_t flags = done ? (enc.gfx11() ? 0x800u : 0x1800u) : 0;
        enc.word(0xf8000000u | en | target << 4 | flags);
        enc.word(en ? first | (first + 1) << 8 | (first + 2) << 16 | (first + 3) << 24 : 0);
    }

    // MRTZ first, colour targets in order, DONE and the valid mask on the last.
    bool exports(isa::Encoder& enc, const S::Module& ir, uint32_t first) override {
        uint32_t color[8], depth = S::kNoRel;
        for (auto& c : color) c = S::kNoRel;
        for (uint32_t o = 0; o < ir.outputs.size(); ++o) {
            const auto& io = ir.outputs[o];
            if (io.sem == S::Sem::kDepth) depth = first + 4 * o;
            else if (io.sem == S::Sem::kColor && io.index < 8) color[io.index] = first + 4 * o;
            else return (why = "pixel output semantic"), false;
        }
        if (ir.color0_all && color[0] != S::kNoRel)
            for (uint32_t t = 1; t < key.targets && t < 8; ++t) color[t] = color[0];
        uint32_t last = 9;
        for (uint32_t t = 0; t < 8; ++t)
            if (color[t] != S::kNoRel) last = t;
        if (depth != S::kNoRel) {
            out.z_format = 1; // SPI_SHADER_32_R
            out.db_control |= 1; // Z_EXPORT_ENABLE
            export4(enc, 8, depth, 1, last == 9);
        }
        for (uint32_t t = 0; t < 8; ++t) {
            if (color[t] == S::kNoRel) continue;
            if (key.alpha_to_one) enc.imm(color[t] + 3, 0x3f800000u);
            out.col_format |= 9u << (4 * t); // SPI_SHADER_32_ABGR
            out.mrt_mask |= static_cast<uint8_t>(1u << t);
            export4(enc, t, color[t], 15, t == last);
        }
        // Without outputs, end with an empty export: NULL on GFX10, MRT0 on GFX11.
        if (last == 9 && depth == S::kNoRel) export4(enc, enc.gfx11() ? 0 : 9, 0, 0, true);
        return enc.ok;
    }
};
} // namespace

bool compile_pixel(Isa target, const S::Module& ir, const PixelKey& key, PixelShader& out) {
    out = {};
    PixelIo io{key, out};
    if (!compile_fragment(target, ir, io, kLive, out.fs)) {
        const char* why = io.why ? io.why : out.fs.why;
        out = {};
        out.fs.why = why ? why : "pixel shader";
        return false;
    }
    if (out.fs.kills) out.db_control |= 1u << 6; // KILL_ENABLE
    return true;
}

bool compile_graphics(Isa target, bool flat, GraphicsShaders& out) {
    return compile(target, flat, false, out);
}

bool compile_sample_graphics(Isa target, GraphicsShaders& out) {
    return compile(target, false, true, out);
}

bool vertex_descriptor(Isa target, uint64_t mc, uint32_t vertex_count, uint32_t out[4]) {
    if (!vertex_count || vertex_count > UINT32_MAX / kVertexBytes || (mc & 3u) ||
        mc > (1ull << 48) - vertex_count * kVertexBytes) return false;
    out[0] = static_cast<uint32_t>(mc);
    out[1] = static_cast<uint32_t>(mc >> 32);
    out[2] = vertex_count * kVertexBytes;
    out[3] = raw_buffer_control(target);
    return true;
}

uint32_t sample_pitch(uint32_t width) {
    // GFX10 SW_LINEAR, one mip level. The natural pitch is 256 B aligned.
    return width && width <= 16384 ? (width * 4u + 255u) & ~255u : 0;
}

bool sample_supported(Isa target, const gpu::pipe::TexBinding& binding) {
    const auto& t = binding.tex;
    const auto& s = binding.samp;
    if (target > Isa::kGfx11 || t.target != abi::PipeTexTarget::k2D ||
        (t.fmt != abi::PipeFmt::kR8G8B8A8Unorm && t.fmt != abi::PipeFmt::kB8G8R8A8Unorm) ||
        t.samples != 1 || t.depth != 1 || t.layers > 1 || t.first_layer || t.base_level || !t.levels ||
        (t.levels > 1 && t.max_level && s.mip != abi::PipeMipFilter::kNone) ||
        t.driver_layout || t.driver_zs || t.tiling || t.stencil || !sample_pitch(t.width) ||
        !t.height || t.height > 16384) return false;
    // LZ does not use derivatives. It is sufficient exactly when both filters
    // agree and only the base level can be sampled.
    if (s.compare != abi::kPipeNone || s.unnormalized || s.max_aniso > 1 || s.min != s.mag ||
        s.mag > abi::PipeFilter::kLinear || clamp_code(s.wrap[0]) > 3 || clamp_code(s.wrap[1]) > 3) return false;
    for (auto c : t.swizzle)
        if (c > abi::kPipeSwz1) return false;
    const uint64_t row = uint64_t{t.width} * 4;
    const uint64_t pitch = t.pitch ? t.pitch : row;
    return pitch >= row && pitch * (t.height - 1) + row <= t.mem.size;
}

bool sample_descriptor(Isa target, uint64_t mc, const gpu::pipe::TexBinding& binding, uint32_t out[12]) {
    const auto& t = binding.tex;
    const auto& s = binding.samp;
    if (!sample_supported(target, binding) || (mc & 255u) ||
        mc > (1ull << 48) - uint64_t{sample_pitch(t.width)} * t.height) return false;
    // RDNA 2 ISA tables 45 and 46. Compose the view swizzle with the
    // physical byte ordering before selecting channels in the texture unit.
    const bool bgra = t.fmt == abi::PipeFmt::kB8G8R8A8Unorm;
    uint32_t select = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        uint32_t c = t.swizzle[i];
        if (bgra && (c == abi::kPipeSwzR || c == abi::kPipeSwzB)) c ^= 2;
        select |= (c < 4 ? c + 4 : c - 4) << (i * 3);
    }
    const uint32_t w = t.width - 1, h = t.height - 1;
    out[0] = static_cast<uint32_t>(mc >> 8);
    out[1] = static_cast<uint32_t>(mc >> 40) | (img_format(target, *format_info(t.fmt)) << 20) | (w << 30);
    out[2] = (w >> 2) | (h << 14) | (target == Isa::kGfx11 ? 0 : 1u << 31); // RESOURCE_LEVEL until GFX11
    out[3] = select | (9u << 28); // SW_LINEAR, SQ_RSRC_IMG_2D
    out[4] = 0; // use the natural aligned pitch on both GFX10.1 and GFX10.3
    out[5] = 4u << 20; // PERF_MOD
    out[6] = out[7] = 0; // no metadata
    const bool point = s.mag == abi::PipeFilter::kNearest;
    out[8] = clamp_code(s.wrap[0]) | clamp_code(s.wrap[1]) << 3 | (point ? 1u << 27 : 0); // TRUNC_COORD
    out[9] = 0; // LOD clamped to zero
    out[10] = point ? 0 : (1u << 20) | (1u << 22); // bilinear min and mag
    out[11] = 0;
    return true;
}

void emit_sample_2d_lz(isa::Encoder& enc, uint32_t dst, uint32_t coords, uint32_t image, uint32_t sampler) {
    if (dst > 252 || coords > 254 || image > 96 || sampler > 100 || ((image | sampler) & 3u)) {
        enc.ok = false;
        return;
    }
    // IMAGE_SAMPLE_LZ, DMASK=RGBA, DIM=2D, device scope (GLC, plus DLC on
    // GFX10). The lookup uses explicit LOD zero, so a PS needs no helper
    // lanes for derivatives.
    if (enc.gfx11()) {
        enc.word(0xf07c4f04u);
        enc.word(coords | dst << 8 | (image >> 2) << 16 | (sampler >> 2) << 26);
    } else {
        enc.word(0xf09c2f88u);
        enc.word(coords | dst << 8 | (image >> 2) << 16 | (sampler >> 2) << 21);
    }
    enc.wait_vm();
}

} // namespace fb::rdna
