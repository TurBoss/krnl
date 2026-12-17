// RDNA hardware graphics shader generation for transformed vertices
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-rdna/rdna_graphics_cg.h"
#include "drivers/amd-rdna/rdna_isa.h"

namespace fb::rdna {
namespace {
using namespace isa;

constexpr uint32_t kM0 = 124;
constexpr uint32_t kMrt0 = 0, kPos0 = 12, kParam0 = 32;
constexpr uint32_t kVertexBytes = 32;

struct GraphicsEncoder : Encoder {
    // Raw MUBUF loads with byte offsets. Bypass the per-CU and per-array
    // caches since the CPU can have uploaded new data since the previous draw.
    void fetch4(uint32_t dst, uint32_t byte_offset) {
        word(0xe038d000u | byte_offset); // BUFFER_LOAD_DWORDX4 OFFEN GLC DLC
        word(0x80000000u | dst << 8); // v0, s[0:3], SOFFSET = 0
    }

    // RDNA 2 ISA sections 10.4 and 13.9. Interpolation reads three plane
    // coefficients from the hardware parameter cache. P0 alone is the
    // provoking vertex's value when FLAT_SHADE is set for this attribute.
    void interpolate(uint32_t dst, uint32_t attr, uint32_t chan, bool flat) {
        const uint32_t ins = 0xc8000000u | dst << 18 | attr << 10 | chan << 8;
        if (flat) word(ins | 2u << 16 | 2u); // V_INTERP_MOV_F32 P0
        else {
            word(ins); // V_INTERP_P1_F32 v0
            word(ins | 1u << 16 | 1u); // V_INTERP_P2_F32 v1
        }
    }

    void vertex() {
        v2_imm(Shl, 0, 5, 0);
        fetch4(1, 0);
        fetch4(5, 16);
        word(0xbf8c3f70u); // S_WAITCNT VM_CNT(0)
        export4(kPos0, 1);
        export4(kParam0, 5);
        end();
    }

    void pixel(bool flat, bool sample) {
        smov(kM0, sample ? 12 : 0);
        for (uint32_t c = 0; c < (sample ? 2u : 4u); ++c) interpolate(2 + c, 0, c, flat);
        if (sample) emit_sample_2d_lz(*this, 2, 2, 0, 8);
        export4(kMrt0, 2);
        end();
    }
};
bool compile(Isa target, bool flat, bool sample, GraphicsShaders& out) {
    out = {};
    // GFX11 needs a primitive shader and a different parameter transport.
    if (target != Isa::kGfx101 && target != Isa::kGfx103) return false;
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
} // namespace

bool compile_graphics(Isa target, bool flat, GraphicsShaders& out) {
    return compile(target, flat, false, out);
}

bool compile_sample_graphics(Isa target, GraphicsShaders& out) {
    return compile(target, false, true, out);
}

bool vertex_descriptor(uint64_t mc, uint32_t vertex_count, uint32_t out[4]) {
    if (!vertex_count || vertex_count > UINT32_MAX / kVertexBytes || (mc & 3u) ||
        mc > (1ull << 48) - vertex_count * kVertexBytes) return false;
    out[0] = static_cast<uint32_t>(mc);
    out[1] = static_cast<uint32_t>(mc >> 32);
    out[2] = vertex_count * kVertexBytes;
    // XYZW, BUF_FMT_32_UINT, RESOURCE_LEVEL, OOB_SELECT_RAW.
    out[3] = kRawBufferControl;
    return true;
}

uint32_t sample_pitch(uint32_t width) {
    // GFX10 SW_LINEAR, one mip level. The natural pitch is 256 B aligned.
    return width && width <= 16384 ? (width * 4u + 255u) & ~255u : 0;
}

bool sample_supported(Isa target, const gpu::pipe::TexBinding& binding) {
    const auto& t = binding.tex;
    const auto& s = binding.samp;
    if ((target != Isa::kGfx101 && target != Isa::kGfx103) || t.target != abi::PipeTexTarget::k2D ||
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
    out[1] = static_cast<uint32_t>(mc >> 40) | (56u << 20) | (w << 30); // IMG_FMT_8_8_8_8_UNORM
    out[2] = (w >> 2) | (h << 14) | (1u << 31); // RESOURCE_LEVEL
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
    if ((enc.target != Isa::kGfx101 && enc.target != Isa::kGfx103) || dst > 252 || coords > 254 ||
        image > 96 || sampler > 100 || ((image | sampler) & 3u)) {
        enc.ok = false;
        return;
    }
    // IMAGE_SAMPLE_LZ, DMASK=RGBA, DIM=2D, GLC+DLC. The lookup uses
    // explicit LOD zero, so a PS needs no helper lanes for derivatives.
    enc.word(0xf09c2f88u);
    enc.word(coords | dst << 8 | (image >> 2) << 16 | (sampler >> 2) << 21);
    enc.word(0xbf8c3f70u); // S_WAITCNT VM_CNT(0)
}

} // namespace fb::rdna
