// Pixel unpacking (GL 2.1 sections 3.6.4 - 3.6.5), conversion to the texture base format (section 3.8.1) and
// packing of framebuffer pixels (section 4.3.2).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "gl/gl_int.h"

namespace glint {
namespace {

uint32_t format_comps(GLenum format) {
    switch (format) {
    case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE: case GL_DEPTH_COMPONENT:
    case GL_INTENSITY: case GL_STENCIL_INDEX:
        return 1;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGB: case GL_BGR: return 3;
    case GL_RGBA: case GL_BGRA: return 4;
    default: return 0;
    }
}

// Bit widths of packed types in component order; reversed types start at the least significant bit.
struct Packed {
    GLenum type;
    uint8_t bytes, n, rev, bits[4];
};
constexpr Packed kPacked[] = {
    {GL_UNSIGNED_BYTE_3_3_2, 1, 3, 0, {3, 3, 2, 0}},
    {GL_UNSIGNED_BYTE_2_3_3_REV, 1, 3, 1, {3, 3, 2, 0}},
    {GL_UNSIGNED_SHORT_5_6_5, 2, 3, 0, {5, 6, 5, 0}},
    {GL_UNSIGNED_SHORT_5_6_5_REV, 2, 3, 1, {5, 6, 5, 0}},
    {GL_UNSIGNED_SHORT_4_4_4_4, 2, 4, 0, {4, 4, 4, 4}},
    {GL_UNSIGNED_SHORT_4_4_4_4_REV, 2, 4, 1, {4, 4, 4, 4}},
    {GL_UNSIGNED_SHORT_5_5_5_1, 2, 4, 0, {5, 5, 5, 1}},
    {GL_UNSIGNED_SHORT_1_5_5_5_REV, 2, 4, 1, {5, 5, 5, 1}},
    {GL_UNSIGNED_INT_8_8_8_8, 4, 4, 0, {8, 8, 8, 8}},
    {GL_UNSIGNED_INT_8_8_8_8_REV, 4, 4, 1, {8, 8, 8, 8}},
    {GL_UNSIGNED_INT_10_10_10_2, 4, 4, 0, {10, 10, 10, 2}},
    {GL_UNSIGNED_INT_2_10_10_10_REV, 4, 4, 1, {10, 10, 10, 2}},
};

const Packed* packed(GLenum type) {
    for (const Packed& p : kPacked)
        if (p.type == type) return &p;
    return nullptr;
}

uint32_t type_bytes(GLenum type) {
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    default: return 0;
    }
}

template <typename T> T load(const uint8_t* p) {
    T v;
    __builtin_memcpy(&v, p, sizeof(v));
    return v;
}

// Component i of a pixel as float (GL 2.1 table 2.9 normalization).
float component(GLenum type, const uint8_t* p, uint32_t i) {
    switch (type) {
    case GL_UNSIGNED_BYTE:  return p[i] / 255.0f;
    case GL_BYTE:           return (2.0f * static_cast<int8_t>(p[i]) + 1.0f) / 255.0f;
    case GL_UNSIGNED_SHORT: return load<uint16_t>(p + 2 * i) / 65535.0f;
    case GL_SHORT:          return (2.0f * load<int16_t>(p + 2 * i) + 1.0f) / 65535.0f;
    case GL_UNSIGNED_INT:   return static_cast<float>(load<uint32_t>(p + 4 * i) / 4294967295.0);
    case GL_INT:            return static_cast<float>((2.0 * load<int32_t>(p + 4 * i) + 1.0) / 4294967295.0);
    case GL_FLOAT:          return load<float>(p + 4 * i);
    default:                return 0.0f;
    }
}

float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

template <typename T> void store(uint8_t* p, T v) { __builtin_memcpy(p, &v, sizeof(v)); }

// Normalized component to an integer type (GL 2.1 table 4.7): unsigned (2^b - 1)c, signed ((2^b - 1)c - 1) / 2
void store_component(GLenum type, uint8_t* p, uint32_t i, float c) {
    auto un = [&](double m) { return static_cast<double>(c) * m + 0.5; };
    auto sn = [&](double m) { const double v = (static_cast<double>(c) * m - 1.0) * 0.5; return v < 0 ? v - 0.5 : v + 0.5; };
    switch (type) {
    case GL_UNSIGNED_BYTE:  p[i] = static_cast<uint8_t>(un(255.0)); break;
    case GL_BYTE:           p[i] = static_cast<uint8_t>(static_cast<int8_t>(sn(255.0))); break;
    case GL_UNSIGNED_SHORT: store(p + 2 * i, static_cast<uint16_t>(un(65535.0))); break;
    case GL_SHORT:          store(p + 2 * i, static_cast<int16_t>(sn(65535.0))); break;
    case GL_UNSIGNED_INT:   store(p + 4 * i, static_cast<uint32_t>(un(4294967295.0))); break;
    case GL_INT:            store(p + 4 * i, static_cast<int32_t>(sn(4294967295.0))); break;
    case GL_FLOAT:          store(p + 4 * i, c); break;
    default: break;
    }
}

// Stencil index to a type: integer types keep the low bits, float the value.
void store_index(GLenum type, uint8_t* p, uint32_t s) {
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE:   p[0] = static_cast<uint8_t>(s); break;
    case GL_UNSIGNED_SHORT: case GL_SHORT: store(p, static_cast<uint16_t>(s)); break;
    case GL_UNSIGNED_INT: case GL_INT:     store(p, s); break;
    case GL_FLOAT:                         store(p, static_cast<float>(s)); break;
    default: break;
    }
}
uint32_t to8(float v) { return static_cast<uint32_t>(clamp01(v) * 255.0f + 0.5f); }

} // namespace

