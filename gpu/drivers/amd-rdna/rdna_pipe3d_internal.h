// pipe_draw backend internal shared declarations between rdna_pipe3d.cc and rdna_pipe3d_draw.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/amd-rdna/rdna_device.h"
#include "drivers/amd-rdna/rdna_depth.h"
#include "drivers/amd-rdna/rdna_format.h"
#include "drivers/amd-rdna/rdna_vertex.h"
#include "core/mem.h"
#include "core/shader/linear_image.h"

namespace fb::rdna::pipe3d {

namespace P = gpu::pipe;
namespace S = gpu::shader;
using F = abi::PipeFmt;

struct PsVariant {
    PixelKey key;
    S::LinearImages imgs;
    PixelShader ps;
    uint64_t mc = 0;
    uint32_t gen = 0;
};

struct VsVariant {
    gpu::Vec<uint32_t> key;
    S::LinearImages imgs;
    VertexShader vs;
    uint64_t mc = 0;
    uint32_t gen = 0;
};

struct Program : ShaderBase {
    const S::Module* ir = nullptr;
    gpu::Vec<PsVariant*> ps;
    gpu::Vec<VsVariant*> vs;
    gpu::Vec<uint32_t> scratch_key; // reuse on hits, transfer to the variant on a miss
    Program() { graphics = true; }
    ~Program() {
        for (auto* v : ps) gpu::destroy(v);
        for (auto* v : vs) gpu::destroy(v);
    }
};

inline Program* prog(P::Shader* sh) { return reinterpret_cast<Program*>(sh); }


// Per-draw descriptors and staged data, bump-allocated in d.render after the
// resident depth tiles; waits idle on wrap so async draws never alias.
struct Frame {
    Device& d;
    uint64_t border_mc = 0;
    uint8_t* borders = nullptr;
    uint32_t floor = 0;
    uint32_t& used;
    Frame(Device& dev, uint32_t base = 0) : d(dev), floor(base), used(dev.frame_used) {
        if (used < floor) used = floor;
    }
    uint8_t* alloc(uint64_t size, uint64_t& mc, uint32_t align = 256) {
        if (!size) return nullptr;
        uint32_t pos = (used + align - 1) & ~(align - 1);
        if (pos >= d.render_bytes || size > d.render_bytes - pos) {
            if (!gfx_ring_wait_idle(d, d.gfx)) return nullptr;
            used = floor;
            pos = (used + align - 1) & ~(align - 1);
            if (pos >= d.render_bytes || size > d.render_bytes - pos) return nullptr;
        }
        mc = d.mc + d.render + pos;
        used = pos + static_cast<uint32_t>(size);
        return reinterpret_cast<uint8_t*>(d.vram + d.render + pos);
    }
};

// GPU address of a hardware-mode VRAM offset
inline uint64_t vram_mc(const Device& d, uint64_t off) {
    return d.buffer_address(off);
}

inline bool in_vram(const Device& d, const P::Mem& m) {
    return m.size && d.gpu_range(m.vram, m.size);
}

inline P::Surface host_surface(const Device& d, P::Surface s) {
    s.mem.vram = host_address(d, s.mem.vram);
    return s;
}

inline bool target_format(F fmt, const FormatInfo*& f) {
    f = format_info(fmt);
    return f && f->cb;
}


struct PassthroughVs {
    Isa isa = Isa::kGfx103;
    bool built = false;
    VertexShader vs;
    uint64_t mc = 0;
    uint32_t gen = 0;
};

inline bool ms_surf_ok(const Device& d, const P::Surface& s, uint32_t samples, MsLayout& ml, bool layered = false) {
    const bool layers_ok = layered ? (s.layers >= 1 && s.layer + s.layers <= s.depth) : (s.layers == 1 && s.layer < s.depth);
    return s.samples == samples && !s.pitch && s.tex_width == s.width && s.tex_height == s.height && s.level == 0 &&
           layers_ok && in_vram(d, s.mem) &&
           ms_layout(s.fmt, samples, s.tex_width, s.tex_height, s.depth, ml) && ml.bytes <= s.mem.size;
}

struct TessEntry {
    const S::Module *vs_ir = nullptr, *tcs_ir = nullptr, *tes_ir = nullptr;
    gpu::Vec<uint32_t> vs_key;
    uint32_t patch_vertices = 0;
    TessLayout tl{};
    TessShader lshs{};
    VertexShader tes{};
    uint64_t hs_mc = 0, tes_mc = 0;
    uint32_t hs_gen = 0, tes_gen = 0;
};

struct GsEntry {
    const S::Module *vs_ir = nullptr, *tcs_ir = nullptr, *tes_ir = nullptr, *gs_ir = nullptr;
    gpu::Vec<uint32_t> vs_key;
    uint32_t patch_vertices = 0;
    bool has_tess = false;
    TessLayout tl{};
    TessShader lshs{};
    GsLayout gl{};
    GsShader esgs{};
    VertexShader copy_vs{};
    uint64_t hs_mc = 0, esgs_mc = 0, copy_mc = 0;
    uint32_t hs_gen = 0, esgs_gen = 0, copy_gen = 0;
};

inline void raw_descriptor(Isa isa, uint8_t* dst, uint64_t mc, uint64_t bytes) {
    raw_buffer(isa, dst, mc, bytes > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(bytes));
}

constexpr uint32_t stencil_bytes_1x(uint32_t w, uint32_t h) {
    return ((w + 255u) >> 8) * ((h + 255u) >> 8) * 65536u;
}

// Shader/pipeline variant compilation & code upload (defined in rdna_pipe3d.cc)
const PsVariant* pixel_variant(Device& d, Program& p, const PixelKey& key, const S::LinearImages& imgs, const char*& why);
const VsVariant* vertex_variant(Device& d, Program& p, const P::State& st, const PixelShader& ps,
                                const S::LinearImages& imgs, const char*& why);
bool upload(Device& d, const gpu::Vec<uint32_t>& code, uint64_t& mc, uint32_t& gen);
PassthroughVs* passthrough_vs(Device& d, uint32_t nparams, const char*& why);
TessEntry* tess_variant(Device& d, const P::State& st, const PixelShader& ps, const char*& why);
GsEntry* gs_variant(Device& d, const P::State& st, const PixelShader& ps, const char*& why);

// Draw planning, execution & depth/stencil acquisition (defined in rdna_pipe3d_draw.cc)
uint32_t depth_reserve(const Device& d);
bool bind_ms_zs(Device& d, const P::State& st, DrawState& s, uint32_t layer, bool stencil);
bool acquire_planes(Device& d, const P::Surface& z, const P::Surface& sten, uint32_t layer, bool stencil, bool replace_stencil = false);
bool acquire_linear_zs(Device& d, const P::State& st, uint32_t layer, bool stencil, bool replace_stencil = false);
void overlap_resolve(Device& d, uint64_t off, uint64_t size);
bool supported(FbDev* self, const P::State& st, const P::Draw& draw);
bool draw(FbDev* self, P::State& st, const P::Draw& draw);

} // namespace fb::rdna::pipe3d
