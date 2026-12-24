// Apple AGX (G13) descriptors and command words: textures, samplers, render targets, PPP, VDM and USC
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/desc.h"

namespace fb::apple_agx::desc {

namespace {

uint32_t f32_bits(float v) {
    uint32_t u;
    __builtin_memcpy(&u, &v, 4);
    return u;
}

bool pow2(uint32_t v) { return v && !(v & (v - 1)); }

uint32_t ilog2(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }

// Appends n zero bytes and returns a packer over them
Pack grow(gpu::Vec<uint8_t>& o, size_t n, bool& good) {
    const size_t at = o.size();
    if (!o.resize(at + n)) {
        good = false;
        return Pack(nullptr, 0); // every field is out of range and not written
    }
    return Pack(o.data() + at, n);
}

void pad8(gpu::Vec<uint8_t>& o, bool& good) {
    while (o.size() & 7)
        if (!o.push(0)) { good = false; return; }
}

} // namespace

Pack::Pack(uint8_t* out, size_t n) : p(out), bytes(n) {
    for (size_t i = 0; i < n; ++i) p[i] = 0;
}

void Pack::f(uint32_t start, uint32_t size, uint64_t v) {
    if (size < 64 && (v >> size)) ok = false;
    if (start + size > bytes * 8) { ok = false; return; }
    for (uint32_t i = 0; i < size; ++i)
        if (v >> i & 1) p[(start + i) >> 3] |= static_cast<uint8_t>(1u << ((start + i) & 7));
}

void Pack::minus1(uint32_t start, uint32_t size, uint32_t v) {
    if (!v) { ok = false; return; }
    f(start, size, v - 1u);
}

void Pack::shr(uint32_t start, uint32_t size, uint64_t v, uint32_t shift) {
    if (v & ((1ull << shift) - 1)) ok = false;
    f(start, size, v >> shift);
}

void Pack::groups(uint32_t start, uint32_t size, uint32_t v, uint32_t group) {
    uint32_t g = v ? (v + group - 1) / group : 1u; // zero is not representable (agx_pack_header.h:66)
    if (g == 1u << size) g = 0;
    f(start, size, g);
}

void Pack::log2(uint32_t start, uint32_t size, uint32_t v) {
    if (!pow2(v)) { ok = false; return; }
    f(start, size, ilog2(v));
}

void Pack::lod(uint32_t start, uint32_t size, float v) {
    float x = v * 64.0f; // agx_pack_header.h:44
    uint32_t fixed = !(x > 0.0f) ? 0u : x >= 896.0f ? 0x380u : static_cast<uint32_t>(x);
    f(start, size, fixed);
}

void Pack::f32(uint32_t start, float v) { f(start, 32, f32_bits(v)); }

namespace {

uint32_t samples_field(uint32_t s, Pack& k) {
    if (s != 1 && s != 2 && s != 4) k.ok = false;
    return s == 4 ? 1u : 0u;
}

} // namespace

bool pack_texture(const Texture& t, uint8_t out[kTextureBytes]) {
    Pack k(out, kTextureBytes);
    const bool linear = t.layout == Layout::kLinear;
    k.f(0, 4, static_cast<uint32_t>(t.dim));
    k.f(4, 2, static_cast<uint32_t>(t.layout));
    k.f(6, 7, t.channels);
    k.f(13, 3, static_cast<uint32_t>(t.type));
    for (uint32_t c = 0; c < 4; ++c) k.f(16 + 3 * c, 3, static_cast<uint32_t>(t.swz[c]));
    k.minus1(28, 14, t.width);
    k.minus1(42, 14, t.height);
    k.f(56, 4, t.first_level);
    k.f(60, 4, t.last_level);
    k.f(64, 1, samples_field(t.samples, k));
    k.shr(66, 36, t.address, 4);
    k.b(102, t.mipmapped);
    k.b(108, t.srgb);
    k.b(109, t.srgb_2ch);
    if (linear) {
        if (t.linear_stride < 16) k.ok = false;
        k.shr(110, 18, t.linear_stride - 16u, 4); // hk_image_view.c:356: stride minus 16
    } else {
        k.minus1(110, 14, t.depth);
        k.b(126, t.page_aligned_layers);
    }
    const bool compressed = t.accel_buffer != 0;
    const bool linear_array = linear && t.linear_layers > 0;
    if (compressed && linear) k.ok = false;
    if (compressed) {
        k.b(103, true);
        k.f(106, 2, 0); // compression mode: 0 as Mesa leaves it (UNVERIFIED)
        k.shr(128, 64, t.accel_buffer, 4);
    } else if (linear_array) {
        k.minus1(128, 11, t.linear_layers);
        if (t.linear_layer_stride < 128) k.ok = false;
        k.shr(139, 27, t.linear_layer_stride - 128u, 7); // hk_image_view.c:343: layer stride minus 128
    }
    k.b(127, compressed || linear_array);
    return k.ok;
}

bool pack_pbe(const Pbe& p, uint8_t out[kPbeBytes]) {
    Pack k(out, kPbeBytes);
    const bool linear = p.layout == Layout::kLinear;
    k.f(0, 4, static_cast<uint32_t>(p.dim));
    k.f(4, 2, static_cast<uint32_t>(p.layout));
    k.f(6, 7, p.channels);
    k.f(13, 3, static_cast<uint32_t>(p.type));
    for (uint32_t c = 0; c < 4; ++c) {
        if (static_cast<uint32_t>(p.swz[c]) > 3) k.ok = false;
        k.f(16 + 2 * c, 2, static_cast<uint32_t>(p.swz[c]) & 3u);
    }
    k.minus1(24, 14, p.width);
    k.minus1(38, 14, p.height);
    k.b(53, p.rotate90);
    k.b(54, p.flip_vertical);
    k.f(56, 1, samples_field(p.samples, k));
    k.b(58, p.mipmapped);
    k.shr(64, 36, p.buffer, 4);
    k.f(100, 4, p.level);
    if (linear) {
        if (p.linear_stride < 4 || p.levels != 1) k.ok = false;
        k.f(104, 21, p.linear_stride - 4u); // hk_image_view.c:473: stride minus 4
    } else {
        k.minus1(104, 4, p.levels);
        k.minus1(108, 14, p.layers);
        k.b(124, p.page_aligned_layers);
    }
    k.b(125, p.srgb);
    const bool compressed = p.accel_buffer != 0;
    const bool linear_array = linear && p.linear_layers > 0;
    if (compressed && linear) k.ok = false;
    if (compressed) {
        k.b(59, true);
        k.shr(128, 64, p.accel_buffer, 4);
    } else if (linear_array) {
        k.minus1(128, 11, p.linear_layers);
        if (p.linear_layer_stride < 128) k.ok = false;
        k.shr(139, 27, p.linear_layer_stride - 128u, 7);
    }
    k.b(127, compressed || linear_array);
    return k.ok;
}

bool pack_sampler(const Sampler& s, uint8_t out[kSamplerBytes]) {
    Pack k(out, kSamplerBytes);
    k.lod(0, 10, s.min_lod);
    k.lod(10, 10, s.max_lod);
    k.log2(20, 3, s.max_aniso);
    k.f(23, 2, static_cast<uint32_t>(s.mag));
    k.f(25, 2, static_cast<uint32_t>(s.min));
    k.f(27, 2, static_cast<uint32_t>(s.mip));
    for (uint32_t i = 0; i < 3; ++i) k.f(29 + 3 * i, 3, static_cast<uint32_t>(s.wrap[i]));
    k.b(38, s.pixel_coords);
    k.f(39, 3, static_cast<uint32_t>(s.compare_func));
    k.b(42, s.compare);
    k.f(55, 2, static_cast<uint32_t>(s.border));
    k.b(57, s.seamful_cube);
    return k.ok;
}

void pack_border(const uint32_t rgba[4], uint8_t out[kBorderBytes]) {
    Pack k(out, kBorderBytes);
    for (uint32_t c = 0; c < 4; ++c) k.f(32 * c, 32, rgba[c]);
}

bool pack_scissor(const Scissor& s, uint8_t out[kScissorBytes]) {
    Pack k(out, kScissorBytes);
    k.f(0, 16, s.max_x);
    k.f(16, 16, s.min_x);
    k.f(32, 16, s.max_y);
    k.f(48, 16, s.min_y);
    k.f32(64, s.min_z);
    k.f32(96, s.max_z);
    return k.ok;
}

void pack_depth_bias(float bias, float slope, float clamp, uint8_t out[kDepthBiasBytes]) {
    Pack k(out, kDepthBiasBytes);
    k.f32(0, bias);
    k.f32(32, slope);
    k.f32(64, clamp);
}

bool pack_cf_bindings(uint32_t slots, uint32_t cf_regs, const gpu::Vec<CfBinding>& b, gpu::Vec<uint8_t>& out) {
    bool good = true;
    Pack h = grow(out, 4, good);
    h.f(0, 8, slots);
    h.f(8, 8, cf_regs);
    good &= h.ok;
    for (size_t i = 0; i < b.size(); ++i) {
        Pack k = grow(out, 4, good);
        if (b[i].comps < 1 || b[i].comps > 4) k.ok = false;
        k.minus1(0, 2, b[i].comps);
        k.f(2, 3, static_cast<uint32_t>(b[i].shade));
        k.f(5, 3, static_cast<uint32_t>(b[i].source));
        k.f(8, 8, b[i].base_slot);
        k.f(16, 8, b[i].base_cf);
        good &= k.ok;
    }
    return good;
}

uint32_t counts_word(const Counts& c, Pack* err) {
    uint8_t w[4];
    Pack k(w, 4);
    k.groups(1, 3, c.uniforms, 64);
    k.groups(4, 5, c.textures, 8);
    k.f(9, 3, static_cast<uint32_t>(c.samplers));
    k.groups(12, 4, c.preshader, 16);
    k.f(16, 7, c.cf_bindings);
    if (c.background) {
        if (c.cf_bindings) k.ok = false;
        k.f(16, 16, 0xffff);
    }
    if (err && !k.ok) err->ok = false;
    return static_cast<uint32_t>(w[0]) | static_cast<uint32_t>(w[1]) << 8 | static_cast<uint32_t>(w[2]) << 16 |
           static_cast<uint32_t>(w[3]) << 24;
}

uint64_t zls_control(const ZlsControl& z) {
    uint8_t w[8] = {};
    Pack k(w, 8);
    k.f(1, 1, static_cast<uint32_t>(z.z_tiling));
    k.b(2, z.z_compress);
    k.f(3, 1, static_cast<uint32_t>(z.s_tiling));
    k.b(4, z.s_compress);
    k.f(5, 1, static_cast<uint32_t>(z.z_tiling));
    k.b(6, z.z_compress);
    k.f(7, 1, static_cast<uint32_t>(z.s_tiling));
    k.b(8, z.s_compress);
    k.b(14, z.s_load);
    k.b(15, z.z_load);
    k.b(18, z.s_store);
    k.b(19, z.z_store);
    k.f(25, 2, static_cast<uint32_t>(z.z_format));
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= uint64_t{w[i]} << (8 * i);
    return v;
}

uint32_t zls_pixels(uint32_t width, uint32_t height, Pack* err) {
    uint8_t w[4];
    Pack k(w, 4);
    k.minus1(0, 15, width);
    k.minus1(15, 15, height);
    if (err && !k.ok) err->ok = false;
    return static_cast<uint32_t>(w[0]) | static_cast<uint32_t>(w[1]) << 8 | static_cast<uint32_t>(w[2]) << 16 |
           static_cast<uint32_t>(w[3]) << 24;
}

namespace {

void face(Pack& k, const FragmentFace& f) {
    k.f(0, 8, f.stencil_ref);
    k.f(8, 8, f.line_width);
    k.f(18, 2, static_cast<uint32_t>(f.polygon));
    k.b(21, f.disable_depth_write);
    k.f(24, 3, static_cast<uint32_t>(f.depth_func));
}

void face2(Pack& k, const FragmentFace2& f) {
    k.b(21, f.disable_depth_write);
    k.f(22, 2, static_cast<uint32_t>(f.conservative));
    k.f(24, 3, static_cast<uint32_t>(f.depth_func));
    k.f(28, 4, static_cast<uint32_t>(f.object));
}

void stencil(Pack& k, const FragmentStencil& s) {
    k.f(0, 8, s.write_mask);
    k.f(8, 8, s.read_mask);
    k.f(16, 3, static_cast<uint32_t>(s.pass));
    k.f(19, 3, static_cast<uint32_t>(s.depth_fail));
    k.f(22, 3, static_cast<uint32_t>(s.fail));
    k.f(25, 3, static_cast<uint32_t>(s.compare));
}

} // namespace

bool pack_ppp(const Ppp& s, gpu::Vec<uint8_t>& out) {
    bool good = true;
    const size_t at = out.size();
    const size_t nvp = s.has_viewport ? s.viewports.size() : s.region_clips.size();
    if ((s.has_viewport || s.has_region_clip) && (nvp < 1 || nvp > 16)) return false;
    if (s.has_viewport && s.has_region_clip && s.region_clips.size() != nvp) return false;
    {
        Pack h = grow(out, 4, good);
        h.b(0, s.has_fragment_control);
        h.b(2, s.has_front_face);
        h.b(3, s.has_front_face2);
        h.b(4, s.has_front_stencil);
        h.b(5, s.has_back_face);
        h.b(6, s.has_back_face2);
        h.b(7, s.has_back_stencil);
        h.b(8, s.has_depth_bias_scissor);
        h.b(10, s.has_region_clip);
        h.b(11, s.has_viewport);
        if (nvp) h.minus1(12, 4, static_cast<uint32_t>(nvp));
        h.b(16, s.has_w_clamp);
        h.b(17, s.has_output_select);
        h.b(18, s.has_varying_counts32);
        h.b(19, s.has_varying_counts16);
        h.b(21, s.has_cull);
        h.b(22, s.has_cull2);
        h.b(23, s.has_fragment_shader);
        h.b(24, s.has_occlusion_query);
        h.b(27, s.has_output_size);
        good &= h.ok;
    }
    // Blocks in header bit order (agx_ppp.h:28-67)
    auto word = [&](auto&& fill) {
        Pack k = grow(out, 4, good);
        fill(k);
        good &= k.ok;
    };
    if (s.has_fragment_control)
        word([&](Pack& k) {
            const FragmentControl& c = s.fragment_control;
            k.b(9, true); // exact="true" (cmdbuf.xml:514)
            k.f(14, 2, static_cast<uint32_t>(c.visibility));
            k.b(16, c.scissor);
            k.b(17, c.depth_bias);
            k.b(18, c.stencil);
            k.b(19, c.two_sided_stencil);
            k.b(21, c.tag_write_disable);
            k.b(25, c.sample_mask_after_zs);
            k.b(26, c.disable_tri_merging);
            k.f(29, 3, static_cast<uint32_t>(c.pass));
        });
    if (s.has_front_face) word([&](Pack& k) { face(k, s.front_face); });
    if (s.has_front_face2) word([&](Pack& k) { face2(k, s.front_face2); });
    if (s.has_front_stencil) word([&](Pack& k) { stencil(k, s.front_stencil); });
    if (s.has_back_face) word([&](Pack& k) { face(k, s.back_face); });
    if (s.has_back_face2) word([&](Pack& k) { face2(k, s.back_face2); });
    if (s.has_back_stencil) word([&](Pack& k) { stencil(k, s.back_stencil); });
    if (s.has_depth_bias_scissor)
        word([&](Pack& k) {
            k.f(0, 16, s.scissor_index);
            k.f(16, 16, s.depth_bias_index);
        });
    if (s.has_region_clip)
        for (size_t i = 0; i < nvp; ++i) {
            const RegionClip& r = s.region_clips[i];
            Pack k = grow(out, 8, good);
            k.minus1(0, 9, r.max_x);
            k.f(16, 9, r.min_x);
            k.b(31, r.enable);
            k.minus1(32, 9, r.max_y);
            k.f(48, 9, r.min_y);
            good &= k.ok;
        }
    if (s.has_viewport) {
        word([](Pack&) {}); // viewport control, zero (cmdbuf.xml:455)
        for (size_t i = 0; i < nvp; ++i) {
            const Viewport& v = s.viewports[i];
            Pack k = grow(out, 24, good);
            k.f32(0, v.tx), k.f32(32, v.sx), k.f32(64, v.ty), k.f32(96, v.sy), k.f32(128, v.tz), k.f32(160, v.sz);
        }
    }
    if (s.has_w_clamp) word([&](Pack& k) { k.f32(0, s.w_clamp); });
    if (s.has_output_select)
        word([&](Pack& k) {
            const OutputSelect& o = s.output_select;
            k.f(0, 16, o.clip_planes);
            k.b(16, o.varyings);
            k.b(18, o.point_size);
            k.b(19, o.viewport_target);
            k.b(20, o.render_target);
            k.b(21, o.frag_coord_z);
            k.b(22, o.barycentrics);
        });
    auto counts = [&](const uint32_t v[3]) {
        word([&](Pack& k) {
            k.f(0, 8, v[0]);
            k.f(8, 8, v[1]);
            k.f(16, 8, v[2]);
        });
    };
    if (s.has_varying_counts32) counts(s.vary32);
    if (s.has_varying_counts16) counts(s.vary16);
    if (s.has_cull)
        word([&](Pack& k) {
            const Cull& c = s.cull;
            k.b(0, c.front);
            k.b(1, c.back);
            if (c.flat_vertex > 2) k.ok = false;
            k.f(7, 2, c.flat_vertex + 1u); // PPP Vertex enum: vertex n is n + 1 (cmdbuf.xml:539)
            k.b(10, c.depth_clip);
            k.b(11, c.depth_clamp);
            k.b(15, c.msaa);
            k.b(16, c.ccw);
            k.b(17, c.rast_discard);
        });
    if (s.has_cull2)
        word([&](Pack& k) {
            k.b(5, s.cull2.clamp_w);
            k.b(9, s.cull2.draw_clipped_edges);
            k.b(12, s.cull2.needs_prim_id);
            k.b(17, s.cull2.rast_discard);
        });
    if (s.has_fragment_shader) {
        Pack k = grow(out, 16, good);
        const uint32_t w0 = counts_word(s.fs.counts, &k);
        k.f(0, 32, w0);
        if (s.fs.pipeline >> 32 || s.fs.cf_bindings >> 32) k.ok = false;
        k.shr(32 + 6, 26, s.fs.pipeline, 6);
        k.shr(64 + 2, 30, s.fs.cf_bindings, 2);
        k.f(96, 4, s.fs.unknown3);
        good &= k.ok;
    }
    if (s.has_occlusion_query) word([&](Pack& k) { k.f(17, 15, s.occlusion_index); });
    if (s.has_output_size) word([&](Pack& k) { k.f(0, 32, s.output_size); });
    if (good && (out.size() - at) / 4 > 255) good = false; // PPP State size field (cmdbuf.xml:725)
    return good && !out.failed();
}

bool vdm_ppp_update(uint64_t va, uint32_t bytes, gpu::Vec<uint8_t>& out) {
    bool good = true;
    Pack k = grow(out, 8, good);
    if ((bytes & 3) || (va & 3) || va >> 40) k.ok = false;
    k.f(0, 8, va >> 32);
    k.f(8, 8, bytes / 4);
    k.f(29, 3, 0); // PPP State Update
    k.f(32, 32, va & 0xffffffffu);
    return good && k.ok;
}

bool vdm_state(const VdmState& s, gpu::Vec<uint8_t>& out) {
    bool good = true;
    {
        Pack h = grow(out, 4, good);
        h.b(0, s.has_restart);
        h.b(1, s.has_vs);
        h.b(2, s.has_vs);
        h.b(3, s.has_outputs);
        h.b(5, s.has_vertex_unknown);
        h.f(29, 3, 2); // VDM State Update
        good &= h.ok;
    }
    if (s.has_restart) {
        Pack k = grow(out, 4, good);
        k.f(0, 32, s.restart_index);
    }
    if (s.has_vs) {
        Pack k = grow(out, 8, good);
        Counts c = s.vs_counts;
        c.cf_bindings = 0;
        k.f(0, 32, counts_word(c, &k));
        if (s.vs_pipeline >> 32) k.ok = false;
        k.shr(32 + 6, 26, s.vs_pipeline, 6);
        good &= k.ok;
    }
    if (s.has_outputs) {
        Pack k = grow(out, 4, good);
        k.f(0, 8, s.outputs1);
        k.f(8, 8, s.outputs2);
        good &= k.ok;
    }
    if (s.has_vertex_unknown) {
        Pack k = grow(out, 4, good);
        if (s.flat_vertex > 2) k.ok = false;
        k.f(0, 2, s.flat_vertex);
        k.b(6, s.gen_prim_id);
        good &= k.ok;
    }
    pad8(out, good); // agx_state.c:3502
    return good && !out.failed();
}

bool vdm_draw(const Draw& d, gpu::Vec<uint8_t>& out) {
    bool good = true;
    const bool indirect = d.indirect != 0;
    {
        Pack h = grow(out, 4, good);
        h.f(8, 8, static_cast<uint32_t>(d.prim));
        if (d.indexed) {
            if (d.index_buffer >> 40) h.ok = false;
            h.f(0, 8, d.index_buffer >> 32);
            h.b(16, d.restart);
            h.f(17, 3, static_cast<uint32_t>(d.index_size));
            h.b(20, true);
            h.b(21, true);
        }
        h.b(22, !indirect);
        h.b(23, !indirect);
        h.b(24, !indirect);
        h.b(26, indirect);
        h.f(29, 3, 3); // Index List
        good &= h.ok;
    }
    // Word order of libagx_dgc.h:299-328
    if (d.indexed) {
        Pack k = grow(out, 4, good);
        k.f(0, 32, d.index_buffer & 0xffffffffu);
    }
    if (indirect) {
        Pack k = grow(out, 8, good);
        if (d.indirect >> 40) k.ok = false;
        k.f(0, 8, d.indirect >> 32);
        k.f(32, 32, d.indirect & 0xffffffffu);
        good &= k.ok;
    } else {
        Pack k = grow(out, 12, good);
        if (!d.instances) k.ok = false; // must be nonzero (cmdbuf.xml:868)
        k.f(0, 32, d.count);
        k.f(32, 32, d.instances);
        k.f(64, 32, d.start);
        good &= k.ok;
    }
    if (d.indexed) {
        Pack k = grow(out, 4, good);
        k.shr(0, 32, (d.index_buffer_bytes + 3u) & ~3u, 2);
        good &= k.ok;
    }
    return good && !out.failed();
}

bool vdm_barrier(bool usc_cache_inval, gpu::Vec<uint8_t>& out) {
    bool good = true;
    Pack k = grow(out, 4, good);
    k.b(3, usc_cache_inval);
    k.f(29, 3, 1); // Barrier
    return good;
}

bool vdm_stream_link(uint64_t target, bool with_return, gpu::Vec<uint8_t>& out) {
    bool good = true;
    Pack k = grow(out, 8, good);
    if (target >> 40) k.ok = false;
    k.f(0, 8, target >> 32);
    k.b(28, with_return);
    k.f(29, 3, 4); // Stream Link
    k.f(32, 32, target & 0xffffffffu);
    return good && k.ok;
}

bool vdm_terminate(gpu::Vec<uint8_t>& out) {
    bool good = true;
    Pack k = grow(out, 32, good); // 32 bytes (cmdbuf.xml:1007)
    k.f(29, 3, 6);
    return good;
}

Pack Usc::put(size_t n) { return grow(o, n, good); }

void Usc::uniform(uint32_t start_half, uint32_t halves, uint64_t buffer) {
    Pack k = put(8);
    if (!halves || halves > 64 || start_half + halves > 512) k.ok = false;
    k.f(0, 8, start_half & 0x100 ? 0x3d : 0x1d); // Uniform high for halves 256..511 (libagx_dgc.h:585)
    k.f(8, 8, start_half & 0xff);
    k.groups(20, 6, halves, 1);
    k.shr(26, 38, buffer, 2);
    good &= k.ok;
}

void Usc::texture(uint32_t start, uint32_t count, uint64_t buffer) {
    Pack k = put(8);
    k.f(0, 8, 0xdd);
    k.f(8, 8, start);
    k.f(20, 7, count);
    k.shr(27, 36, buffer, 3);
    good &= k.ok;
}

void Usc::sampler(uint32_t start, uint32_t count, uint64_t buffer) {
    Pack k = put(8);
    k.f(0, 8, 0x9d);
    k.f(8, 8, start);
    k.f(20, 7, count);
    k.shr(27, 36, buffer, 3);
    good &= k.ok;
}

void Usc::shared(const Shared& s) {
    Pack k = put(4);
    k.f(0, 8, 0x4d);
    k.b(8, s.used);
    k.f(10, 6, static_cast<uint32_t>(s.layout));
    k.log2(16, 2, s.samples);
    k.f(20, 4, s.sample_stride8);
    k.groups(24, 8, s.bytes_per_group, 256);
    good &= k.ok;
}

void Usc::shader(uint64_t code, bool loads_varyings, UscStage stage) {
    Pack k = put(6);
    k.f(0, 8, 0x0d);
    k.b(8, loads_varyings);
    k.f(10, 6, static_cast<uint32_t>(stage));
    k.f(16, 32, code);
    good &= k.ok;
}

void Usc::registers(uint32_t gprs, bool fragment, bool linked, uint32_t spill_dwords) {
    Pack k = put(4);
    k.f(0, 8, 0x8d);
    k.groups(8, 5, gprs, 8); // 16-bit registers (agx_compile.h:149)
    k.b(13, fragment);
    // agx_linker.c:195, agx_scratch.c:57-70: 1 + log2 of the 8-dword units rounded up, at most 15
    if (spill_dwords) {
        uint32_t units = (spill_dwords + 7) / 8, log = 0;
        while ((1u << log) < units) ++log;
        k.f(18, 4, 1 + log < 15 ? 1 + log : 15);
    }
    k.f(24, 8, linked ? 1u : 0u); // agx_linker.c:196; background and end-of-tile programs 0 (agx_bg_eot.c:278)
    good &= k.ok;
}

void Usc::no_preshader() {
    Pack k = put(2);
    k.f(0, 8, 0x88);
}

void Usc::fragment_props(const FragmentProps& p) {
    Pack k = put(4);
    k.f(0, 8, 0x58);
    k.b(8, p.early_z);
    k.b(9, true); // unk 2, 3 and 4 as agx_linker.c:202-204
    k.b(10, p.discard1);
    k.b(11, p.discard2);
    k.f(12, 4, 0xf);
    k.f(16, 8, 0x2);
    good &= k.ok;
}

uint32_t pack_cdm_launch(const CdmLaunch& l, uint8_t out[kCdmLaunchBytes]) {
    Pack k(out, kCdmLaunchBytes);
    Counts c = l.counts;
    c.cf_bindings = 0, c.background = false;
    k.f(0, 32, counts_word(c, &k));
    k.f(27, 2, l.indirect ? 1u : 0u);
    if (l.pipeline >> 32 || l.pipeline & 63) k.ok = false;
    k.shr(32 + 6, 26, l.pipeline, 6);
    if (l.indirect) {
        if (l.indirect >> 40 || l.indirect & 3) k.ok = false;
        k.f(64, 8, l.indirect >> 32);
        k.f(96, 32, l.indirect & 0xfffffffcu);
    } else {
        for (uint32_t i = 0; i < 3; ++i) k.f(64 + 32 * i, 32, l.global[i]);
    }
    const uint32_t lo = l.indirect ? 128 : 160;
    for (uint32_t i = 0; i < 3; ++i) k.f(lo + 32 * i, 32, l.local[i]);
    return k.ok ? (lo + 96) / 8 : 0u;
}

void pack_cdm_barrier(uint32_t bits, uint8_t out[kCdmBarrierBytes]) {
    Pack k(out, kCdmBarrierBytes);
    k.f(0, 29, bits);
    k.f(29, 3, 3);
}

void pack_cdm_terminate(uint8_t out[kCdmEndBytes]) {
    Pack k(out, kCdmEndBytes);
    k.f(29, 3, 2);
}

bool pack_cdm_link(uint64_t target, uint8_t out[kCdmEndBytes]) {
    Pack k(out, kCdmEndBytes);
    k.f(0, 8, target >> 32);
    k.f(29, 3, 1);
    k.f(32, 32, target & 0xffffffffu);
    return !(target >> 40) && k.ok;
}

} // namespace fb::apple_agx::desc
