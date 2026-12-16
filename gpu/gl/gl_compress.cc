// S3TC compressed textures (GL 2.1 section 3.8.3, EXT_texture_compression_s3tc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Every compressed image keeps its blocks in client memory: they are what queries return, sub-images modify and
// re-created pipe textures load. The pipe samples the blocks, or decoded texels where it lacks the formats.

#include "gl/gl_int.h"
#include "core/util/bc.h"

namespace glint {

namespace {

using abi::PipeFmt;

// Formats of GL_COMPRESSED_TEXTURE_FORMATS: general purpose ones, so not DXT1 with its one-bit alpha
constexpr GLenum kQueryFormats[] = {GL_COMPRESSED_RGB_S3TC_DXT1_EXT, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT,
                                    GL_COMPRESSED_RGBA_S3TC_DXT5_EXT};

uint32_t blocks(uint32_t texels) { return (texels + 3u) / 4u; }
uint64_t comp_bytes(PipeFmt f, uint32_t w, uint32_t h) { return uint64_t{blocks(w)} * blocks(h) * gpu::bc::block_bytes(f); }

GlCompImage* find(uint32_t serial, uint32_t level, uint32_t face) {
    DynArray<GlCompImage>& v = ctx().comp_images;
    for (size_t i = 0; i < v.count; ++i)
        if (v[i].serial == serial && v[i].level == level && v[i].face == face) return &v[i];
    return nullptr;
}

void remove(GlCompImage& im) {
    DynArray<GlCompImage>& v = ctx().comp_images;
    usr::free(im.blocks);
    im = v[v.count - 1u];
    --v.count;
}

// Blocks covering the w x h texel rectangle at (x, y) of im, from a tight A8R8G8B8 image of that size. Blocks
// reaching over the image edge repeat the edge texels.
void encode(GlCompImage& im, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t* px) {
    const uint32_t bb = gpu::bc::block_bytes(im.fmt), stride = blocks(im.w) * bb;
    const bool punch = im.ifmt == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT || im.ifmt == GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT;
    for (uint32_t by = 0; by < blocks(h); ++by)
        for (uint32_t bx = 0; bx < blocks(w); ++bx) {
            uint8_t t[64];
            for (uint32_t i = 0; i < 16u; ++i) {
                const uint32_t tx = bx * 4u + i % 4u, ty = by * 4u + i / 4u;
                const uint32_t p = px[size_t{ty < h ? ty : h - 1u} * w + (tx < w ? tx : w - 1u)];
                t[4u * i] = static_cast<uint8_t>(p >> 16), t[4u * i + 1u] = static_cast<uint8_t>(p >> 8);
                t[4u * i + 2u] = static_cast<uint8_t>(p), t[4u * i + 3u] = static_cast<uint8_t>(p >> 24);
            }
            gpu::bc::encode(im.fmt, t, punch, im.blocks + size_t{y / 4u + by} * stride + size_t{x / 4u + bx} * bb);
        }
}

// Client image to tight A8R8G8B8 texels of the base format, with the unpack state
bool unpack(GLenum ifmt, uint32_t w, uint32_t h, GLenum format, GLenum type, const void* pixels, DynArray<uint32_t>& out) {
    const GlContext& g = ctx();
    if (!out.resize(size_t{w} * h)) return set_err(GL_OUT_OF_MEMORY), false;
    const size_t bpp = px_bytes(format, type), row_px = g.unpack_row_len ? g.unpack_row_len : w;
    const size_t align = g.unpack_align ? g.unpack_align : 1u, stride = (row_px * bpp + align - 1u) & ~(align - 1u);
    const auto* src = static_cast<const uint8_t*>(pixels) + g.unpack_skip_rows * stride + g.unpack_skip_px * bpp;
    const GLenum base = base_internal_format(static_cast<GLint>(ifmt));
    for (uint32_t y = 0; y < h; ++y) px_texels(format, type, src + y * stride, w, base, false, out.data + size_t{y} * w);
    return true;
}

// Takes over blocks as the image of (level, face)
void define(GlTexture& t, uint32_t k, uint32_t level, uint32_t face, GLenum ifmt, uint32_t w, uint32_t h, uint8_t* blk) {
    GlContext& g = ctx();
    flush_tris();
    tex_resolve(t);
    if (level == 0u) {
        t.base_fmt = base_internal_format(static_cast<GLint>(ifmt)), t.ifmt = ifmt;
        if (face < kCubeFaces) t.face_ifmt[face] = ifmt;
        if (k == kTgt2D && !tex_gem_alloc(t, w, h, 0u)) return usr::free(blk);
    }
    if (face < kCubeFaces) t.face_defined[face] &= ~(1u << level), cube_update(t);
    else t.pipe_defined &= ~(1u << level);
    if (level == 0u)
        glsl_tex_image(t, 0u, 0u, 0u, w, h, w, GL_BGRA, GL_UNSIGNED_BYTE, nullptr, true, false, face < kCubeFaces ? face : 0u);
    comp_drop(t.serial, level, face);
    const size_t n = g.comp_images.count;
    if (!g.comp_images.resize(n + 1u)) return usr::free(blk), set_err(GL_OUT_OF_MEMORY);
    g.comp_images[n] = GlCompImage{t.serial, level, face, w, h, ifmt, comp_fmt(static_cast<GLint>(ifmt)), blk};
    glsl_comp_load(t, g.comp_images[n]);
    if (level == 0u) t.pipe_stale = 0u;
}

// After images changed: the fixed-function copy where it is sampled, automatic mipmaps, dependent state
void changed(GlTexture& t, uint32_t k, uint32_t level, uint32_t face) {
    GlContext& g = ctx();
    if (k == kTgt2D && t.gem_handle) {
        const GlCompImage* im = comp_find(t, level, face);
        DynArray<uint32_t> px{};
        if (tex_pipe_primary(t)) t.gem_stale = true;
        else if (im && comp_decode(*im, 0u, 0u, im->w, im->h, px))
            with_packed_transfer([&] { tex_gem_write(t, level, 0u, 0u, im->w, im->h, GL_BGRA, GL_UNSIGNED_BYTE, px.data); });
        px.release();
        if (level) t.has_mips = true;
    }
    if (level == 0u && t.auto_mips) tex_gen_mips(t);
    g.state_dirty = true;
    tex_changed(t);
}

GlTexture* bound(uint32_t k) {
    GlContext& g = ctx();
    GlTexture* t = ensure_tex(g, g.tex_units[g.active_tex_unit].bound[k]);
    if (!t) set_err(GL_OUT_OF_MEMORY);
    return t;
}

// 2D and cube map face targets hold S3TC images; kTgtCount for others
uint32_t comp_target(GLenum target, uint32_t& face) {
    face = cube_face(target);
    return face < kCubeFaces ? kTgtCube : target == GL_TEXTURE_2D ? kTgt2D : kTgtCount;
}

// Offsets on block boundaries, sizes of whole blocks or up to the image edge
bool block_rect(const GlCompImage& im, GLint x, GLint y, GLsizei w, GLsizei h) {
    if (x < 0 || y < 0 || w < 0 || h < 0 || int64_t{x} + w > im.w || int64_t{y} + h > im.h)
        return set_err(GL_INVALID_VALUE), false;
    if ((x & 3) || (y & 3) || ((w & 3) && x + w != static_cast<GLint>(im.w)) || ((h & 3) && y + h != static_cast<GLint>(im.h)))
        return set_err(GL_INVALID_OPERATION), false;
    return true;
}

} // namespace

abi::PipeFmt comp_fmt(GLint ifmt) {
    if (!ctx().glsl) return PipeFmt::kNone;
    switch (ifmt) {
    case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: return PipeFmt::kBc1Unorm;
    case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: return PipeFmt::kBc2Unorm;
    case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: return PipeFmt::kBc3Unorm;
    case GL_COMPRESSED_SRGB_S3TC_DXT1_EXT: case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT: return srgb_ok() ? PipeFmt::kBc1Srgb : PipeFmt::kBc1Unorm;
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT: return srgb_ok() ? PipeFmt::kBc2Srgb : PipeFmt::kBc2Unorm;
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT: return srgb_ok() ? PipeFmt::kBc3Srgb : PipeFmt::kBc3Unorm;
    default: return PipeFmt::kNone;
    }
}

uint32_t comp_query_formats(GLint* out) {
    if (!ctx().glsl) return 0u;
    uint32_t n = 0;
    for (GLenum f : kQueryFormats) {
        if (out) out[n] = static_cast<GLint>(f);
        ++n;
    }
    return n;
}

const GlCompImage* comp_find(const GlTexture& t, uint32_t level, uint32_t face) { return find(t.serial, level, face); }

uint32_t comp_size(const GlCompImage& im) { return static_cast<uint32_t>(comp_bytes(im.fmt, im.w, im.h)); }

void comp_drop(uint32_t serial, uint32_t level, uint32_t face) {
    if (GlCompImage* im = find(serial, level, face)) remove(*im);
}

void comp_drop_all(uint32_t serial) {
    DynArray<GlCompImage>& v = ctx().comp_images;
    for (size_t i = 0; i < v.count;)
        if (v[i].serial == serial) remove(v[i]);
        else ++i;
}

void comp_release() {
    DynArray<GlCompImage>& v = ctx().comp_images;
    for (size_t i = 0; i < v.count; ++i) usr::free(v[i].blocks);
    v.release();
}

bool comp_decode(const GlCompImage& im, uint32_t x, uint32_t y, uint32_t w, uint32_t h, DynArray<uint32_t>& out) {
    if (!out.resize(size_t{w} * h)) return set_err(GL_OUT_OF_MEMORY), false;
    const uint32_t bb = gpu::bc::block_bytes(im.fmt), stride = blocks(im.w) * bb;
    for (uint32_t by = y / 4u; by * 4u < y + h; ++by)
        for (uint32_t bx = x / 4u; bx * 4u < x + w; ++bx) {
            uint8_t t[64];
            gpu::bc::decode(im.fmt, im.blocks + size_t{by} * stride + size_t{bx} * bb, t);
            for (uint32_t i = 0; i < 16u; ++i) {
                const uint32_t tx = bx * 4u + i % 4u, ty = by * 4u + i / 4u;
                if (tx < x || ty < y || tx >= x + w || ty >= y + h) continue;
                out[size_t{ty - y} * w + (tx - x)] = uint32_t{t[4u * i + 3u]} << 24 | uint32_t{t[4u * i]} << 16 |
                                                     uint32_t{t[4u * i + 1u]} << 8 | t[4u * i + 2u];
            }
        }
    return true;
}

void comp_tex_image(GlTexture& t, uint32_t k, uint32_t face, uint32_t level, GLenum ifmt, uint32_t w, uint32_t h,
                    GLenum format, GLenum type, const void* pixels) {
    GlCompImage im{0u, level, face, w, h, ifmt, comp_fmt(static_cast<GLint>(ifmt)), nullptr};
    const size_t n = comp_size(im);
    DynArray<uint32_t> px{};
    if (pixels && !unpack(ifmt, w, h, format, type, pixels, px)) return px.release();
    if (!(im.blocks = static_cast<uint8_t*>(usr::malloc(n)))) return px.release(), set_err(GL_OUT_OF_MEMORY);
    if (pixels) encode(im, 0u, 0u, w, h, px.data);
    else __builtin_memset(im.blocks, 0, n);
    px.release();
    define(t, k, level, face, ifmt, w, h, im.blocks);
    changed(t, k, level, face);
}

void comp_tex_sub_image(GlTexture& t, uint32_t k, uint32_t face, uint32_t level, GLint x, GLint y, GLsizei w, GLsizei h,
                        GLenum format, GLenum type, const void* pixels) {
    GlCompImage* im = find(t.serial, level, face);
    if (!im || !block_rect(*im, x, y, w, h) || !pixels || !w || !h) return;
    const uint32_t ux = static_cast<uint32_t>(x), uy = static_cast<uint32_t>(y);
    const uint32_t uw = static_cast<uint32_t>(w), uh = static_cast<uint32_t>(h);
    DynArray<uint32_t> px{};
    if (unpack(im->ifmt, uw, uh, format, type, pixels, px)) {
        flush_tris();
        encode(*im, ux, uy, uw, uh, px.data);
        glsl_comp_upload(t, *im, ux, uy, uw, uh);
        changed(t, k, level, face);
    }
    px.release();
}

// The framebuffer rectangle is read back and compressed
void comp_copy_sub_image(GlTexture& t, uint32_t k, uint32_t face, uint32_t level, GLint xoff, GLint yoff, GLint x, GLint y,
                         GLsizei w, GLsizei h) {
    const GlCompImage* im = find(t.serial, level, face);
    if (!im || !fb_read_ok() || !block_rect(*im, xoff, yoff, w, h) || !w || !h) return;
    DynArray<uint32_t> px{};
    if (!px.resize(static_cast<size_t>(w) * static_cast<size_t>(h))) return set_err(GL_OUT_OF_MEMORY);
    raw_read(x, y, w, h, GL_BGRA, GL_UNSIGNED_BYTE, px.data);
    with_packed_transfer([&] {
        comp_tex_sub_image(t, k, face, level, xoff, yoff, w, h, GL_BGRA, GL_UNSIGNED_BYTE, px.data);
    });
    px.release();
}

// Each level a 2x2 box reduction of the decoded one above, compressed again
void comp_gen_mips(GlTexture& t) {
    const bool cube = t.target == GL_TEXTURE_CUBE_MAP;
    for (uint32_t f = cube ? 0u : kCubeFaces; f < (cube ? kCubeFaces : kCubeFaces + 1u); ++f) {
        const GlCompImage* base = comp_find(t, 0u, f);
        if (!base) continue;
        const GLenum ifmt = base->ifmt;
        uint32_t w = base->w, h = base->h;
        DynArray<uint32_t> px{};
        if (!comp_decode(*base, 0u, 0u, w, h, px)) return px.release();
        for (uint32_t l = 1; w > 1u || h > 1u; ++l) {
            const uint32_t nw = w > 1u ? w / 2u : 1u, nh = h > 1u ? h / 2u : 1u, sx = w > 1u ? 1u : 0u, sy = h > 1u ? 1u : 0u;
            for (uint32_t y = 0; y < nh; ++y)
                for (uint32_t x = 0; x < nw; ++x) {
                    // In place: the destination never passes the source texels still to be read
                    const uint32_t* a = px.data + (size_t{y} << sy) * w + (size_t{x} << sx);
                    const uint32_t p[4] = {a[0], a[sx], a[size_t{sy} * w], a[size_t{sy} * w + sx]};
                    uint32_t o = 0u;
                    for (uint32_t s = 0; s < 32u; s += 8u) {
                        uint32_t sum = 2u;
                        for (uint32_t q : p) sum += q >> s & 0xffu;
                        o |= sum / 4u << s;
                    }
                    px[size_t{y} * nw + x] = o;
                }
            w = nw, h = nh;
            GlCompImage im{0u, l, f, w, h, ifmt, comp_fmt(static_cast<GLint>(ifmt)), nullptr};
            if (!(im.blocks = static_cast<uint8_t*>(usr::malloc(comp_size(im))))) return px.release(), set_err(GL_OUT_OF_MEMORY);
            encode(im, 0u, 0u, w, h, px.data);
            define(t, cube ? kTgtCube : kTgt2D, l, f, ifmt, w, h, im.blocks);
        }
        px.release();
    }
    if (!cube) t.gem_stale = tex_pipe_primary(t);
}

} // namespace glint

