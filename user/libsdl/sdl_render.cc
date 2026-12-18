// SDL2 renderer on the 2D commands of gpu-srv: textures, copies with scaling and blending, fills, present
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "SDL/SDL.h"
#include "../common/drm2d.h"
#include "libc/stdlib.h"
#include "libc/string.h"

namespace {

using abi::CompOp;
using abi::Fmt2d;
using abi::GpuCmdOp;

struct Placed {};

struct FormatMap {
    Uint32 sdl;
    Fmt2d fmt;
};
constexpr FormatMap kFormats[] = {
    {SDL_PIXELFORMAT_ARGB8888, Fmt2d::kArgb8888}, {SDL_PIXELFORMAT_RGB888, Fmt2d::kXrgb8888},
    {SDL_PIXELFORMAT_ABGR8888, Fmt2d::kAbgr8888}, {SDL_PIXELFORMAT_RGB565, Fmt2d::kRgb565},
    {SDL_PIXELFORMAT_RGB24, Fmt2d::kBgr888}, // bytes R, G, B
};
constexpr Uint32 kFormatCount = sizeof(kFormats) / sizeof(kFormats[0]);
constexpr int kMaxSize = 16384;

alignas(4096) abi::IoRing g_render_ring;

Uint32 argb(Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    return static_cast<Uint32>(a) << 24 | static_cast<Uint32>(r) << 16 | static_cast<Uint32>(g) << 8 | b;
}

bool blend_op(SDL_BlendMode m, CompOp& op) {
    if (m == SDL_BLENDMODE_NONE) return op = CompOp::kSrc, true;
    if (m == SDL_BLENDMODE_BLEND) return op = CompOp::kOver, true;
    if (m == SDL_BLENDMODE_ADD) return op = CompOp::kAdd, true;
    return false;
}

// The part of r (nullptr: everything) inside a w x h area.
SDL_Rect clipped(const SDL_Rect* r, int w, int h) {
    if (!r) return {0, 0, w, h};
    const int64_t x0 = r->x > 0 ? r->x : 0, y0 = r->y > 0 ? r->y : 0;
    const int64_t right = static_cast<int64_t>(r->x) + r->w, bottom = static_cast<int64_t>(r->y) + r->h;
    const int64_t x1 = right < w ? right : w, y1 = bottom < h ? bottom : h;
    if (x1 <= x0 || y1 <= y0) return {0, 0, 0, 0};
    return {static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1 - x0), static_cast<int>(y1 - y0)};
}

} // namespace

inline void* operator new(size_t, void* p, Placed) noexcept { return p; }

struct SDL_Texture {
    SDL_Renderer* ren;
    SDL_Texture* next;
    Uint32 handle;
    Fmt2d fmt;
    Uint32 bytes; // per pixel
    int w, h;
    uint8_t* pixels; // what the client wrote through SDL_LockTexture, allocated by the first lock
    SDL_Rect locked;
    SDL_BlendMode blend;
    SDL_ScaleMode scale;
    Uint32 mod; // 0xAARRGGBB
};

struct SDL_Renderer {
    usr::Drm2d drm{g_render_ring};
    Uint32 flags = 0;
    Uint32 back = 0; // frame under construction, shown by SDL_RenderPresent
    Uint32 back_buf[2] = {0, 0};
    uint32_t cur_buf = 0;
    bool can_flip = false;
    Uint32 color = 0xff000000u;
    SDL_BlendMode blend = SDL_BLENDMODE_NONE;
    SDL_Texture* textures = nullptr;

    // A composite command on the back surface with one rectangle; source words follow.
    bool begin(Uint32 src, CompOp op, Uint32 comp_flags, Uint32 rgba, const SDL_Rect& d) {
        if (drm.room() < 64 && drm.submit() != 0) return false;
        drm.begin(GpuCmdOp::kComposite);
        drm.put(back, src, abi::kPipeNone, static_cast<Uint32>(op), comp_flags, 0u, rgba, 0u, 0u, drm.width, drm.height);
        drm.put(static_cast<Uint32>(d.x), d.y, d.w, d.h);
        return true;
    }
};