bool px_valid(GLenum format, GLenum type) {
    const uint32_t n = format_comps(format);
    if (!n) return false;
    if (const Packed* pk = packed(type)) return pk->n == n && (n == 3 ? format == GL_RGB || format == GL_BGR : true);
    return type_bytes(type) != 0;
}

size_t px_bytes(GLenum format, GLenum type) {
    if (const Packed* pk = packed(type)) return pk->bytes;
    return static_cast<size_t>(format_comps(format)) * type_bytes(type);
}

// Unpacks one pixel to RGBA (section 3.6.4) and applies the pixel transfer scale and bias (section 3.6.5).
void px_unpack(GLenum format, GLenum type, const void* src, float rgba[4]) {
    const auto* p = static_cast<const uint8_t*>(src);
    const uint32_t n = format_comps(format);
    float c[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (const Packed* pk = packed(type)) {
        uint32_t v = pk->bytes == 1 ? p[0] : pk->bytes == 2 ? load<uint16_t>(p) : load<uint32_t>(p);
        uint32_t shift = pk->rev ? 0u : pk->bytes * 8u;
        for (uint32_t i = 0; i < pk->n; ++i) {
            const uint32_t b = pk->bits[i], mask = (1u << b) - 1u;
            if (!pk->rev) shift -= b;
            c[i] = static_cast<float>((v >> shift) & mask) / static_cast<float>(mask);
            if (pk->rev) shift += b;
        }
    } else {
        for (uint32_t i = 0; i < n; ++i) c[i] = component(type, p, i);
    }
    rgba[0] = rgba[1] = rgba[2] = 0.0f, rgba[3] = 1.0f;
    switch (format) {
    case GL_RED: case GL_LUMINANCE: case GL_DEPTH_COMPONENT: case GL_INTENSITY: rgba[0] = c[0]; break;
    case GL_GREEN: rgba[1] = c[0]; break;
    case GL_BLUE:  rgba[2] = c[0]; break;
    case GL_ALPHA: rgba[3] = c[0]; break;
    case GL_LUMINANCE_ALPHA: rgba[0] = c[0], rgba[3] = c[1]; break;
    case GL_RGB:  rgba[0] = c[0], rgba[1] = c[1], rgba[2] = c[2]; break;
    case GL_BGR:  rgba[0] = c[2], rgba[1] = c[1], rgba[2] = c[0]; break;
    case GL_RGBA: for (int i = 0; i < 4; ++i) rgba[i] = c[i]; break;
    case GL_BGRA: rgba[0] = c[2], rgba[1] = c[1], rgba[2] = c[0], rgba[3] = c[3]; break;
    default: break;
    }
    const GlContext& g = ctx();
    if (format == GL_DEPTH_COMPONENT) {
        rgba[0] = rgba[0] * g.depth_scale + g.depth_bias;
        return;
    }
    for (int i = 0; i < 4; ++i) rgba[i] = rgba[i] * g.px_scale[i] + g.px_bias[i];
}

// Packs one framebuffer pixel (section 4.3.2): RGBA colour, depth in v[0], or the stencil index in v[0].
void px_pack(GLenum format, GLenum type, const float v[4], void* dst) {
    auto* p = static_cast<uint8_t*>(dst);
    const GlContext& g = ctx();
    if (format == GL_STENCIL_INDEX) {
        int64_t s = static_cast<int64_t>(v[0]);
        s = g.index_shift >= 0 ? s << g.index_shift : s >> -g.index_shift;
        store_index(type, p, static_cast<uint32_t>(s + g.index_offset));
        return;
    }
    float c[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t n = 1;
    if (format == GL_DEPTH_COMPONENT) {
        c[0] = clamp01(v[0] * g.depth_scale + g.depth_bias);
    } else {
        float x[4];
        for (int i = 0; i < 4; ++i) x[i] = clamp01(v[i] * g.px_scale[i] + g.px_bias[i]);
        const float l = clamp01(x[0] + x[1] + x[2]); // luminance from RGB (Mesa _mesa_pack_rgba_span_float)
        switch (format) {
        case GL_RED:   c[0] = x[0]; break;
        case GL_GREEN: c[0] = x[1]; break;
        case GL_BLUE:  c[0] = x[2]; break;
        case GL_ALPHA: c[0] = x[3]; break;
        case GL_LUMINANCE: c[0] = l; break;
        case GL_LUMINANCE_ALPHA: c[0] = l, c[1] = x[3], n = 2; break;
        case GL_RGB:  c[0] = x[0], c[1] = x[1], c[2] = x[2], n = 3; break;
        case GL_BGR:  c[0] = x[2], c[1] = x[1], c[2] = x[0], n = 3; break;
        case GL_BGRA: c[0] = x[2], c[1] = x[1], c[2] = x[0], c[3] = x[3], n = 4; break;
        default:      for (int i = 0; i < 4; ++i) c[i] = x[i];
                      n = 4;
                      break;
        }
    }
    if (const Packed* pk = packed(type)) {
        uint32_t w = 0, shift = pk->rev ? 0u : pk->bytes * 8u;
        for (uint32_t i = 0; i < pk->n; ++i) {
            const uint32_t b = pk->bits[i], mask = (1u << b) - 1u;
            if (!pk->rev) shift -= b;
            w |= (static_cast<uint32_t>(c[i] * static_cast<float>(mask) + 0.5f) & mask) << shift;
            if (pk->rev) shift += b;
        }
        if (pk->bytes == 1) p[0] = static_cast<uint8_t>(w);
        else if (pk->bytes == 2) store(p, static_cast<uint16_t>(w));
        else store(p, w);
        return;
    }
    for (uint32_t i = 0; i < n; ++i) store_component(type, p, i, c[i]);
}

// Base internal format of a texture internalformat (GL 2.1 tables 3.15 - 3.17), GL_NONE if unknown.
GLenum base_internal_format(GLint f) {
    switch (f) {
    case 1: case GL_LUMINANCE: case GL_LUMINANCE4: case GL_LUMINANCE8: case GL_LUMINANCE12: case GL_LUMINANCE16:
    case GL_SLUMINANCE: case GL_SLUMINANCE8: case GL_COMPRESSED_LUMINANCE:
        return GL_LUMINANCE;
    case 2: case GL_LUMINANCE_ALPHA: case GL_LUMINANCE4_ALPHA4: case GL_LUMINANCE6_ALPHA2: case GL_LUMINANCE8_ALPHA8:
    case GL_LUMINANCE12_ALPHA4: case GL_LUMINANCE12_ALPHA12: case GL_LUMINANCE16_ALPHA16: case GL_SLUMINANCE_ALPHA:
    case GL_SLUMINANCE8_ALPHA8: case GL_COMPRESSED_LUMINANCE_ALPHA:
        return GL_LUMINANCE_ALPHA;
    case 3: case GL_RGB: case GL_R3_G3_B2: case GL_RGB4: case GL_RGB5: case GL_RGB8: case GL_RGB10: case GL_RGB12:
    case GL_RGB16: case GL_SRGB: case GL_SRGB8: case GL_COMPRESSED_RGB: case GL_COMPRESSED_SRGB:
        return GL_RGB;
    case 4: case GL_RGBA: case GL_RGBA2: case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA8: case GL_RGB10_A2:
    case GL_RGBA12: case GL_RGBA16: case GL_SRGB_ALPHA: case GL_SRGB8_ALPHA8: case GL_COMPRESSED_RGBA:
    case GL_COMPRESSED_SRGB_ALPHA:
        return GL_RGBA;
    case GL_ALPHA: case GL_ALPHA4: case GL_ALPHA8: case GL_ALPHA12: case GL_ALPHA16: case GL_COMPRESSED_ALPHA:
        return GL_ALPHA;
    case GL_INTENSITY: case GL_INTENSITY4: case GL_INTENSITY8: case GL_INTENSITY12: case GL_INTENSITY16:
    case GL_COMPRESSED_INTENSITY:
        return GL_INTENSITY;
    case GL_DEPTH_COMPONENT: case GL_DEPTH_COMPONENT16: case GL_DEPTH_COMPONENT24: case GL_DEPTH_COMPONENT32:
        return GL_DEPTH_COMPONENT;
    case GL_BGRA:
        return GL_RGBA;
    default:
        return GL_NONE;
    }
}

// Texel as stored A8R8G8B8: the base format's components (table 3.15) as sampled (table 3.23). The fixed-function
// copy keeps white colour in alpha textures, so the texture environment leaves the fragment colour unchanged.
uint32_t px_texel(GLenum format, GLenum type, const void* src, GLenum base, bool ff) {
    float c[4];
    px_unpack(format, type, src, c);
    uint32_t r = to8(c[0]), g = to8(c[1]), b = to8(c[2]), a = to8(c[3]);
    switch (base) {
    case GL_LUMINANCE: case GL_DEPTH_COMPONENT: g = b = r, a = 255u; break;
    case GL_LUMINANCE_ALPHA: g = b = r; break;
    case GL_INTENSITY: g = b = a = r; break;
    case GL_ALPHA: r = g = b = ff ? 255u : 0u; break;
    case GL_RGB: a = 255u; break;
    default: break;
    }
    return a << 24 | r << 16 | g << 8 | b;
}

} // namespace glint
