// Host model of the Vivante GC state texture engine (TE before HALTI1, NTE from HALTI1): register decode, layouts,
// texel formats, wrap, filters and LOD selection, written from the register database
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cmath>

#include "core/util/etc2.h"

namespace gcm {

namespace m3 {

inline float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
inline float un(uint32_t v, uint32_t bits) { return static_cast<float>(v) / static_cast<float>((1u << bits) - 1u); }
inline float sn8(uint32_t v) { return std::max(static_cast<float>(static_cast<int8_t>(v)) / 127.0f, -1.0f); }

// Texel format: CONFIG0 FORMAT, or with it 0 CONFIG1 FORMAT_EXT (M common_3d.xml TEXTURE_FORMAT, TEXTURE_FORMAT_EXT)
struct TeFmt {
    bool ext = false;
    uint32_t id = 0, bytes = 0; // texel bytes, or 4x4 block bytes
    bool block = false;
};
inline bool te_format(uint32_t config0, uint32_t config1, bool has_ext, TeFmt& f) {
    const uint32_t fmt = config0 >> 13 & 0x1fu;
    f = TeFmt{};
    if (fmt) {
        f.id = fmt;
        switch (fmt) {
        case 0x01: case 0x02: case 0x03: f.bytes = 1; return true;               // A8, L8, I8
        case 0x04: case 0x05: case 0x06: case 0x0b: case 0x0c: case 0x0d: f.bytes = 2; return true;
        case 0x07: case 0x08: case 0x09: case 0x0a: f.bytes = 4; return true;
        case 0x10: f.bytes = 2; return true;                                      // D16
        case 0x11: f.bytes = 4; return true;                                      // D24X8
        case 0x13: f.bytes = 8, f.block = true; return true;                     // DXT1
        case 0x14: case 0x15: f.bytes = 16, f.block = true; return true;         // DXT2/3, DXT4/5
        default: return false;
        }
    }
    if (!has_ext) return false;
    f.ext = true, f.id = config1 & 0x3fu;
    switch (f.id) {
    case 0x00: case 0x01: case 0x03: case 0x0d: f.bytes = 8, f.block = true; return true;
    case 0x02: case 0x04: case 0x05: f.bytes = 16, f.block = true; return true;
    case 0x06: case 0x0f: f.bytes = 2; return true; // G8R8, G8R8_SNORM
    case 0x0e: f.bytes = 1; return true;            // R8_SNORM
    case 0x0c: case 0x11: f.bytes = 4; return true; // A2B10G10R10, A8B8G8R8_SNORM
    default: return false;
    }
}

// DXT colour endpoints and the 2-bit index of texel i (S3TC: 565 colours, 3 or 4 colours by c0 > c1)
inline void dxt_color(const uint8_t* b, uint32_t i, bool four, float o[4]) {
    const uint32_t c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
    const uint32_t sel = (static_cast<uint32_t>(b[4 + i / 4]) >> (2 * (i % 4))) & 3u;
    const float e0[3] = {un(c0 >> 11, 5), un(c0 >> 5 & 63u, 6), un(c0 & 31u, 5)};
    const float e1[3] = {un(c1 >> 11, 5), un(c1 >> 5 & 63u, 6), un(c1 & 31u, 5)};
    o[3] = 1.0f;
    for (uint32_t k = 0; k < 3; ++k) {
        if (sel == 0) o[k] = e0[k];
        else if (sel == 1) o[k] = e1[k];
        else if (four || c0 > c1) o[k] = sel == 2 ? (2 * e0[k] + e1[k]) / 3 : (e0[k] + 2 * e1[k]) / 3;
        else if (sel == 2) o[k] = (e0[k] + e1[k]) / 2;
        else o[k] = 0.0f, o[3] = 0.0f;
    }
}
inline float dxt5_alpha(const uint8_t* b, uint32_t i) {
    const uint32_t a0 = b[0], a1 = b[1];
    uint64_t bits = 0;
    for (uint32_t k = 0; k < 6; ++k) bits |= uint64_t{b[2 + k]} << (8 * k);
    const uint32_t sel = bits >> (3 * i) & 7u;
    if (sel == 0) return a0 / 255.0f;
    if (sel == 1) return a1 / 255.0f;
    if (a0 > a1) return ((8 - sel) * a0 + (sel - 1) * a1) / 7.0f / 255.0f;
    if (sel == 6) return 0.0f;
    if (sel == 7) return 1.0f;
    return ((6 - sel) * a0 + (sel - 1) * a1) / 5.0f / 255.0f;
}

// RGBA of texel (x, y) of a level whose bytes start at p (the texel, or the block holding it)
inline void te_texel(const TeFmt& f, const uint8_t* p, uint32_t x, uint32_t y, float o[4]) {
    const uint32_t v = p[0] | (f.bytes > 1 ? p[1] << 8 : 0u) | (f.bytes > 2 ? p[2] << 16 | static_cast<uint32_t>(p[3]) << 24 : 0u);
    const uint32_t i = (y & 3u) * 4 + (x & 3u);
    o[0] = o[1] = o[2] = 0.0f, o[3] = 1.0f;
    if (!f.ext) {
        switch (f.id) {
        case 0x01: o[3] = un(v, 8); break;
        case 0x02: o[0] = o[1] = o[2] = un(v, 8); break;
        case 0x03: o[0] = o[1] = o[2] = o[3] = un(v, 8); break;
        case 0x04: o[0] = o[1] = o[2] = un(v & 255u, 8), o[3] = un(v >> 8, 8); break;
        case 0x05: case 0x06:
            o[0] = un(v >> 8 & 15u, 4), o[1] = un(v >> 4 & 15u, 4), o[2] = un(v & 15u, 4);
            if (f.id == 0x05) o[3] = un(v >> 12, 4);
            break;
        case 0x07: case 0x08:
            o[0] = un(v >> 16 & 255u, 8), o[1] = un(v >> 8 & 255u, 8), o[2] = un(v & 255u, 8);
            if (f.id == 0x07) o[3] = un(v >> 24, 8);
            break;
        case 0x09: case 0x0a:
            o[0] = un(v & 255u, 8), o[1] = un(v >> 8 & 255u, 8), o[2] = un(v >> 16 & 255u, 8);
            if (f.id == 0x09) o[3] = un(v >> 24, 8);
            break;
        case 0x0b: o[0] = un(v >> 11, 5), o[1] = un(v >> 5 & 63u, 6), o[2] = un(v & 31u, 5); break;
        case 0x0c: case 0x0d:
            o[0] = un(v >> 10 & 31u, 5), o[1] = un(v >> 5 & 31u, 5), o[2] = un(v & 31u, 5);
            if (f.id == 0x0c) o[3] = un(v >> 15, 1);
            break;
        // Depth in every component: the driver may rely on x only (UNVERIFIED what the TE returns in y, z, w)
        case 0x10: o[0] = o[1] = o[2] = o[3] = static_cast<float>(static_cast<double>(v & 0xffffu) / 65535.0); break;
        case 0x11: o[0] = o[1] = o[2] = o[3] = static_cast<float>(static_cast<double>(v >> 8) / 16777215.0); break;
        case 0x13: dxt_color(p, i, false, o); break;
        case 0x14: dxt_color(p + 8, i, true, o), o[3] = un(p[i / 2] >> (4 * (i % 2)) & 15u, 4); break;
        case 0x15: dxt_color(p + 8, i, true, o), o[3] = dxt5_alpha(p, i); break;
        default: break;
        }
        return;
    }
    namespace e2 = gpu::etc2;
    switch (f.id) {
    case 0x00: case 0x01: case 0x02: {
        uint8_t t[4] = {0, 0, 0, 255};
        e2::decode_rgb(f.id == 0x02 ? p + 8 : p, f.id == 0x01, t, i, i + 1);
        if (f.id == 0x02) t[3] = static_cast<uint8_t>(e2::eac_texel(e2::Eac::kAlpha, p, i));
        for (uint32_t k = 0; k < 4; ++k) o[k] = un(t[k], 8);
        break;
    }
    case 0x03: case 0x04: o[0] = e2::eac_texel(e2::Eac::kR11, p, i) / 2047.0f;
        if (f.id == 0x04) o[1] = e2::eac_texel(e2::Eac::kR11, p + 8, i) / 2047.0f;
        break;
    case 0x05: case 0x0d: o[0] = std::max(e2::eac_texel(e2::Eac::kR11Signed, p, i) / 1023.0f, -1.0f);
        if (f.id == 0x05) o[1] = std::max(e2::eac_texel(e2::Eac::kR11Signed, p + 8, i) / 1023.0f, -1.0f);
        break;
    case 0x06: o[0] = un(v & 255u, 8), o[1] = un(v >> 8, 8); break;
    case 0x0c: o[0] = un(v & 1023u, 10), o[1] = un(v >> 10 & 1023u, 10), o[2] = un(v >> 20 & 1023u, 10), o[3] = un(v >> 30, 2); break;
    case 0x0e: o[0] = sn8(v); break;
    case 0x0f: o[0] = sn8(v & 255u), o[1] = sn8(v >> 8); break;
    case 0x11: o[0] = sn8(v & 255u), o[1] = sn8(v >> 8 & 255u), o[2] = sn8(v >> 16 & 255u), o[3] = sn8(v >> 24); break;
    default: break;
    }
}

inline int32_t te_wrap(uint32_t mode, int32_t i, int32_t n) {
    switch (mode) {
    case 0: return ((i % n) + n) % n;
    case 1: { // mirrored repeat
        const int32_t p = ((i % (2 * n)) + 2 * n) % (2 * n);
        return p < n ? p : 2 * n - 1 - p;
    }
    default: return i < 0 ? 0 : i >= n ? n - 1 : i;
    }
}

// 10-bit two's complement 5.5 fixed point
inline float fix55s(uint32_t v) { return static_cast<float>(static_cast<int32_t>(v << 22) >> 22) / 32.0f; }

} // namespace m3

// Sampler unit of a TEX_ID: fragment units from 0, vertex units from the vertex base
inline bool Gpu::te_regs(uint32_t unit, m3::TeRegs& r) const {
    const bool nte = core.halti >= 1;
    if (unit >= (nte ? 32u : 12u)) return false;
    const uint32_t u = 4 * unit;
    r.config0 = st((nte ? 0x10000 : 0x2000) + u), r.size = st((nte ? 0x10080 : 0x2040) + u);
    r.log_size = st((nte ? 0x10100 : 0x2080) + u), r.lod = st((nte ? 0x10180 : 0x20c0) + u);
    r.config3d = st((nte ? 0x10300 : 0x2180) + u), r.config1 = st((nte ? 0x10380 : 0x21c0) + u);
    r.linear_stride = st((nte ? 0x10280 : 0x2c00) + u);
    r.baselod = nte ? st(0x10700 + u) : 0;
    for (uint32_t l = 0; l < 14; ++l) r.addr[l] = st(nte ? 0x10800 + 0x40 * unit + 4 * l : 0x2400 + u + 0x40 * l);
    return true;
}

// Cube face (+X, -X, +Y, -Y, +Z, -Z) of direction d by its major axis, and the face axes sc, tc, ma of a direction or a
// direction difference (GL 4.6 section 8.13, table 8.19)
inline uint32_t te_face(const float d[3]) {
    const float ax = std::fabs(d[0]), ay = std::fabs(d[1]), az = std::fabs(d[2]);
    if (ax >= ay && ax >= az) return d[0] >= 0.0f ? 0u : 1u;
    if (ay >= az) return d[1] >= 0.0f ? 2u : 3u;
    return d[2] >= 0.0f ? 4u : 5u;
}
inline void te_axes(const float d[3], uint32_t f, float& sc, float& tc, float& ma) {
    const float x = d[0], y = d[1], z = d[2];
    const float tab[6][3] = {{-z, -y, x}, {z, -y, -x}, {x, z, y}, {x, -z, -y}, {x, -y, z}, {-x, -y, -z}};
    sc = tab[f][0], tc = tab[f][1], ma = tab[f][2];
}

inline void Gpu::texture(const gcsim::TexReq& q, uint32_t out[4][gcsim::kLanes], bool ps) {
    using namespace m3;
    auto fail = [&](const std::string& e) { error("TE unit " + std::to_string(q.sampler) + ": " + e); };
    // Units of the stage (Mesa etnaviv_screen.c: fragment units first, vertex units from the vertex base)
    if (ps ? q.sampler >= core.ps_units : q.sampler < core.vs_unit_base || q.sampler >= core.vs_unit_base + core.vs_units)
        return fail("not a unit of the stage");
    if (!(ps ? tex_ok_ps : tex_ok_vs)) return fail("texture cache not flushed since the last draw");
    TeRegs r;
    if (!te_regs(q.sampler, r)) return fail("beyond the units");
    if (!r.config0) return fail("sampled while switched off");
    const uint32_t type = r.config0 & 7u, uwrap = r.config0 >> 3 & 3u, vwrap = r.config0 >> 5 & 3u;
    const uint32_t minf = r.config0 >> 7 & 3u, mipf = r.config0 >> 9 & 3u, magf = r.config0 >> 11 & 3u;
    if (type != 2 && type != 3 && type != 5) return fail("texture type " + std::to_string(type) + " is not modelled");
    if (r.config0 & 0x80000u) return fail("ROUND_UV is not modelled");
    if (r.config0 >> 20 & 3u) return fail("linear addressing is not modelled");
    if (r.config0 >> 22 & 3u) return fail("endian swap is not modelled");
    if (r.config0 >> 24) return fail("anisotropic filtering is not modelled");
    if (uwrap == 3 || vwrap == 3) return fail("CLAMP_TO_BORDER: the state TE has no border colour");
    if (!minf || !magf || minf == 3 || magf == 3 || mipf == 3) return fail("filter mode");
    TeFmt f;
    if (!te_format(r.config0, r.config1, core.halti >= 0, f)) return fail("texture format");
    if (f.id == 0x13 || f.id == 0x14 || f.id == 0x15) {
        if (!f.ext && !core.dxt) return fail("DXT without DXT_TEXTURE_COMPRESSION");
    }
    if (r.config1 & ~0x1f77773fu) return fail("CONFIG1 TS bits are not modelled");
    const bool array = r.config1 & 0x01000000u, seamless = r.config1 & 0x02000000u;
    // Arrays: the 3D type with r a layer index (Mesa etnaviv_texture_state.c for 2D arrays)
    if (array && type != 3) return fail("TEXTURE_ARRAY on a type other than 3D is not modelled");
    if (seamless && (type != 5 || !core.seamless)) return fail("SEAMLESS_CUBE_MAP off a cube map or without the feature");
    if ((type == 3) && core.halti < 0) return fail("3D and array textures before HALTI0");
    const uint32_t halign = r.config1 >> 26 & 7u;
    if (halign > 2 || (halign == 1 && !core.tex_halign) || (halign == 2 && !core.super_tex))
        return fail("HALIGN " + std::to_string(halign) + " is not available");
    if (f.block && halign) return fail("compressed textures with a tiled HALIGN");
    uint32_t swz[4];
    for (uint32_t k = 0; k < 4; ++k) swz[k] = r.config1 >> (8 + 4 * k) & 7u;
    if (core.halti < 0 && (swz[0] != 0 || swz[1] != 1 || swz[2] != 2 || swz[3] != 3))
        return fail("texture swizzle before HALTI0");
    if (r.log_size & 0x70000000u) return fail("LOG_SIZE ASTC or INT_FILTER is not modelled");
    const uint32_t w = r.size & 0xffffu, h = r.size >> 16, depth = r.config3d & 0x3fffu, rwrap = r.config3d >> 28 & 3u;
    if (!w || !h || !depth) return fail("size 0");
    auto log55 = [](uint32_t v) { return static_cast<int32_t>(std::log2(static_cast<float>(v)) * 32.0f); };
    if (static_cast<int32_t>(r.log_size & 1023u) != log55(w) || static_cast<int32_t>(r.log_size >> 10 & 1023u) != log55(h))
        return fail("LOG_SIZE does not match SIZE");
    if (r.config3d & ~0x33ff3fffu) return fail("3D_CONFIG bits besides depth, log depth and wrap");
    if (static_cast<int32_t>(r.config3d >> 16 & 1023u) != log55(depth)) return fail("3D_CONFIG LOG_DEPTH does not match DEPTH");
    if (type != 3 && depth != 1) return fail("3D_CONFIG DEPTH of a 2D texture or cube map");
    if (rwrap == 3) return fail("CLAMP_TO_BORDER: the state TE has no border colour");
    const bool vol = type == 3 && !array, cube = type == 5;
    if (cube && w != h) return fail("cube map faces are not square");
    const bool srgb = r.log_size & 0x80000000u;
    if (srgb && core.halti < 0) return fail("sRGB before HALTI0");
    const bool bias_en = r.lod & 1u;
    const float lod_max = (r.lod >> 1 & 1023u) / 32.0f, lod_min = (r.lod >> 11 & 1023u) / 32.0f, bias = fix55s(r.lod >> 21);
    if (lod_min > lod_max) return fail("LOD minimum above the maximum");
    auto npot = [](uint32_t v) { return (v & (v - 1)) != 0; };
    if (!core.npot && (npot(w) || npot(h) || (vol && npot(depth))) && (uwrap != 2 || vwrap != 2 || (vol && rwrap != 2) || mipf))
        return fail("non-power-of-two texture without NON_POWER_OF_TWO needs clamp to edge and no mipmaps");
    const uint32_t q_last = static_cast<uint32_t>(std::ceil(lod_max));
    if (mipf && q_last > 13) return fail("LOD maximum beyond the LOD addresses");
    const uint32_t op = q.opcode;
    if (op != 0x18 && op != 0x19 && op != 0x1a && op != 0x1b && op != 0x6f && op != 0x70)
        return fail("texture opcode " + std::to_string(op) + " is not modelled");
    const bool grad = op == 0x1a || op == 0x70;
    // Depth compare of NTE_SAMPLER_BASELOD from HALTI2 (Mesa etnaviv_context.c etna_get_fs), the reference in src2.x
    // (Mesa etnaviv_compiler_nir.c emit_tex); the result replaces x of each texel before filtering
    if (r.baselod & ~0x00710000u) return fail("BASELOD bits besides the compare are not modelled");
    const bool cmp = r.baselod & 0x10000u;
    const uint32_t cfunc = r.baselod >> 20 & 7u;
    if (cmp && core.halti < 2) return fail("depth compare before HALTI2");
    if (cmp && f.id != 0x10 && f.id != 0x11) return fail("depth compare of a colour format");
    if (cmp != (op == 0x6f) && (op == 0x6f || op == 0x1b)) return fail("TEXLDL and TEXLDLPCF on a unit that does or does not compare");
    if (cmp != (op == 0x70) && grad) return fail("TEXLDD and TEXLDGPCF on a unit that does or does not compare");
    if (grad && (!q.use[1] || !q.use[2])) return fail("TEXLDD without the positions in src1 and src2");
    if (cmp && !grad && !q.use[2]) return fail("depth compare without a reference in src2");

    // Per lane: texel space coordinates of the base level (cube maps: of the face the direction selects), the layer
    auto coord = [&](uint32_t c, uint32_t l) {
        const float v = f32(q.src[0][c][l]);
        return std::isnan(v) ? 0.0f : std::min(std::max(v, -65536.0f), 65536.0f);
    };
    float sc[gcsim::kLanes][3] = {}, dir[gcsim::kLanes][3] = {};
    uint32_t face[gcsim::kLanes] = {}, layer[gcsim::kLanes] = {};
    for (uint32_t l = 0; l < gcsim::kLanes; ++l) {
        for (uint32_t c = 0; c < 3; ++c) sc[l][c] = coord(c, l), dir[l][c] = sc[l][c];
        if (cube) {
            face[l] = te_face(dir[l]);
            float a, b, ma;
            te_axes(dir[l], face[l], a, b, ma);
            const float inv = ma > 0.0f ? 0.5f / ma : 0.0f;
            sc[l][0] = a * inv + 0.5f, sc[l][1] = b * inv + 0.5f, sc[l][2] = 0.0f;
        }
        if (array) {
            const float z = std::floor(sc[l][2] + 0.5f);
            layer[l] = z <= 0.0f ? 0u : z >= static_cast<float>(depth - 1) ? depth - 1 : static_cast<uint32_t>(z);
        }
    }

    // LOD per lane: implicit from the quad's coarse derivatives (fragment TEXLD/TEXLDB), or src0.w (TEXLDL)
    float lam[gcsim::kLanes] = {};
    const float ext[3] = {static_cast<float>(w), static_cast<float>(h), vol ? static_cast<float>(depth) : 0.0f};
    auto rho2 = [](const float dx[3], const float dy[3]) {
        return std::max(dx[0] * dx[0] + dx[1] * dx[1] + dx[2] * dx[2], dy[0] * dy[0] + dy[1] * dy[1] + dy[2] * dy[2]);
    };
    if (op != 0x1b && op != 0x6f) {
        if (!ps && !grad) return fail("implicit LOD in a vertex shader");
        if (q.lanes != 0xfu && !grad) return fail("implicit LOD with lanes of the quad missing");
        // TEXLDD and TEXLDGPCF: the lane's positions one pixel over in src1 and src2 (Mesa legalize_txd_derivatives)
        auto pos = [&](uint32_t s, uint32_t c, uint32_t l) {
            const float v = f32(q.src[s][c][l]);
            return std::isnan(v) ? 0.0f : std::min(std::max(v, -65536.0f), 65536.0f);
        };
        for (uint32_t l = 0; l < gcsim::kLanes; ++l) {
            float dx[3] = {}, dy[3] = {};
            float px[3], py[3]; // the lane's derivatives of s, t, r (cube maps: of the direction)
            for (uint32_t c = 0; c < 3; ++c) {
                const float o = cube ? dir[l][c] : coord(c, l);
                px[c] = grad ? pos(1, c, l) - o : (cube ? dir[1][c] - dir[0][c] : sc[1][c] - sc[0][c]);
                py[c] = grad ? pos(2, c, l) - o : (cube ? dir[2][c] - dir[0][c] : sc[2][c] - sc[0][c]);
            }
            if (cube && grad) {
                // Face coordinates of the positions one pixel over on the lane's face, differences
                float a, b, ma;
                for (uint32_t k = 0; k < 2; ++k) {
                    float p3[3], (&d2)[3] = k ? dy : dx;
                    for (uint32_t c = 0; c < 3; ++c) p3[c] = pos(1 + k, c, l);
                    te_axes(p3, face[l], a, b, ma);
                    const float inv = ma != 0.0f ? 0.5f / ma : 0.0f;
                    d2[0] = (a * inv + 0.5f - sc[l][0]) * ext[0], d2[1] = (b * inv + 0.5f - sc[l][1]) * ext[1];
                }
            } else if (cube) {
                // Face coordinate derivatives on the lane's own face (quotient rule)
                float a, b, ma;
                te_axes(dir[l], face[l], a, b, ma);
                float ddx[3], ddy[3];
                for (uint32_t c = 0; c < 3; ++c) ddx[c] = px[c], ddy[c] = py[c];
                float da, db, dma;
                const float inv = ma > 0.0f ? 0.5f / (ma * ma) : 0.0f;
                te_axes(ddx, face[l], da, db, dma);
                dx[0] = (da * ma - a * dma) * inv * ext[0], dx[1] = (db * ma - b * dma) * inv * ext[1];
                te_axes(ddy, face[l], da, db, dma);
                dy[0] = (da * ma - a * dma) * inv * ext[0], dy[1] = (db * ma - b * dma) * inv * ext[1];
            } else {
                for (uint32_t c = 0; c < 3; ++c) {
                    const float e = c == 2 && array ? 0.0f : ext[c];
                    dx[c] = px[c] * e, dy[c] = py[c] * e;
                }
            }
            const float r2 = rho2(dx, dy);
            lam[l] = (r2 > 0.0f ? 0.5f * std::log2(r2) : -128.0f) + (op == 0x19 ? f32(q.src[0][3][l]) : 0.0f);
        }
    } else {
        // TEXLDLPCF: the LOD from src1.x, which its form has (Mesa etnaviv.xml; UNVERIFIED)
        for (uint32_t l = 0; l < gcsim::kLanes; ++l) lam[l] = f32(op == 0x6f ? q.src[1][0][l] : q.src[0][3][l]);
    }

    for (uint32_t l = 0; l < gcsim::kLanes; ++l) {
        if (!(q.lanes >> l & 1u)) continue;
        float lm = lam[l] + (bias_en ? bias : 0.0f);
        lm = std::isnan(lm) ? lod_min : std::min(std::max(lm, lod_min), lod_max);
        const bool minify = lm > 0.0f;
        const uint32_t filt = minify ? minf : magf;
        // Levels and their weights (GL 4.6 section 8.14.3)
        uint32_t lv[2] = {0, 0};
        float wl = 0.0f;
        if (mipf == 1) {
            lv[0] = lm <= 0.5f ? 0u : static_cast<uint32_t>(std::ceil(lm + 0.5f)) - 1u;
            lv[0] = std::min(lv[0], q_last);
        } else if (mipf == 2) {
            const float c = std::max(lm, 0.0f);
            lv[0] = std::min(static_cast<uint32_t>(std::floor(c)), q_last), lv[1] = std::min(lv[0] + 1, q_last);
            wl = c - std::floor(c);
        }
        // TEXLDGPCF: the reference in src0.w (Mesa legalize_txd_comparator)
        const float ref = cmp ? std::min(std::max(f32(q.src[op == 0x70 ? 0 : 2][op == 0x70 ? 3 : 0][l]), 0.0f), 1.0f) : 0.0f;
        auto compare = [&](float d) {
            switch (cfunc) {
            case 0: return ref <= d;
            case 1: return ref >= d;
            case 2: return ref < d;
            case 3: return ref > d;
            case 4: return ref == d;
            case 5: return ref != d;
            case 6: return true;
            default: return false;
            }
        };
        float res[4] = {};
        for (uint32_t li = 0; li < (mipf == 2 ? 2u : 1u); ++li) {
            const uint32_t d = lv[li];
            if (!r.addr[d]) return fail("LOD address " + std::to_string(d) + " is 0");
            // Mesa etnaviv_resource.c aligns every level to 64 bytes
            if (r.addr[d] & 63u) return fail("LOD address " + std::to_string(d) + " is not 64-byte aligned");
            const uint32_t lw = std::max(w >> d, 1u), lh = std::max(h >> d, 1u), ld = vol ? std::max(depth >> d, 1u) : 1u;
            const uint32_t align = halign == 2 ? 64 : halign == 1 ? 16 : 4;
            const uint32_t pw = f.block ? (lw + 3) / 4 : (lw + align - 1) / align * align;
            // Images of a level follow each other, padded like the level (Mesa etnaviv_resource.c layer_stride)
            const uint64_t image = f.block ? uint64_t{pw} * ((lh + 3) / 4) * f.bytes
                                           : uint64_t{pw} * ((lh + (halign == 2 ? 63 : 3)) / (halign == 2 ? 64 : 4) * (halign == 2 ? 64 : 4)) * f.bytes;
            auto texel = [&](int32_t x, int32_t y, int32_t z, float o[4]) {
                uint32_t img = array ? layer[l] : face[l];
                if (cube && seamless && (x < 0 || y < 0 || x >= static_cast<int32_t>(lw) || y >= static_cast<int32_t>(lh))) {
                    // The texel the direction through its centre selects on the adjacent face (Vulkan "Cube Map Edge
                    // Handling"), corners included
                    const float a = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(lw) - 1.0f;
                    const float b = 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(lh) - 1.0f;
                    const float inv[6][3] = {{1, -b, -a}, {-1, -b, a}, {a, 1, b}, {a, -1, -b}, {a, -b, 1}, {-a, -b, -1}};
                    const float nd[3] = {inv[img][0], inv[img][1], inv[img][2]};
                    img = te_face(nd);
                    float na, nb, ma;
                    te_axes(nd, img, na, nb, ma);
                    x = static_cast<int32_t>(std::floor((na / ma * 0.5f + 0.5f) * static_cast<float>(lw)));
                    y = static_cast<int32_t>(std::floor((nb / ma * 0.5f + 0.5f) * static_cast<float>(lh)));
                }
                const uint32_t ux = static_cast<uint32_t>(te_wrap(uwrap, x, static_cast<int32_t>(lw)));
                const uint32_t uy = static_cast<uint32_t>(te_wrap(vwrap, y, static_cast<int32_t>(lh)));
                if (vol) img = static_cast<uint32_t>(te_wrap(rwrap, z, static_cast<int32_t>(ld)));
                uint64_t at;
                if (f.block) {
                    at = (uint64_t{uy / 4} * pw + ux / 4) * f.bytes;
                } else {
                    Layout lay;
                    lay.tiled = true, lay.super = halign == 2, lay.multi = false, lay.stride = pw * f.bytes;
                    lay.cpp = f.bytes, lay.base0 = lay.base1 = 0;
                    at = lay.addr(ux, uy);
                }
                uint8_t b[16] = {};
                vrd(r.addr[d] + image * img + at, b, f.bytes);
                float raw[4];
                te_texel(f, b, ux, uy, raw);
                if (cmp) raw[0] = compare(raw[0]) ? 1.0f : 0.0f;
                if (srgb)
                    for (uint32_t k = 0; k < 3; ++k) raw[k] = srgb_to_linear(raw[k]);
                for (uint32_t k = 0; k < 4; ++k) o[k] = swz[k] < 4 ? raw[swz[k]] : swz[k] == 4 ? 0.0f : 1.0f;
            };
            const float u = sc[l][0] * lw, v = sc[l][1] * lh, wz = sc[l][2] * ld;
            float c[4] = {};
            if (filt == 1) {
                texel(static_cast<int32_t>(std::floor(u)), static_cast<int32_t>(std::floor(v)), static_cast<int32_t>(std::floor(wz)), c);
            } else {
                const float x = u - 0.5f, y = v - 0.5f, z = wz - 0.5f;
                const float fx = std::floor(x), fy = std::floor(y), fz = vol ? std::floor(z) : 0.0f;
                const float wt[3] = {x - fx, y - fy, vol ? z - fz : 0.0f};
                const int32_t i0[3] = {static_cast<int32_t>(fx), static_cast<int32_t>(fy), static_cast<int32_t>(fz)};
                for (uint32_t t = 0; t < (vol ? 8u : 4u); ++t) {
                    float o[4], k = 1.0f;
                    for (uint32_t a = 0; a < 3; ++a) k *= t >> a & 1u ? wt[a] : 1.0f - wt[a];
                    texel(i0[0] + static_cast<int32_t>(t & 1u), i0[1] + static_cast<int32_t>(t >> 1 & 1u),
                          i0[2] + static_cast<int32_t>(t >> 2 & 1u), o);
                    for (uint32_t m = 0; m < 4; ++m) c[m] += k * o[m];
                }
            }
            const float wgt = mipf == 2 ? (li ? wl : 1.0f - wl) : 1.0f;
            for (uint32_t k = 0; k < 4; ++k) res[k] += wgt * c[k];
        }
        for (uint32_t k = 0; k < 4; ++k) out[k][l] = u32(res[k]);
        ++texels;
    }
}

} // namespace gcm
