// Adreno 7xx: render passes and texture state of gpu-srv draws
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/border.h"
#include "drivers/qcom-adreno/desc.h"
#include "drivers/qcom-adreno/fmt.h"
#include "drivers/qcom-adreno/hooks.h"
#include "drivers/qcom-adreno/tex.h"

namespace fb::adreno {

namespace {

using P = abi::PipeFmt;

uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1; }

desc::Sampler sampler_of(const gpu::pipe::Sampler& s) {
    desc::Sampler d;
    d.min = s.min, d.mag = s.mag;
    d.mip = s.mip != abi::PipeMipFilter::kNone, d.mip_linear = s.mip == abi::PipeMipFilter::kLinear;
    for (uint32_t i = 0; i < 3; ++i) d.wrap[i] = s.wrap[i];
    d.lod_bias = s.lod_bias, d.min_lod = s.min_lod, d.max_lod = s.max_lod;
    d.compare = s.compare != abi::kPipeNone;
    if (d.compare) d.func = static_cast<abi::PipeCompare>(s.compare);
    d.max_aniso = s.max_aniso;
    d.seamless_cube = !s.cube_faces, d.unnormalized = s.unnormalized;
    return d;
}

// Image descriptor of a bound texture: driver layouts, buffer textures, single-level linear 2D textures
bool image_of(const gpu::pipe::Texture& t, uint32_t d[desc::kDwords]) {
    const uint64_t iova = mem::Space::iova(t.mem.vram);
    if (t.target == abi::PipeTexTarget::kBuffer) return desc::buffer(d, t.fmt, iova, uint32_t(t.mem.size));
    desc::View v;
    bool stencil_plane = false;
    if (!surf::view(t, v, stencil_plane)) return false;
    if (t.driver_layout) {
        surf::Planes p;
        if (!surf::planes(surf::shape(t), p)) return false;
        return desc::image(d, stencil_plane ? p.stencil : p.main, iova + (stencil_plane ? p.stencil_offset : 0), v);
    }
    const fmt::Info fi = fmt::info(t.fmt);
    if (t.levels != 1 || t.target != abi::PipeTexTarget::k2D || t.samples > 1 || !fi.cpp || stencil_plane) return false;
    layout::Desc ld;
    ld.width = t.width, ld.height = t.height, ld.cpp = fi.cpp, ld.block_w = fi.block_w, ld.block_h = fi.block_h;
    ld.tile = layout::Tile::kLinear, ld.ubwc = false, ld.pitch = gpu::pipe::linear_pitch(t, 0);
    layout::Layout l;
    return layout::compute(ld, l) && desc::image(d, l, iova, v);
}

} // namespace

void Driver::end_pass() {
    if (!pass_open_) return;
    rt::end_sysmem(q_.cmd());
    pass_open_ = false;
}