using namespace glint;

extern "C" {

void glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height,
                            GLint border, GLsizei imageSize, const void* data) {
    const bool proxy = target == GL_PROXY_TEXTURE_2D || target == GL_PROXY_TEXTURE_CUBE_MAP;
    if (imageSize < 0) return set_err(GL_INVALID_VALUE);
    if (proxy) {
        if (begin_reject()) return;
        if (comp_fmt(static_cast<GLint>(internalformat)) == PipeFmt::kNone) return set_err(GL_INVALID_ENUM);
        return (void)tex_image_args(proxy_tgt(target), true, level, static_cast<GLint>(internalformat), width, height, 1,
                                    border, GL_RGBA, GL_UNSIGNED_BYTE);
    }
    UnpackSource us(static_cast<uint64_t>(imageSize), 1u, data);
    if (!us.ok) return;
    if (gl_compile_data(data, static_cast<size_t>(imageSize), [=](const void* d_) {
            glCompressedTexImage2D(target, level, internalformat, width, height, border, imageSize, d_); }))
        return;
    if (begin_reject()) return;
    uint32_t face;
    const uint32_t k = comp_target(target, face);
    const PipeFmt f = comp_fmt(static_cast<GLint>(internalformat));
    if (k == kTgtCount || f == PipeFmt::kNone) return set_err(GL_INVALID_ENUM);
    if (border) return set_err(GL_INVALID_VALUE);
    if (!tex_image_args(k, false, level, static_cast<GLint>(internalformat), width, height, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE))
        return;
    const uint32_t w = static_cast<uint32_t>(width), h = static_cast<uint32_t>(height);
    if (static_cast<uint64_t>(imageSize) != comp_bytes(f, w, h)) return set_err(GL_INVALID_VALUE);
    GlTexture* t = bound(k);
    if (!t || !ctx().ready || !w || !h) return;
    auto* blk = static_cast<uint8_t*>(usr::malloc(static_cast<size_t>(imageSize)));
    if (!blk) return set_err(GL_OUT_OF_MEMORY);
    if (data) __builtin_memcpy(blk, data, static_cast<size_t>(imageSize));
    else __builtin_memset(blk, 0, static_cast<size_t>(imageSize));
    const uint32_t l = static_cast<uint32_t>(level);
    define(*t, k, l, face, internalformat, w, h, blk);
    changed(*t, k, l, face);
}

void glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height,
                               GLenum format, GLsizei imageSize, const void* data) {
    if (imageSize < 0) return set_err(GL_INVALID_VALUE);
    UnpackSource us(static_cast<uint64_t>(imageSize), 1u, data);
    if (!us.ok) return;
    if (gl_compile_data(data, static_cast<size_t>(imageSize), [=](const void* d_) {
            glCompressedTexSubImage2D(target, level, xoffset, yoffset, width, height, format, imageSize, d_); }))
        return;
    if (begin_reject()) return;
    uint32_t face;
    const uint32_t k = comp_target(target, face);
    const PipeFmt f = comp_fmt(static_cast<GLint>(format));
    if (k == kTgtCount || f == PipeFmt::kNone) return set_err(GL_INVALID_ENUM);
    if (level < 0 || level >= 32) return set_err(GL_INVALID_VALUE);
    GlTexture* t = bound(k);
    if (!t) return;
    const uint32_t l = static_cast<uint32_t>(level);
    GlCompImage* im = find(t->serial, l, face);
    if (!im || im->ifmt != format) return set_err(GL_INVALID_OPERATION);
    if (!block_rect(*im, xoffset, yoffset, width, height)) return;
    const uint32_t x = static_cast<uint32_t>(xoffset), y = static_cast<uint32_t>(yoffset);
    const uint32_t w = static_cast<uint32_t>(width), h = static_cast<uint32_t>(height);
    if (static_cast<uint64_t>(imageSize) != comp_bytes(f, w, h)) return set_err(GL_INVALID_VALUE);
    if (!data || !w || !h) return;
    flush_tris();
    const uint32_t bb = gpu::bc::block_bytes(f), stride = blocks(im->w) * bb, row = blocks(w) * bb;
    for (uint32_t r = 0; r < blocks(h); ++r)
        __builtin_memcpy(im->blocks + size_t{y / 4u + r} * stride + size_t{x / 4u} * bb,
                         static_cast<const uint8_t*>(data) + size_t{r} * row, row);
    glsl_comp_upload(*t, *im, x, y, w, h);
    changed(*t, k, l, face);
}

