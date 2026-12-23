// Recorded fragment shaders with textures, storage buffers or constant buffers besides the default (PH_IR_DUMP records) on the GFX8 emulator against the
// IR interpreter with gpu::sw's sampling and storage: the driver's texture table (T#, S#, the storage buffer V#s) for
// one-level linear textures with point sampling, a quad per wave so that atomics run in the interpreter's order;
// compared are the colour of every pixel and the storage buffers after the draw
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/util/sw_mem.h"
#include "core/util/sw_tex.h"
#include "gcn_ird_geo.h"
#include <random>

namespace fsres {

namespace S = gpu::shader;
namespace I = gpu::shader::interp;

// Hardware texel formats (IMG_DATA_FORMAT, components from the least significant bits, names from the most) and
// IMG_NUM_FORMAT, unpacked to float bits or integers as the texture unit returns them
inline float srgb_dec(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
inline bool tex_fmt(uint32_t df, uint32_t nf, bool store, uint8_t* p, uint32_t c[4]) {
    if (store) return false;
    struct W { uint8_t n, b[4]; };
    static const W kW[64] = {{0, {}}, {1, {8}}, {1, {16}}, {2, {8, 8}}, {1, {32}}, {2, {16, 16}}, {3, {11, 11, 10}},
                             {3, {10, 11, 11}}, {4, {2, 10, 10, 10}}, {4, {10, 10, 10, 2}}, {4, {8, 8, 8, 8}},
                             {2, {32, 32}}, {4, {16, 16, 16, 16}}, {3, {32, 32, 32}}, {4, {32, 32, 32, 32}}, {0, {}},
                             {3, {5, 6, 5}}, {4, {5, 5, 5, 1}}, {4, {1, 5, 5, 5}}, {4, {4, 4, 4, 4}}, {2, {24, 8}},
                             {2, {8, 24}}, {2, {32, 32}}};
    if (df == 34) { // 5_9_9_9: shared exponent
        uint32_t v;
        std::memcpy(&v, p, 4);
        float o[3];
        gpu::sw::unpack_rgb9e5(v, o);
        for (int k = 0; k < 3; ++k) c[k] = GcnEmu::u(o[k]);
        c[3] = GcnEmu::u(1.0f);
        return nf == 7;
    }
    if (df >= 64 || !kW[df].n) return false;
    const W& w = kW[df];
    const bool ints = nf == 4 || nf == 5;
    c[0] = c[1] = c[2] = 0, c[3] = ints ? 1u : GcnEmu::u(1.0f);
    uint32_t bit = 0;
    for (uint32_t k = 0; k < w.n; ++k) {
        const uint32_t n = w.b[k];
        uint64_t raw = 0;
        if (df == 22 && k == 1) bit = 32; // X24_8_32: 8 bits in the second dword
        for (uint32_t i = 0; i < n; ++i) raw |= uint64_t{p[(bit + i) / 8] >> ((bit + i) % 8) & 1u} << i;
        bit += n;
        const uint64_t mx = (n >= 64 ? ~0ull : (1ull << n) - 1);
        const int64_t sraw = static_cast<int64_t>(raw << (64 - n)) >> (64 - n);
        switch (nf) {
            case 0: c[k] = GcnEmu::u(n == 32 ? float(double(raw) / double(mx)) : float(raw) / float(mx)); break;
            case 9: c[k] = GcnEmu::u(k < 3 ? srgb_dec(float(raw) / float(mx)) : float(raw) / float(mx)); break;
            case 1: {
                const float v = float(sraw) / float(mx >> 1);
                c[k] = GcnEmu::u(v < -1.0f ? -1.0f : v);
                break;
            }
            case 2: c[k] = GcnEmu::u(float(raw)); break;
            case 3: c[k] = GcnEmu::u(float(sraw)); break;
            case 4: c[k] = static_cast<uint32_t>(raw); break;
            case 5: c[k] = static_cast<uint32_t>(static_cast<int32_t>(sraw)); break;
            case 7:
                if (n == 32) c[k] = static_cast<uint32_t>(raw);
                else if (n == 16) c[k] = GcnEmu::u(gpu::sw::h2f(static_cast<uint16_t>(raw)));
                else if (n == 11) c[k] = GcnEmu::u(gpu::sw::uf2f<6>(static_cast<uint32_t>(raw)));
                else if (n == 10) c[k] = GcnEmu::u(gpu::sw::uf2f<5>(static_cast<uint32_t>(raw)));
                else return false;
                break;
            default: return false;
        }
    }
    return true;
}

// Packs components (floats, or integers for integer formats) as format f; false: not a format the test writes
template <P::PipeFmt F> inline void pack_one(const uint32_t c[4], const float fv[4], uint8_t* p) {
    if constexpr (gpu::sw::px_int<F>()) gpu::sw::Px<F>::pack_i(c, p);
    else gpu::sw::Px<F>::pack(fv, p);
}
inline bool pack_px(P::PipeFmt f, const uint32_t c[4], uint8_t* p) {
    float fv[4];
    for (int k = 0; k < 4; ++k) fv[k] = GcnEmu::f(c[k]);
    switch (f) {
#define FSRES_PX(F)                                                                                                    \
    case P::PipeFmt::F: pack_one<P::PipeFmt::F>(c, fv, p); return true;
        SW_COLOR_FORMATS(FSRES_PX)
#undef FSRES_PX
        case P::PipeFmt::kZ16Unorm: gpu::sw::st16(p, static_cast<uint16_t>(gpu::sw::unorm(fv[0], 65535u))); return true;
        case P::PipeFmt::kZ32Float: gpu::sw::stf(p, fv[0]); return true;
        case P::PipeFmt::kZ24UnormS8Uint: gpu::sw::st32(p, gpu::sw::unorm24(fv[0]) | (c[1] & 0xFFu) << 24); return true;
        default: return false;
    }
}

// Components of texel (x, y, slice z) of level lv: distinct floats per level (0.2 apart) and position, or small
// integers; the reference and the GPU copy get the same
inline void texel(P::PipeFmt f, uint32_t lv, uint32_t x, uint32_t y, uint32_t z, uint32_t c[4]) {
    const P::FmtInfo& fi = P::fmt_info(f);
    for (uint32_t k = 0; k < 4; ++k) {
        uint32_t h = (x * 73856093u) ^ (y * 19349663u) ^ (z * 83492791u) ^ (k * 2654435761u) ^ (lv * 40503u);
        h ^= h >> 13, h *= 0x5bd1e995u, h ^= h >> 15;
        if (fi.kind == P::kUint || fi.kind == P::kSint) c[k] = lv * 16u + (h & 15u);
        else c[k] = GcnEmu::u(0.2f * float(lv % 5u) + float(h % 39u) / 256.0f);
    }
}

// The GPU textures of the record being run, for fs_tex_addr
inline const std::vector<P::Texture>* g_fs_tex = nullptr;
// The emulator's chain addressing (GcnEmu::tex_addr): the level layout of the driver's chain whose start the T# base
// is (the layouts are checked against addrlib elsewhere), after checking the T#'s level 0 PITCH and TILING_INDEX
// against it; linear single-level textures by the T# PITCH
inline bool fs_tex_addr(const uint32_t* t, uint32_t el, uint32_t level, uint32_t x, uint32_t y, uint32_t z, uint64_t& off) {
    using namespace fb::gcn;
    const uint64_t base = (t[0] | uint64_t{t[1] & 0xFFu} << 32) << 8;
    const uint32_t pitch = (t[4] >> 13 & 0x3FFF) + 1, tile = t[3] >> 20 & 0x1F, type = t[3] >> 28;
    for (const P::Texture& tx : *g_fs_tex) {
        const uint64_t mc = g_d->vram_mc_base + tx.mem.vram;
        if (base < mc || base >= mc + tx.mem.size) continue;
        if (!tx.driver_layout) {
            if (level || base != mc || (tile != kGcnTileLinearGeneral && tile != kGcnTileLinearAligned)) return false;
            const uint32_t rows = type == 8 || type == 12 ? 1u : (t[2] >> 14 & 0x3FFF) + 1;
            off = ((uint64_t{z} * rows + y) * pitch + x) * el;
            return true;
        }
        GcnTexLevel l0, l;
        GcnMacroLayout ml;
        if (!col_chain_level(g_d, tx, 0, 0, l0, &ml) || !col_chain_level(g_d, tx, level, 0, l, &ml)) return false;
        if (mc + l0.off != base || pitch != l0.pitch_px * tex_blk(tx.fmt) || tile != l0.tile_index) return false;
        const uint64_t lo = l.off - l0.off;
        if (l.macro) off = lo + gcn_tile2d_off(ml, x, y, z, l.pitch_px, l.height, el);
        else if (l.tile_index == kGcnTile1dThin) off = lo + z * l.slice_bytes + gcn_tile1d_off(x, y, l.pitch_px, el);
        else off = lo + z * l.slice_bytes + (uint64_t{y} * l.pitch_px + x) * el;
        return true;
    }
    return false;
}

// Runs record r; why: the mismatch or why it did not run (skipped)
inline bool run(const irdgeo::Rec& r, uint32_t seed, std::string& why, bool& skipped, uint32_t& checked) {
    using namespace fb::gcn;
    const S::Module& m = r.m;
    skipped = false;
    auto skip = [&](const char* w) { return why = w, skipped = true, false; };
    auto bad = [&](const std::string& w) { return why = w, false; };
    if (!m.images.empty()) return skip("images");
    // textures: the recorded ones (target, format, size, levels, swizzle, sampler), sized down to at most kTexBytes,
    // else one-level linear ones of the sampler's target and return type, 64 texels wide; the GPU's copy through
    // pipe_tex_write_hook in the driver's layout where recorded so (native tiling), the reference's linear
    constexpr uint64_t kTexBytes = 1u << 20;
    P::State st;
    uint32_t tex_mask = 0;
    uint64_t at = 48u << 20; // the test's data in the fake VRAM
    P::State ref;
    std::vector<P::Texture> gpu_tex;
    bool filtered = false; // filtering or mip blending: results within a tolerance
    GcnDev* d = g_d;
    // uploads by CPU copies: the test runs no ring
    struct Up {
        GcnDev* d;
        bool was;
        ~Up() { d->upload_gpu = was; }
    } up{d, d->upload_gpu};
    d->upload_gpu = false;
    for (uint32_t si = 0; si < m.samplers.size(); ++si) {
        const S::Sampler& s = m.samplers[si];
        using T = S::TexTarget;
        using PT = abi::PipeTexTarget;
        if (s.unit >= P::kMaxUnits) return skip("texture unit");
        P::TexBinding tb;
        P::Texture& t = tb.tex;
        const bool rec = r.tex.size() == m.samplers.size() + m.images.size() && !r.tex[si].image &&
                         r.tex[si].tex.fmt != P::PipeFmt::kNone;
        if (rec) {
            t = r.tex[si].tex, tb.samp = r.tex[si].samp;
            if (t.samples > 1) return skip("multisampled texture");
            if (t.target == PT::kBuffer) return skip("texture buffer");
            const P::FmtInfo& fi = P::fmt_info(t.fmt);
            if (fi.compressed) return skip("compressed texture");
            uint8_t probe[16];
            const uint32_t zc[4] = {0, 0, 0, 0};
            if (!pack_px(t.fmt, zc, probe) || t.stencil) return skip("texture format");
            if (fi.kind == P::kDepth) t.levels = 1;
            const bool is3d = t.target == PT::k3D, cube = t.target == PT::kCube || t.target == PT::kCubeArray;
            auto bytes = [&]() {
                uint64_t n = 0;
                for (uint32_t l = 0; l < t.levels; ++l)
                    n += uint64_t{t.width >> l ? t.width >> l : 1u} * (t.height >> l ? t.height >> l : 1u) *
                         (is3d ? (t.depth >> l ? t.depth >> l : 1u) : t.depth) * fi.bytes;
                return n;
            };
            while (bytes() > kTexBytes && (t.width > 1 || t.height > 1)) {
                t.width = t.width > 1 ? t.width / 2 : 1, t.height = t.target == PT::k1D || t.target == PT::k1DArray ? 1 : t.height > 1 ? t.height / 2 : 1;
                if (cube) t.height = t.width;
                if (is3d && t.depth > 1) t.depth /= 2;
            }
            // colour textures in the driver's layout where pipe_tex_size takes them, as gpu-srv places them (the
            // host recording's are linear); depth ones single-level linear, the DB layouts are hardware-only
            t.driver_layout = fi.kind != P::kDepth && pipe_tex_size_hook(&d->base, t) != 0u;
            uint32_t mx = 1;
            while ((t.width | t.height | (is3d ? t.depth : 0u)) >> mx) ++mx;
            if (t.levels > mx) t.levels = mx;
            if (bytes() > kTexBytes) return skip("texture size");
            if (!t.driver_layout && t.levels > 1) return skip("linear mip chain");
            filtered |= tb.samp.min == abi::PipeFilter::kLinear || tb.samp.mag == abi::PipeFilter::kLinear ||
                        tb.samp.mip == abi::PipeMipFilter::kLinear || cube;
            if (tb.samp.max_aniso > 1) return skip("anisotropic filtering");
        } else {
            PT pt;
            bool shadow = false;
            switch (s.target) {
                case T::k1D: pt = PT::k1D; break;
                case T::k2D: pt = PT::k2D; break;
                case T::kRect: pt = PT::kRect; break;
                case T::k1DArray: pt = PT::k1DArray; break;
                case T::k2DArray: pt = PT::k2DArray; break;
                case T::kShadow1D: pt = PT::k1D, shadow = true; break;
                case T::kShadow2D: pt = PT::k2D, shadow = true; break;
                case T::kShadowRect: pt = PT::kRect, shadow = true; break;
                case T::kShadow1DArray: pt = PT::k1DArray, shadow = true; break;
                case T::kShadow2DArray: pt = PT::k2DArray, shadow = true; break;
                default: return skip("texture target");
            }
            t.fmt = shadow ? P::PipeFmt::kZ32Float : s.ret == S::TexRet::kInt ? P::PipeFmt::kR32G32B32A32Sint
                           : s.ret == S::TexRet::kUint ? P::PipeFmt::kR32G32B32A32Uint : P::PipeFmt::kR32G32B32A32Float;
            t.target = pt, t.width = 64;
            t.height = pt == PT::k1D || pt == PT::k1DArray ? 1u : 8u;
            t.depth = pt == PT::k1DArray || pt == PT::k2DArray ? 3u : 1u;
            tb.samp.min = tb.samp.mag = abi::PipeFilter::kNearest, tb.samp.mip = abi::PipeMipFilter::kNone;
            for (abi::PipeWrap& w : tb.samp.wrap) w = abi::PipeWrap::kClampToEdge;
            tb.samp.unnormalized = pt == PT::kRect;
            if (shadow) tb.samp.compare = static_cast<uint32_t>(abi::PipeCompare::kLessEqual);
        }
        if (!t.levels) t.levels = 1;
        const bool is3d = t.target == abi::PipeTexTarget::k3D;
        const uint32_t bpp = P::fmt_info(t.fmt).bytes;
        // the reference: tight linear
        P::TexBinding rb = tb;
        rb.tex.driver_layout = false, rb.tex.pitch = 0;
        at = (at + 255u) & ~uint64_t{255};
        const uint64_t lsize = P::linear_offset(rb.tex, rb.tex.levels, 0);
        rb.tex.mem = {at, lsize};
        at += lsize;
        // the GPU's
        if (t.driver_layout) {
            const uint64_t gs = pipe_tex_size_hook(&d->base, t);
            if (!gs) return bad("pipe_tex_size");
            at = (at + 65535u) & ~uint64_t{65535};
            t.mem = {at, gs};
            at += gs;
        } else {
            t.pitch = 0;
            at = (at + 255u) & ~uint64_t{255};
            t.mem = {at, lsize};
            at += lsize;
        }
        if (at > g_vram.size() - (16u << 20)) return skip("fake VRAM");
        std::vector<uint8_t> row;
        for (uint32_t lv = 0; lv < t.levels; ++lv) {
            const uint32_t w = t.width >> lv ? t.width >> lv : 1u, h = t.height >> lv ? t.height >> lv : 1u;
            const uint32_t n = is3d ? (t.depth >> lv ? t.depth >> lv : 1u) : t.depth;
            const uint32_t hh = t.target == abi::PipeTexTarget::k1D || t.target == abi::PipeTexTarget::k1DArray ? 1u : h;
            row.assign(size_t{w} * hh * bpp, 0);
            for (uint32_t z = 0; z < n; ++z) {
                for (uint32_t y = 0; y < hh; ++y)
                    for (uint32_t x = 0; x < w; ++x) {
                        uint32_t c[4];
                        texel(t.fmt, lv, x, y, z, c);
                        pack_px(t.fmt, c, &row[(size_t{y} * w + x) * bpp]);
                    }
                std::memcpy(&g_vram[rb.tex.mem.vram + P::linear_offset(rb.tex, lv, z)], row.data(), row.size());
                if (t.driver_layout) {
                    if (!pipe_tex_write_hook(&d->base, t, lv, z, 0, 0, w, hh, row.data()))
                        { GcnTexLevel ql; std::fprintf(stderr, "DBG chain %d lvl %d drv %d cpu %d fc %d ", int(col_chain(t)), int(col_chain_level(d, t, lv, z, ql)), int(t.driver_layout), gcn_mem_cpu(d, t.mem.vram, t.mem.size) != nullptr, int(fc_eliminate(d, t.mem.vram))); } return std::fprintf(stderr, "DBG tgt %d fmt %d %ux%ux%u lv %u/%u z %u mem %llx+%llx\n", int(t.target), int(t.fmt), t.width, t.height, t.depth, lv, t.levels, z, (unsigned long long)t.mem.vram, (unsigned long long)t.mem.size), bad(std::string("pipe_tex_write: ") + (d->base.pipe_reason ? d->base.pipe_reason : "?"));
                } else {
                    std::memcpy(&g_vram[t.mem.vram + P::linear_offset(t, lv, z)], row.data(), row.size());
                }
            }
        }
        st.tex[1][s.unit] = tb, ref.tex[1][s.unit] = rb;
        gpu_tex.push_back(t);
        tex_mask |= 1u << s.unit;
    }
    g_fs_tex = &gpu_tex;
    // storage buffers: 4 KiB of small integers where atomics access them, else of normal floats (the hardware
    // flushes denormals the interpreter keeps); a copy for each side
    std::vector<std::pair<uint64_t, uint64_t>> sb; // GPU and reference copies
    for (const S::StorageBuf& b : m.sbufs) {
        if (b.binding >= kGcnGfxSbufs) return skip("storage buffer binding");
        constexpr uint32_t kBytes = 4096;
        at = (at + 255u) & ~uint64_t{255};
        const uint64_t g = at, h = at + kBytes;
        at += 2u * kBytes;
        bool atomics = false;
        for (const S::Inst& in : m.code) atomics |= in.op == S::Op::kAtomG && in.unit == b.binding;
        for (uint32_t i = 0; i < kBytes / 4u; ++i) {
            const uint32_t v = atomics ? (i * 7u) % 13u : GcnEmu::u(static_cast<float>((i * 7u) % 13u) * 0.25f + 1.0f);
            std::memcpy(&g_vram[g + i * 4u], &v, 4), std::memcpy(&g_vram[h + i * 4u], &v, 4);
        }
        st.gfx_sbuf[1][b.binding] = {g, kBytes}, ref.gfx_sbuf[1][b.binding] = {h, kBytes};
        sb.push_back({g, h});
    }
    // constant buffers: the recorded bytes, zero padded to the declared size
    std::vector<std::vector<uint8_t>> cb(P::kMaxCbufs);
    for (const S::ConstBuf& c : m.cbufs) {
        if (c.binding >= P::kMaxCbufs) return skip("constant buffer binding");
        for (const auto& rc : r.cb)
            if (rc.first == c.binding) cb[c.binding] = rc.second;
        if (cb[c.binding].size() < c.vec4s * 16u) cb[c.binding].resize(c.vec4s * 16u, 0);
        st.cb[1][c.binding].cpu = cb[c.binding].data(), st.cb[1][c.binding].bytes = static_cast<uint32_t>(cb[c.binding].size());
    }
    for (const S::Io& io : m.inputs)
        if (io.sem != S::Sem::kGeneric && io.sem != S::Sem::kColor) return skip("input kind");
    if (m.inputs.size() > 2) return skip("inputs");
    if (m.outputs.size() != 1 || m.outputs[0].sem != S::Sem::kColor || m.outputs[0].index != 0) return skip("outputs");

    GcnShaderProg pg;
    GcnPipeShader mt;
    GcnCgOpts co;
    co.exp_f32 = true;
    if (!gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt, co)) return bad("compile");
    {
        GcnShaderProg p2;
        GcnPipeShader m2;
        if (!gcn_compile_pipe_shader(GcnGen::kSi, m, p2, m2, co) || !gcn_compile_pipe_shader(GcnGen::kCik, m, p2, m2, co))
            return bad("GFX6/7 compile");
    }
    const GcnGen g0 = d->gen;
    d->gen = GcnGen::kVi;
    const size_t ring0 = g_ring.size();
    const uint64_t cb_mc = build_cbuf_table(d, st, 1u, mt.cbuf_mask);
    const uint64_t tt_mc = build_tex_table(d, st, 1u, tex_mask, true, false, mt.sbuf_mask, 0u);
    d->gen = g0;
    // the CP DMA copies the tables queued (linear textures without the row pitch alignment get an aligned copy)
    for (size_t i = ring0; i < g_ring.size();) {
        const uint32_t h = g_ring[i];
        if ((h & 0xFFFF0000u) == 0xDEAD0000u || (h >> 30) != 3u) { ++i; continue; }
        const uint32_t op = (h >> 8) & 0xFFu, n = ((h >> 16) & 0x3FFFu) + 1u;
        if (op == kPm4DmaData && i + 6 < g_ring.size()) {
            const uint32_t* q = &g_ring[i + 1];
            const uint64_t src = q[1] | uint64_t{q[2]} << 32, dst = q[3] | uint64_t{q[4]} << 32, nb = q[5] & 0x1FFFFFu;
            if (q[0] != 1u << 31 || src < d->vram_mc_base || dst < d->vram_mc_base || src - d->vram_mc_base + nb > g_vram.size() ||
                dst - d->vram_mc_base + nb > g_vram.size())
                return bad("DMA_DATA");
            std::memmove(&g_vram[dst - d->vram_mc_base], &g_vram[src - d->vram_mc_base], nb);
        }
        i += 1u + n;
    }
    // the scratch V# of the table at the test's own scratch
    at = (at + 4095u) & ~uint64_t{4095};
    const uint64_t scr = at;
    at += 64ull * mt.scratch_lane_bytes + 4096u;
    if (at > g_vram.size() - 8192u) return bad("fake VRAM");
    uint8_t* sv = &g_vram[tt_mc - d->vram_mc_base + kGcnScratchDescDw * 4u];
    const uint32_t sw[4] = {static_cast<uint32_t>(d->vram_mc_base + scr),
                            static_cast<uint32_t>((d->vram_mc_base + scr) >> 32) | 1u << 31, 0xFFFFFFFFu,
                            1u << 19 | 3u << 21 | 1u << 23};
    std::memcpy(sv, sw, 16);

    std::mt19937 rng(seed * 7919u + 1u);
    float in[2][4][64];
    for (uint32_t i = 0; i < 2; ++i)
        for (int c = 0; c < 4; ++c)
            for (int l = 0; l < 64; ++l)
                in[i][c][l] = m.samplers.empty() ? static_cast<float>(static_cast<int>(rng() % 41) - 20) * 0.1f
                                                 : static_cast<float>(rng() % 96u) / 64.0f - 0.25f;
    // with textures, affine within each quad (implicit LODs of 2^-9 to 2^3 texels of a 64-texel edge)
    if (!m.samplers.empty())
        for (uint32_t i = 0; i < 2; ++i)
            for (int c = 0; c < 4; ++c)
                for (int q = 0; q < 16; ++q) {
                    const float dx = std::ldexp(1.0f, -int(rng() % 13u) - 3) * (rng() % 2 ? 1.0f : -1.0f);
                    const float dy = std::ldexp(1.0f, -int(rng() % 13u) - 3) * (rng() % 2 ? 1.0f : -1.0f);
                    for (int l = 1; l < 4; ++l) in[i][c][q * 4 + l] = in[i][c][q * 4] + dx * float(l & 1) + dy * float(l >> 1);
                }
    // reference first, on its copies: a quad at a time
    I::Program* p = I::create(m);
    if (!p) return bad("interp create");
    struct Free {
        I::Program* p;
        ~Free() { I::destroy(p); }
    } fr{p};
    I::Machine mc;
    gpu::sw::TexStage ts;
    gpu::sw::tex_stage_init(ts, g_vram.data(), g_vram.size(), ref.tex[1]);
    gpu::sw::StageMem smem;
    uint32_t want[16][4][4];
    uint32_t done[16];
    for (int q = 0; q < 16; ++q) {
        mc.bind(p);
        for (uint32_t b = 0; b < P::kMaxCbufs; ++b)
            if (!cb[b].empty()) mc.set_cbuf(static_cast<uint16_t>(b), cb[b].data(), cb[b].size());
        mc.set_tex(gpu::sw::tex_sample, &ts);
        gpu::sw::stage_mem_init(smem, mc, g_vram.data(), g_vram.size(), ref.gfx_sbuf[1], P::kMaxGfxStorageBufs, ref.gfx_img[1],
                                P::kMaxGfxImages);
        for (int c = 0; c < 4; ++c)
            for (int l = 0; l < 4; ++l)
                for (uint32_t i = 0; i < 2u && i < m.inputs.size(); ++i) mc.in(i)->v[c][l] = GcnEmu::u(in[i][c][q * 4 + l]);
        done[q] = mc.run(I::kAllLanes, true);
        for (int l = 0; l < 4; ++l)
            for (int c = 0; c < 4; ++c) want[q][l][c] = mc.out(0)->v[c][l];
    }
    // the GPU: a wave per quad, in the same order
    for (int q = 0; q < 16; ++q) {
        auto e = std::make_unique<GcnEmu>();
        e->code.assign(pg.code.data(), pg.code.data() + pg.count);
        e->memp = &g_vram, e->mc_base = d->vram_mc_base, e->fmt_io = tex_fmt, e->sampling = true;
        e->tex_addr = fs_tex_addr, e->bc_base = d->bc_off ? d->vram_mc_base + d->bc_off : 0u;
        e->s[0] = static_cast<uint32_t>(tt_mc), e->s[1] = static_cast<uint32_t>(tt_mc >> 32);
        e->s[2] = static_cast<uint32_t>(cb_mc), e->s[3] = static_cast<uint32_t>(cb_mc >> 32), e->s[6] = 0, e->s[7] = 0;
        e->exec = 0xFull << (4 * q);
        for (uint32_t i = 0; i < 2; ++i)
            for (int c = 0; c < 4; ++c)
                for (int l = 0; l < 64; ++l) e->interp[i][c][l] = in[i][c][l];
        if (!e->run()) return e->unmodelled.empty() ? bad("emu: " + e->err) : skip(e->unmodelled.c_str());
        if (!e->unmodelled.empty()) return skip(e->unmodelled.c_str());
        const GcnEmu::Export* ex = nullptr;
        for (const auto& x : e->exports)
            if (x.target == 0 || (x.target == 9 && !ex)) ex = &x;
        if (!ex) return bad("no export");
        for (int l = 0; l < 4; ++l) {
            const int lane = q * 4 + l;
            const bool on = ex->target == 0 && (ex->exec >> lane & 1u);
            if ((done[q] >> l & 1u) != on) {
                char b[96];
                std::snprintf(b, sizeof b, "lane %d completion interp %u emu %d", lane, done[q] >> l & 1u, on);
                return bad(b);
            }
            if (!on) continue;
            for (int c = 0; c < 4; ++c) {
                ++checked;
                const float wf = GcnEmu::f(want[q][l][c]), ef = GcnEmu::f(ex->val[c][lane]);
                const bool near = filtered && std::isfinite(wf) && std::fabs(wf - ef) <= 4e-3f * std::fmax(1.0f, std::fabs(wf));
                if (!near && !cgcheck::close(want[q][l][c], ex->val[c][lane])) {
                    char b[128];
                    std::snprintf(b, sizeof b, "lane %d comp %d interp %08x (%g) emu %08x (%g)", lane, c, want[q][l][c],
                                  GcnEmu::f(want[q][l][c]), ex->val[c][lane], GcnEmu::f(ex->val[c][lane]));
                    return bad(b);
                }
            }
        }
    }
    for (const auto& b : sb) {
        for (uint32_t i = 0; i < 4096u; i += 4) {
            ++checked;
            if (std::memcmp(&g_vram[b.first + i], &g_vram[b.second + i], 4)) {
                uint32_t x, y;
                std::memcpy(&x, &g_vram[b.second + i], 4), std::memcpy(&y, &g_vram[b.first + i], 4);
                char t[128];
                std::snprintf(t, sizeof t, "storage buffer at %06llx byte %u: interp %08x emu %08x",
                              static_cast<unsigned long long>(b.first), i, x, y);
                return bad(t);
            }
        }
    }
    return true;
}

} // namespace fsres