bool Driver::begin_pass(const gpu::pipe::State& st, gfx::Targets& t) {
    // The targets: colour, depth (the Z32F plane of Z32F_S8) and the separate stencil plane or S8 surface
    Target tg[rt::kMaxColor + 2];
    rt::Framebuffer fb;
    PassKey key[rt::kMaxColor + 2];
    t = gfx::Targets{};
    uint32_t w = 0xffffffffu, h = 0xffffffffu;
    auto bind = [&](const gpu::pipe::Surface& s, bool plane, uint32_t i, rt::Surface& out) {
        if (!target_of(s, plane, tg[i])) return false;
        out = tg[i].rt;
        key[i] = {s.fmt, s.mem.vram, s.level, s.layer, s.layers};
        const layout::Layout& l = *out.layout;
        const uint32_t lw = minify(l.width, out.level), lh = minify(l.height, out.level);
        w = lw < w ? lw : w, h = lh < h ? lh : h;
        return true;
    };
    if (st.ncolor > rt::kMaxColor) return fail("render targets");
    for (uint32_t i = 0; i < st.ncolor; ++i) {
        if (!st.color[i].valid()) continue;
        if (!bind(st.color[i], false, i, fb.color[i])) return fail("colour target");
        t.color[i] = st.color[i].fmt;
    }
    const gpu::pipe::Surface& ss = gpu::pipe::stencil_target(st);
    if (st.zs.valid()) {
        if (!bind(st.zs, false, rt::kMaxColor, fb.zs)) return fail("depth target");
        t.depth = st.zs.fmt != P::kS8Uint;
        t.stencil = st.zs.fmt == P::kZ24UnormS8Uint || st.zs.fmt == P::kS8Uint;
    }
    if (ss.valid() && st.zs.fmt == P::kZ32FloatS8X24Uint) {
        if (!bind(ss, true, rt::kMaxColor + 1, fb.stencil)) return fail("stencil target");
        t.stencil = true;
    } else if (ss.valid() && &ss != &st.zs) {
        // A separate S8 surface: behind a Z32F depth buffer, or alone
        if (ss.fmt != P::kS8Uint || (st.zs.valid() && st.zs.fmt != P::kZ32Float)) return fail("stencil target");
        if (!bind(ss, false, rt::kMaxColor + 1, st.zs.valid() ? fb.stencil : fb.zs)) return fail("stencil target");
        t.stencil = true;
    }
    if (w == 0xffffffffu) return fail("draws without targets"); // the render area needs a target to size it
    fb.width = t.width = w, fb.height = t.height = h;
    fb.samples = t.samples = gpu::pipe::target_samples(st);

    bool same = pass_open_ && pass_samples_ == fb.samples;
    for (uint32_t i = 0; same && i < rt::kMaxColor + 2; ++i) same = pass_[i] == key[i];
    if (same) return true;
    end_pass();
    if (!rt::begin_sysmem(q_.words(), *chip_, fb)) return fail("render pass");
    for (uint32_t i = 0; i < rt::kMaxColor + 2; ++i) pass_[i] = key[i];
    pass_samples_ = fb.samples, pass_open_ = true;
    return true;
}

bool Driver::stage_textures(const gpu::pipe::State& st, uint32_t stage, uint32_t units, draw::Stage& out,
                            usr::Vec<uint8_t>& border) {
    out.textures = out.samplers = 0, out.ntex = out.nsamp = 0;
    if (!units) return true;
    if (stage >= gpu::pipe::kStages || units > gpu::pipe::kMaxUnits || units > tex::kMaxTextures)
        return fail("texture units");
    uint8_t *tcpu = nullptr, *scpu = nullptr;
    if (!q_.scratch(uint64_t(units) * desc::kDwords * 4, tex::kTextureAlign, out.textures, tcpu) ||
        !q_.scratch(uint64_t(units) * desc::kSamplerDwords * 4, tex::kSamplerAlign, out.samplers, scpu))
        return fail("no descriptor memory");
    for (uint32_t i = 0; i < units; ++i) {
        uint32_t d[desc::kDwords] = {}, sd[desc::kSamplerDwords] = {};
        const gpu::pipe::TexBinding& b = st.tex[stage][i];
        // Units the shader declares but the state leaves unbound read a null descriptor
        if (b.bound()) {
            if (!image_of(b.tex, d)) return fail("texture view");
            desc::Sampler s = sampler_of(b.samp);
            const size_t entry = border.size() / border::kEntryBytes;
            uint8_t e[border::kEntryBytes];
            const uint32_t* bc = reinterpret_cast<const uint32_t*>(b.samp.border);
            const P bf = b.tex.stencil ? P::kS8Uint : b.tex.fmt;
            if (!border::entry(e, bf, bc)) return fail("border colour");
            for (uint8_t x : e)
                if (!border.push(x)) return fail("no memory");
            s.border = uint32_t(entry);
            uint32_t saturate = 0;
            if (!desc::sampler(sd, s, &saturate)) return fail("sampler");
            if (saturate) return fail("GL_CLAMP wrap needs the shader to clamp coordinates");
        }
        __builtin_memcpy(tcpu + i * desc::kDwords * 4, d, sizeof d);
        __builtin_memcpy(scpu + i * desc::kSamplerDwords * 4, sd, sizeof sd);
    }
    out.ntex = out.nsamp = units;
    return true;
}

} // namespace fb::adreno
