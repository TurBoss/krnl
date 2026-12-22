// sis-300: triangles and quad clears of the SiS 6326 3D engine: sorted vertices, the span direction, Z16 only
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sis-300/state.h"

namespace fb::sis300 {

namespace {

// Destination reading operations with alpha buffer writes lock up the engine (sis6326_rop_skips_dst)
bool rop_reads_dst(uint32_t dstset) {
    const uint32_t rop = dstset >> 24 & 0xf;
    return rop != 0x0 && rop != 0x3 && rop != 0xc && rop != 0xf;
}

void emit_ctx6326(SisDev* d, const Draw6326& c) {
    if (!d->ctx_valid || __builtin_memcmp(c.r, d->has6326.r, sizeof c.r)) {
        // Mode sets through the VGA BIOS clear SR39 and the queue split
        sis_enable_3d_6326(d);
        for (uint32_t i = 0; i < kCtx6326Regs; ++i) sis_out(d, kCtx6326Addr[i], c.r[i]);
        __builtin_memcpy(d->has6326.r, c.r, sizeof c.r);
        d->ctx_valid = true;
    }
    if (c.textured) {
        const Tex6326& t = c.tex;
        sis_out(d, k6TexSet, t.set | k6TexClearCache);
        sis_out(d, k6TexSet, t.set);
        sis_out(d, k6TexBlend, t.blend);
        sis_out(d, k6TransHigh, 0);
        sis_out(d, k6TexSize, t.size);
        sis_out(d, k6TexColor0, 0), sis_out(d, k6TexColor1, 0);
        sis_out(d, k6TexLum, t.lum);
        sis_out(d, k6TexBorder, t.border);
        for (uint32_t i = 0; i < k6TexLevels; ++i) {
            sis_out(d, k6TexAddr0 + i * 4, t.addr[i]);
            if (!(i & 1)) sis_out(d, k6TexPitch01 + i * 2, t.pitch[i] << 16 | t.pitch[i + 1]);
        }
    }
    if (!d->clip_valid || d->has6326.clip_tb != c.clip_tb || d->has6326.clip_lr != c.clip_lr) {
        sis_out(d, k6ClipTopBottom, c.clip_tb);
        sis_out(d, k6ClipLeftRight, c.clip_lr);
        d->has6326.clip_tb = c.clip_tb, d->has6326.clip_lr = c.clip_lr;
        d->clip_valid = true;
    }
}

struct V6326 {
    float x, y, z, w;
    uint32_t argb, fs;
    float u, v;
};

void vertex6326(SisDev* d, const Draw6326& c, uint32_t k, const V6326& v) {
    const uint32_t b = kVtx + k * k6VtxStride;
    sis_out(d, b + k6VX, fbits(v.x + kSubpixel));
    sis_out(d, b + k6VY, fbits(v.y + kSubpixel));
    sis_out(d, b + k6VZ, fbits(v.z * k6ZScale));
    if (c.w) sis_out(d, b + k6VW, fbits(v.w));
    if (c.fs) sis_out(d, b + k6VFs, v.fs);
    if (c.textured) sis_out(d, b + k6VU, fbits(v.u)), sis_out(d, b + k6VV, fbits(v.v));
    sis_out(d, b + k6VArgb, v.argb);
}

// The engine does not order vertices: top to bottom, the direction bit for a middle vertex left of the long edge.
// Zero area triangles draw nothing (sis6326_triangle).
bool triangle6326(SisDev* d, const Draw6326& c, const V6326* in) {
    const float cc = (in[0].x - in[2].x) * (in[1].y - in[2].y) - (in[0].y - in[2].y) * (in[1].x - in[2].x);
    if (!(cc != 0.0f)) return false;
    const V6326* v[3] = {&in[0], &in[1], &in[2]};
    auto swap = [&](uint32_t a, uint32_t b) {
        if (v[a]->y > v[b]->y) {
            const V6326* t = v[a];
            v[a] = v[b], v[b] = t;
        }
    };
    swap(0, 1), swap(1, 2), swap(0, 1);
    const float cross = (v[2]->x - v[0]->x) * (v[1]->y - v[0]->y) - (v[1]->x - v[0]->x) * (v[2]->y - v[0]->y);
    const uint32_t ps = k6PsTriangle | (cross > 0.0f ? k6PsDir : 0u);
    if (ps != d->primset) sis_out(d, k6PrimitiveSet, ps), d->primset = ps;
    for (uint32_t k = 0; k < 3; ++k) vertex6326(d, c, k, *v[k]);
    return true;
}

} // namespace

bool sis6326_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    SisDev* d = sis(self);
    if (d->hung) return pipe_decline(*self, "sis: engine locked up");
    Draw6326 c;
    bool none;
    if (!build_6326(d, st, c, none)) return false;
    if ((c.r[k6CTEnable] & k6TeAlphaWrite) && rop_reads_dst(c.r[k6CDstSet])) return pipe_decline(*self, "sis: 6326 logic operation with alpha writes");
    if (none || b.verts < 3) return true;
    emit_ctx6326(d, c);
    bool any = false;
    for (uint32_t i = 0; i + 3 <= b.verts && !d->hung; i += 3) {
        V6326 v[3];
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& t = b.vertex(i + k);
            v[k] = {t.x, t.y, t.z, t.rhw, c.alpha_one ? t.argb | 0xff000000u : t.argb, t.spec, 0.0f, 0.0f};
            if (c.textured) {
                const float* tc = b.tex(i + k, c.unit);
                const float q = tc[3] != 0.0f ? tc[3] : 1.0f;
                v[k].w = t.rhw * q, v[k].u = tc[0] / q, v[k].v = tc[1] / q;
                if (!(v[k].w > 0.0f)) v[k].w = 1.0f / 65536.0f;
            }
        }
        if (triangle6326(d, c, v)) any = true, ++d->triangles;
    }
    if (any) sis_out8(d, k6EndPrimitiveList, 0xff);
    return !d->hung;
}