// No 1D or 3D format exists: S3TC blocks are two-dimensional
void glCompressedTexImage1D(GLenum, GLint, GLenum, GLsizei, GLint, GLsizei, const void*) {
    if (!begin_reject()) set_err(GL_INVALID_ENUM);
}
void glCompressedTexImage3D(GLenum, GLint, GLenum, GLsizei, GLsizei, GLsizei, GLint, GLsizei, const void*) {
    if (!begin_reject()) set_err(GL_INVALID_ENUM);
}
void glCompressedTexSubImage1D(GLenum, GLint, GLint, GLsizei, GLenum, GLsizei, const void*) {
    if (!begin_reject()) set_err(GL_INVALID_ENUM);
}
void glCompressedTexSubImage3D(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLsizei, const void*) {
    if (!begin_reject()) set_err(GL_INVALID_ENUM);
}

void glGetCompressedTexImage(GLenum target, GLint level, void* img) {
    if (begin_reject()) return;
    const GlContext& g = ctx();
    const uint32_t face = cube_face(target), k = face < kCubeFaces ? kTgtCube : tex_tgt(target);
    if (k == kTgtCount || target == GL_TEXTURE_CUBE_MAP) return set_err(GL_INVALID_ENUM);
    if (level < 0 || level >= static_cast<GLint>(abi::kMaxTexLevels)) return set_err(GL_INVALID_VALUE);
    const GlTexture* t = find_tex(g, g.tex_units[g.active_tex_unit].bound[k]);
    const GlCompImage* im = t ? comp_find(*t, static_cast<uint32_t>(level), face) : nullptr;
    if (!im) return set_err(GL_INVALID_OPERATION);
    const void* p = img;
    if (!px_buffer_range(true, comp_size(*im), 1u, p) || !p) return;
    __builtin_memcpy(const_cast<void*>(p), im->blocks, comp_size(*im));
    px_buffer_written();
}

} // extern "C"