namespace {

// Sends rows of client pixels, which have the byte order of the CPU, to the surface.
bool upload(SDL_Texture& t, const SDL_Rect& r, const uint8_t* rows, size_t pitch) {
    const auto x = static_cast<uint32_t>(r.x), y = static_cast<uint32_t>(r.y), w = static_cast<uint32_t>(r.w),
               h = static_cast<uint32_t>(r.h);
    usr::Drm2d& drm = t.ren->drm;
    if (!abi::is_big_endian() || t.bytes == 3) return drm.write(t.handle, t.fmt, x, y, w, h, rows, static_cast<uint32_t>(pitch));
    auto* line = static_cast<uint8_t*>(malloc(size_t{w} * t.bytes));
    bool ok = line != nullptr;
    for (uint32_t i = 0; ok && i < h; ++i, rows += pitch) {
        for (size_t b = 0; b < size_t{w} * t.bytes; ++b) line[b] = rows[b ^ (t.bytes - 1)];
        ok = drm.write(t.handle, t.fmt, x, y + i, w, 1, line, w * t.bytes);
    }
    free(line);
    return ok;
}

} // namespace

extern "C" {

void SDL_DestroyTexture(SDL_Texture* texture) {
    if (!texture) return;
    SDL_Renderer& r = *texture->ren;
    SDL_Texture** at = &r.textures;
    while (*at && *at != texture) at = &(*at)->next;
    if (*at) *at = texture->next;
    (void)r.drm.submit(); // queued copies still read it
    r.drm.destroy(texture->handle);
    free(texture->pixels);
    free(texture);
}

void SDL_DestroyRenderer(SDL_Renderer* renderer) {
    if (!renderer) return;
    while (renderer->textures) SDL_DestroyTexture(renderer->textures);
    (void)renderer->drm.submit();
    if (renderer->can_flip) {
        renderer->drm.destroy(renderer->back_buf[0]);
        renderer->drm.destroy(renderer->back_buf[1]);
    } else {
        renderer->drm.destroy(renderer->back);
    }
    renderer->~SDL_Renderer();
    free(renderer);
}

SDL_Renderer* SDL_CreateRenderer(SDL_Window* /*window*/, int /*index*/, Uint32 flags) {
    static bool ring_ready = false;
    if (!ring_ready) usr::ring_init(g_render_ring), ring_ready = true;
    void* mem = malloc(sizeof(SDL_Renderer));
    if (!mem) return nullptr;
    auto* r = new (mem, Placed{}) SDL_Renderer;
    if (r->drm.open() && (r->drm.caps & abi::kDrmCapComposite) != 0u) {
        if ((r->drm.caps & abi::kDrmCapHwScanout) != 0u) {
            r->back_buf[0] = r->drm.create(Fmt2d::kXrgb8888, r->drm.width, r->drm.height, 0u, abi::kGemFlagVram);
            r->back_buf[1] = r->back_buf[0] ? r->drm.create(Fmt2d::kXrgb8888, r->drm.width, r->drm.height, 0u, abi::kGemFlagVram) : 0u;
            if (r->back_buf[0] && r->back_buf[1]) {
                r->can_flip = true;
                r->back = r->back_buf[0];
            } else {
                r->drm.destroy(r->back_buf[0]);
                r->back_buf[0] = r->back_buf[1] = 0u;
            }
        }
        if (!r->back) r->back = r->drm.create(Fmt2d::kXrgb8888, r->drm.width, r->drm.height);
    }
    if (!r->back) {
        SDL_DestroyRenderer(r);
        return nullptr;
    }
    r->flags = (flags & SDL_RENDERER_PRESENTVSYNC) |
               ((r->drm.caps & abi::kDrmCapCompositeHw) != 0u ? SDL_RENDERER_ACCELERATED : SDL_RENDERER_SOFTWARE);
    (void)SDL_RenderClear(r);
    return r;
}

int SDL_GetRendererInfo(SDL_Renderer* renderer, SDL_RendererInfo* info) {
    if (!renderer || !info) return -1;
    memset(info, 0, sizeof(*info));
    info->name = "krnl-drm";
    info->flags = renderer->flags;
    info->num_texture_formats = kFormatCount;
    for (Uint32 i = 0; i < kFormatCount; ++i) info->texture_formats[i] = kFormats[i].sdl;
    info->max_texture_width = kMaxSize;
    info->max_texture_height = kMaxSize;
    return 0;
}

int SDL_GetRendererOutputSize(SDL_Renderer* renderer, int* w, int* h) {
    if (!renderer) return -1;
    if (w) *w = static_cast<int>(renderer->drm.width);
    if (h) *h = static_cast<int>(renderer->drm.height);
    return 0;
}

SDL_Texture* SDL_CreateTexture(SDL_Renderer* renderer, Uint32 format, int /*access*/, int w, int h) {
    if (!renderer || w < 1 || h < 1 || w > kMaxSize || h > kMaxSize) return nullptr;
    Fmt2d fmt = Fmt2d::kNative;
    for (Uint32 i = 0; i < kFormatCount; ++i)
        if (kFormats[i].sdl == format) fmt = kFormats[i].fmt;
    if (fmt == Fmt2d::kNative) return nullptr;
    auto* t = static_cast<SDL_Texture*>(calloc(1, sizeof(SDL_Texture)));
    if (!t) return nullptr;
    (void)renderer->drm.submit(); // requests share the buffer of the queued commands
    t->handle = renderer->drm.create(fmt, static_cast<Uint32>(w), static_cast<Uint32>(h));
    if (!t->handle) {
        free(t);
        return nullptr;
    }
    t->ren = renderer, t->fmt = fmt, t->bytes = usr::fmt2d_bits(fmt) / 8, t->w = w, t->h = h;
    t->blend = SDL_BLENDMODE_NONE, t->scale = SDL_ScaleModeNearest, t->mod = 0xffffffffu;
    t->next = renderer->textures, renderer->textures = t;
    return t;
}

int SDL_LockTexture(SDL_Texture* texture, const SDL_Rect* rect, void** pixels, int* pitch) {
    if (!texture || !pixels || !pitch) return -1;
    const SDL_Rect r = clipped(rect, texture->w, texture->h);
    if (!r.w || (rect && (r.w != rect->w || r.h != rect->h))) return -1;
    const size_t row = static_cast<size_t>(texture->w) * texture->bytes;
    if (!texture->pixels) texture->pixels = static_cast<uint8_t*>(calloc(static_cast<size_t>(texture->h), row));
    if (!texture->pixels) return -1;
    texture->locked = r;
    *pixels = texture->pixels + static_cast<size_t>(r.y) * row + static_cast<size_t>(r.x) * texture->bytes;
    *pitch = static_cast<int>(row);
    return 0;
}

void SDL_UnlockTexture(SDL_Texture* texture) {
    if (!texture || !texture->locked.w) return;
    const SDL_Rect r = texture->locked;
    const size_t row = static_cast<size_t>(texture->w) * texture->bytes;
    (void)upload(*texture, r, texture->pixels + static_cast<size_t>(r.y) * row + static_cast<size_t>(r.x) * texture->bytes, row);
    texture->locked = {0, 0, 0, 0};
}

int SDL_UpdateTexture(SDL_Texture* texture, const SDL_Rect* rect, const void* pixels, int pitch) {
    if (!texture || !pixels || pitch < 0) return -1;
    const SDL_Rect r = clipped(rect, texture->w, texture->h);
    if (!r.w || (rect && (r.w != rect->w || r.h != rect->h))) return -1;
    const auto* src = static_cast<const uint8_t*>(pixels);
    const size_t row = static_cast<size_t>(texture->w) * texture->bytes, from = static_cast<size_t>(pitch);
    for (int y = 0; texture->pixels && y < r.h; ++y)
        memcpy(texture->pixels + static_cast<size_t>(r.y + y) * row + static_cast<size_t>(r.x) * texture->bytes,
               src + static_cast<size_t>(y) * from, static_cast<size_t>(r.w) * texture->bytes);
    return upload(*texture, r, src, from) ? 0 : -1;
}

int SDL_SetTextureBlendMode(SDL_Texture* texture, SDL_BlendMode mode) {
    CompOp op;
    if (!texture || !blend_op(mode, op)) return -1;
    texture->blend = mode;
    return 0;
}

int SDL_SetTextureScaleMode(SDL_Texture* texture, SDL_ScaleMode mode) {
    if (!texture) return -1;
    texture->scale = mode;
    return 0;
}

int SDL_SetTextureAlphaMod(SDL_Texture* texture, Uint8 alpha) {
    if (!texture) return -1;
    texture->mod = (texture->mod & 0x00ffffffu) | static_cast<Uint32>(alpha) << 24;
    return 0;
}

int SDL_SetTextureColorMod(SDL_Texture* texture, Uint8 r, Uint8 g, Uint8 b) {
    if (!texture) return -1;
    texture->mod = (texture->mod & 0xff000000u) | argb(r, g, b, 0);
    return 0;
}

int SDL_SetRenderDrawColor(SDL_Renderer* renderer, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (!renderer) return -1;
    renderer->color = argb(r, g, b, a);
    return 0;
}

int SDL_SetRenderDrawBlendMode(SDL_Renderer* renderer, SDL_BlendMode mode) {
    CompOp op;
    if (!renderer || !blend_op(mode, op)) return -1;
    renderer->blend = mode;
    return 0;
}

int SDL_RenderClear(SDL_Renderer* renderer) {
    if (!renderer) return -1;
    if (renderer->drm.room() < 64 && renderer->drm.submit() != 0) return -1;
    renderer->drm.begin(GpuCmdOp::kFillRect);
    renderer->drm.put(renderer->back, 0u, 0u, renderer->drm.width, renderer->drm.height, renderer->color & 0x00ffffffu);
    renderer->drm.end();
    return 0;
}

int SDL_RenderFillRect(SDL_Renderer* renderer, const SDL_Rect* rect) {
    if (!renderer) return -1;
    const SDL_Rect d = clipped(rect, static_cast<int>(renderer->drm.width), static_cast<int>(renderer->drm.height));
    if (!d.w) return 0;
    CompOp op = CompOp::kSrc;
    (void)blend_op(renderer->blend, op);
    const bool opaque = op == CompOp::kSrc; // the colour replaces the pixels whatever its alpha
    if (!renderer->begin(abi::kPipeNone, op, abi::kCompStraight, opaque ? renderer->color | 0xff000000u : renderer->color, d))
        return -1;
    renderer->drm.end();
    return 0;
}

int SDL_RenderCopy(SDL_Renderer* renderer, SDL_Texture* texture, const SDL_Rect* srcrect, const SDL_Rect* dstrect) {
    if (!renderer || !texture || texture->ren != renderer) return -1;
    const SDL_Rect s = clipped(srcrect, texture->w, texture->h);
    const SDL_Rect d = dstrect ? *dstrect : clipped(nullptr, static_cast<int>(renderer->drm.width), static_cast<int>(renderer->drm.height));
    if (!s.w || d.w <= 0 || d.h <= 0) return 0;
    CompOp op = CompOp::kSrc;
    (void)blend_op(texture->blend, op);
    const bool opaque = op == CompOp::kSrc; // alpha has no effect without blending
    const Uint32 flags = (opaque ? 0u : abi::kCompStraight) | (texture->scale == SDL_ScaleModeNearest ? 0u : abi::kCompLinear);
    if (!renderer->begin(texture->handle, op, flags, opaque ? texture->mod | 0xff000000u : texture->mod, d)) return -1;
    renderer->drm.put(static_cast<Uint32>(s.x), s.y, s.w, s.h);
    renderer->drm.end();
    return 0;
}

int SDL_RenderReadPixels(SDL_Renderer* renderer, const SDL_Rect* rect, Uint32 format, void* pixels, int pitch) {
    if (!renderer || !pixels || pitch < 0 || (format && format != SDL_PIXELFORMAT_RGB888 && format != SDL_PIXELFORMAT_ARGB8888)) return -1;
    const SDL_Rect r = clipped(rect, static_cast<int>(renderer->drm.width), static_cast<int>(renderer->drm.height));
    if (!r.w || (rect && (r.w != rect->w || r.h != rect->h))) return -1;
    if (!renderer->drm.read(renderer->back, Fmt2d::kXrgb8888, static_cast<Uint32>(r.x), static_cast<Uint32>(r.y),
                            static_cast<Uint32>(r.w), static_cast<Uint32>(r.h), pixels, static_cast<Uint32>(pitch)))
        return -1;
    for (int y = 0; y < r.h; ++y) {
        uint8_t* row = static_cast<uint8_t*>(pixels) + static_cast<size_t>(y) * static_cast<size_t>(pitch);
        for (int x = 0; x < r.w; ++x) {
            uint32_t v;
            memcpy(&v, row + static_cast<size_t>(x) * 4, 4);
            v = abi::le32_to_cpu(v) | 0xff000000u;
            memcpy(row + static_cast<size_t>(x) * 4, &v, 4);
        }
    }
    return 0;
}

void SDL_RenderPresent(SDL_Renderer* renderer) {
    if (!renderer) return;
    usr::Drm2d& drm = renderer->drm;
    if (drm.room() < 64) (void)drm.submit();
    const uint32_t vsync = (renderer->flags & SDL_RENDERER_PRESENTVSYNC) != 0u ? abi::kPageFlipFlagVsync : 0u;
    if (renderer->can_flip) {
        drm.begin(GpuCmdOp::kPresent);
        drm.put(renderer->back, 0u, 0u, drm.width, drm.height, vsync);
        drm.end();
        (void)drm.submit();
        renderer->cur_buf ^= 1u;
        renderer->back = renderer->back_buf[renderer->cur_buf];
        return;
    }
    drm.begin(GpuCmdOp::kBlit2d);
    drm.put(abi::kDrmHandleScanout, renderer->back, 0u, 0u, 0u, 0u, drm.width, drm.height);
    drm.end();
    drm.begin(GpuCmdOp::kPresent);
    drm.put(abi::kDrmHandleScanout, 0u, 0u, drm.width, drm.height, vsync);
    drm.end();
    (void)drm.submit();
}

} // extern "C"