// Colour by a logic operation and Z16 by one quad, a depth only clear with the colour kept by a NOOP operation
bool sis6326_clear_rect(SisDev* d, const pipe::Surface* color, const pipe::Surface* zs, const pipe::Rect& r, uint32_t argb, float z,
                        bool zwrite, uint32_t rop) {
    Draw6326 c;
    uint32_t coff, cpitch, dfmt, cpp;
    const pipe::Surface* dst = color ? color : zs;
    if (!dst) return true;
    if (color) {
        if (!target_format(color->fmt, dfmt, cpp) || !surface_at(d, *color, coff, cpitch)) return false;
    } else {
        if (!surface_at(d, *zs, coff, cpitch)) return false;
        dfmt = uint32_t{sis::kDstRgb565} << 16;
    }
    uint32_t te = k6TeSetup, zoff = coff, zpitch = cpitch;
    if (zs && zwrite) {
        if (zs->fmt != PipeFmt::kZ16Unorm || !surface_at(d, *zs, zoff, zpitch)) return false;
        te |= k6TeZTest | k6TeZWrite;
    }
    c.r[k6CTEnable] = te;
    c.r[k6CZSet] = 7u << 16 | k6Z16 | zpitch;
    c.r[k6CZAddr] = zoff;
    c.r[k6CAlphaAddr] = coff;
    c.r[k6CDstSet] = (color ? rop : 0xau) << 24 | dfmt | cpitch;
    c.r[k6CDstAddr] = coff;
    c.r[k6CBlend] = 1u << 24;
    c.clip_tb = r.y << 13 | (r.y + r.h - 1), c.clip_lr = r.x << 13 | (r.x + r.w - 1);
    emit_ctx6326(d, c);
    const float x0 = static_cast<float>(r.x), y0 = static_cast<float>(r.y);
    const float x1 = static_cast<float>(r.x + r.w), y1 = static_cast<float>(r.y + r.h);
    const V6326 a[3] = {{x0, y0, z, 1, argb, 0xff000000, 0, 0}, {x1, y0, z, 1, argb, 0xff000000, 0, 0}, {x0, y1, z, 1, argb, 0xff000000, 0, 0}};
    const V6326 b[3] = {{x1, y0, z, 1, argb, 0xff000000, 0, 0}, {x1, y1, z, 1, argb, 0xff000000, 0, 0}, {x0, y1, z, 1, argb, 0xff000000, 0, 0}};
    triangle6326(d, c, a), triangle6326(d, c, b);
    sis_out8(d, k6EndPrimitiveList, 0xff);
    return !d->hung;
}

} // namespace fb::sis300
