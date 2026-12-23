// PowerVR PCX2 TSP parameter blocks: flat, flat highlight, smooth (shared hue and an intensity plane), textured with
// the shared exponent and the MIP-map coefficient, the extra pass blocks (vertex fog, smooth highlight)
// PackTSPSmoothGetI, the smooth shading clipper and the texture packing follow Source/dshade.c and Source/dtex.c of
// the PowerVR Series 1 release (Imagination Technologies, MIT)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/powervr-pcx/pcx_scene.h"

#include "core/shader/fmath.h"

namespace fb::pcx {

namespace fm = gpu::fmath;

namespace {

constexpr float kDowngradeToFlat = 0.375f, kIntensityOverflow = 0.21875f, kSmallFloat = 1.0e-20f;

inline uint32_t get_r(uint32_t c) { return c >> 16 & 0xff; }
inline uint32_t get_g(uint32_t c) { return c >> 8 & 0xff; }
inline uint32_t get_b(uint32_t c) { return c & 0xff; }
inline float maxf(float a, float b) { return a > b ? a : b; }
inline float minf(float a, float b) { return a < b ? a : b; }
inline int32_t rint32(float x) { return static_cast<int32_t>(fm::round_even(x)); }

// 2^e as a float, also outside the normal range
float exp2i(int e) {
    float r = 1.0f;
    for (; e > 126; e -= 126) r *= fm::from_bits(253u << 23);
    for (; e < -126; e += 126) r *= fm::from_bits(1u << 23);
    return r * fm::from_bits(static_cast<uint32_t>(e + 127) << 23);
}

// SmoothShadingClipper: an on screen representative point
void smooth_clip(int& px, int& py, float& pbase, float t1, float t2) {
    int x = px, y = py;
    float base = pbase;
    if (y < 0) base -= t1 * static_cast<float>(y), y = 0;
    else if (y > 1023) base += t1 * static_cast<float>(1023 - y), y = 1023;
    if (x < 0) base -= t2 * static_cast<float>(x), x = 0;
    else if (x > 1023) base += t2 * static_cast<float>(1023 - x), x = 1023;
    if (fm::fabs(base) > 1.0f) {
        const float target = base < 0.0f ? -1.0f : 1.0f;
        if (fm::fabs(t1) >= 1.0e-20f) {
            const float end = (target - base) / t1 + static_cast<float>(y);
            if (end < 0.0f) base -= static_cast<float>(y) * t1, y = 0;
            else if (end > 1023.0f) base += static_cast<float>(1023 - y) * t1, y = 1023;
            else return void((px = x, py = static_cast<int>(end), pbase = target));
        }
        if (fm::fabs(t2) >= 1.0e-20f) {
            const float end = (target - base) / t2 + static_cast<float>(x);
            if (end < 0.0f) base -= static_cast<float>(x) * t2, x = 0;
            else if (end > 1023.0f) base += static_cast<float>(1023 - x) * t2, x = 1023;
            else return void((px = static_cast<int>(end), py = y, pbase = target));
        }
        base = base < -1.0f ? -1.0f : 1.0f;
    }
    px = x, py = y, pbase = base;
}

// Smooth shading words: the representative point, base intensity 2.14 with the 555 colour, the gradients 16.16; small
// or overflowing triangles get the average colour at a constant intensity (PackTSPSmooth)
void pack_smooth(const Setup& t, uint32_t c0, uint32_t c1, uint32_t c2, uint32_t& rep, uint32_t& s1, uint32_t& s2) {
    float inten[3];
    if (t.inv_det <= kDowngradeToFlat) {
        const uint32_t col16 = smooth_get_i(c0, c1, c2, t.inv_det, inten);
        const float t2 = t.adj[0][0] * inten[0] + t.adj[0][1] * inten[1], t1 = t.adj[1][0] * inten[0] + t.adj[1][1] * inten[1];
        if (fm::fabs(t1) <= kIntensityOverflow && fm::fabs(t2) <= kIntensityOverflow) {
            // intensity at the pixel the point names, the planes are sampled at -0.5
            int nx = fm::ifloor(maxf(minf(t.x[0] + 0.5f, 65536.0f), -65536.0f));
            int ny = fm::ifloor(maxf(minf(t.y[0] + 0.5f, 65536.0f), -65536.0f));
            float base = inten[2] + t2 * (static_cast<float>(nx) - t.x[0]) + t1 * (static_cast<float>(ny) - t.y[0]);
            if (((nx | ny) & ~1023) || fm::fabs(base) > 1.0f) smooth_clip(nx, ny, base, t1, t2);
            rep = static_cast<uint32_t>(ny) | static_cast<uint32_t>(nx) << 16;
            s1 = (static_cast<uint32_t>(rint32(base * 16384.0f)) & 0xffff) | col16 << 16;
            s2 = (static_cast<uint32_t>(rint32(t2 * 65536.0f)) & 0xffff) | static_cast<uint32_t>(rint32(t1 * 65536.0f)) << 16;
            return;
        }
    }
    rep = 0, s1 = 0x4000 | avg_555_top(c0, c1, c2), s2 = 0;
}

// IMPLEMENT_HIGHLIGHT: 555 at bits 30:16
uint32_t highlight_word(uint32_t h) { return (h << 7 & 0x7c000000u) | (h << 10 & 0x03e00000u) | (h << 13 & 0x001f0000u); }

// IMPLEMENT_AVG_VERTEX_TRANS: average alpha, inverted into bits 16:13
uint32_t avg_vertex_trans(uint32_t c0, uint32_t c1, uint32_t c2) {
    const uint32_t a = ((c0 >> 24) + (c1 >> 24) + (c2 >> 24)) * 2 * 85 & 0xfu << kTspGTransShift;
    return (0xfu << kTspGTransShift) - a;
}

uint32_t max3(uint32_t a, uint32_t b, uint32_t c) {
    const uint32_t m = a > b ? a : b;
    return m > c ? m : c;
}
uint32_t max_channel(uint32_t c) { return max3(get_r(c), get_g(c), get_b(c)); }

uint32_t sat_add(uint32_t a, uint32_t b) {
    uint32_t r = a & 0xff000000u;
    for (uint32_t i = 0; i < 24; i += 8) {
        const uint32_t c = (a >> i & 0xff) + (b >> i & 0xff);
        r |= (c > 255 ? 255u : c) << i;
    }
    return r;
}

// Colour scaled by 255 / m (additive approximation)
uint32_t normalise(uint32_t c, uint32_t m) {
    if (!m) return c & 0xff000000u;
    auto f = [m](uint32_t v) { const uint32_t r = (v * 255 + m / 2) / m; return r > 255 ? 255u : r; };
    return (c & 0xff000000u) | f(get_r(c)) << 16 | f(get_g(c)) << 8 | f(get_b(c));
}

// Texture forms a..f over p..r with the shared exponent and the pmip word in words 2..7 (PackTSPTex /
// PackTSPMipMapTex); returns the exponent
uint32_t pack_tex(const State& st, const Setup& t, const float U[3], const float V[3], const float W[3], uint32_t texword, bool mipmap,
                  uint32_t* out) {
    const float (*adj)[3] = t.adj;
    float a = adj[0][0] * (U[0] - U[2]) + adj[0][1] * (U[1] - U[2]);
    float b = adj[1][0] * (U[0] - U[2]) + adj[1][1] * (U[1] - U[2]);
    float c = adj[2][0] * U[0] + adj[2][1] * U[1] + adj[2][2] * U[2];
    float d = adj[0][0] * (V[0] - V[2]) + adj[0][1] * (V[1] - V[2]);
    float e = adj[1][0] * (V[0] - V[2]) + adj[1][1] * (V[1] - V[2]);
    float f = adj[2][0] * V[0] + adj[2][1] * V[1] + adj[2][2] * V[2];
    float p = adj[0][0] * (W[0] - W[2]) + adj[0][1] * (W[1] - W[2]);
    float q = adj[1][0] * (W[0] - W[2]) + adj[1][1] * (W[1] - W[2]);
    float r = adj[2][0] * W[0] + adj[2][1] * W[1] + adj[2][2] * W[2];
    float comp = 0.0f;
    if (mipmap) {
        // the hardware divides a per object constant by W^2: GL's derivative numerators at the centroid
        const float k = st.lod_centroid ? 1.0f / 3.0f : 0.0f;
        const float xc = (t.x[0] + t.x[1] + t.x[2]) * k, yc = (t.y[0] + t.y[1] + t.y[2]) * k;
        const float dudx = fm::fabs(a * r - p * c + (a * q - p * b) * yc), dvdx = fm::fabs(d * r - p * f + (d * q - p * e) * yc);
        const float dudy = fm::fabs(b * r - q * c + (b * p - q * a) * xc), dvdy = fm::fabs(e * r - q * f + (e * p - q * d) * xc);
        const float ax = dudx < dvdx ? (1.0f - 0.585786f) * dudx + dvdx : dudx + (1.0f - 0.585786f) * dvdx;
        const float ay = dudy < dvdy ? (1.0f - 0.585786f) * dudy + dvdy : dudy + (1.0f - 0.585786f) * dvdy;
        comp = ax > ay ? ax : ay;
    }
    c *= 1.0f / kCameraScale, f *= 1.0f / kCameraScale, r *= 1.0f / kCameraScale;
    float lt = kSmallFloat;
    lt = maxf(maxf(maxf(lt, fm::fabs(a)), maxf(fm::fabs(b), fm::fabs(c))), maxf(fm::fabs(d), maxf(fm::fabs(e), fm::fabs(f))));
    const float lb = maxf(fm::fabs(p), maxf(fm::fabs(q), fm::fabs(r)));
    lt = 1.0f / lt;
    int exp = 126 - static_cast<int>(fm::bits(lb * lt) >> 23 & 0xff);
    lt *= 32767.0f;
    a *= lt, b *= lt, c *= lt, d *= lt, e *= lt, f *= lt;
    lt *= exp2i(exp);
    p *= lt, q *= lt, r *= lt;
    int32_t ia = static_cast<int32_t>(a), ib = static_cast<int32_t>(b), ic = static_cast<int32_t>(c);
    int32_t id = static_cast<int32_t>(d), ie = static_cast<int32_t>(e), iff = static_cast<int32_t>(f);
    int32_t ip = static_cast<int32_t>(p), iq = static_cast<int32_t>(q), ir = static_cast<int32_t>(r);
    uint32_t pmip = 0;
    if (mipmap) {
        const uint32_t mm = fm::bits(comp * lt * lt);
        const uint32_t mant = (mm >> 16 & 0x7f) + 128;
        int mexp = static_cast<int>(mm >> 23) - 126 + st.mip_bias;
        if (exp > 15) mexp -= (exp - 15) << 1;
        mexp = mexp < 0 ? 0 : mexp > 63 ? 63 : mexp;
        pmip = mant << kPmipMShift | static_cast<uint32_t>(mexp) << kPmipEShift;
    }
    if (exp > 15) {
        ip >>= exp - 15, iq >>= exp - 15, ir >>= exp - 15;
        exp = 15;
    } else if (exp < 0) {
        ia >>= -exp, ib >>= -exp, ic >>= -exp, id >>= -exp, ie >>= -exp, iff >>= -exp;
        exp = 0;
    }
    auto u = [](int32_t v) { return static_cast<uint32_t>(v); };
    out[2] = le32(pmip | (u(ir) & 0xffff));
    out[3] = le32(u(iq) << 16 | (u(ip) & 0xffff));
    out[4] = le32(texword << 16 | (u(ic) & 0xffff));
    out[5] = le32(u(ib) << 16 | (u(ia) & 0xffff));
    out[6] = le32((texword & 0xffff0000u) | (u(iff) & 0xffff));
    out[7] = le32(u(ie) << 16 | (u(id) & 0xffff));
    return static_cast<uint32_t>(exp);
}

float rebase_of(const State& st, const Vert* const* v, bool tc, float scale, float off) {
    const uint32_t mode = tc ? st.rebase_t : st.rebase_s;
    if (!mode) return 0.0f;
    float m = fm::inf();
    for (uint32_t i = 0; i < 3; ++i) {
        const float c = tc ? v[i]->t : v[i]->s;
        m = minf(m, (!st.proj || v[i]->q == 1.0f ? c : c / v[i]->q) * scale + off);
    }
    auto floorf = [](float x) { return fm::fabs(x) < 8388608.0f ? fm::floor(x) : x; };
    return mode == 2 ? 2.0f * floorf(0.5f * m) : floorf(m);
}

// Per vertex u / w, v / w, q / w in texels of the map size (dtex.c)
void tex_coords(const State& st, const Setup& t, float U[3], float V[3], float W[3]) {
    const float hs = st.half_texel / st.tex_size, its = 1.0f / st.tex_size;
    const float ks = rebase_of(st, t.v, false, st.us, st.uo), kt = rebase_of(st, t.v, true, st.vs, st.vo);
    for (uint32_t i = 0; i < 3; ++i) {
        const Vert* v = t.v[i];
        const float q = st.proj ? v->q : 1.0f;
        U[i] = (v->s * st.us + (st.uo - hs - ks) * q) * v->rhw;
        V[i] = (v->t * st.vs + (st.vo - hs - kt) * q) * v->rhw;
        W[i] = q * v->rhw * its;
    }
}

} // namespace

uint32_t tsp_dwords(const State& st) {
    switch (st.kind) {
    case kFlat: return st.highlight ? 4 : 2;
    case kSmooth: return 4;
    case kTex: return st.highlight ? 10 : 8;
    default: return 10 + (st.highlight ? 2 : 0);
    }
}

// The flat highlight word serves a textured object with one specular colour
bool spec_const(const Setup& t) { return !(((t.v[0]->spec ^ t.v[1]->spec) | (t.v[0]->spec ^ t.v[2]->spec)) & 0xffffff); }

// AVERAGE_RBG_TO_555_TOP
uint32_t avg_555_top(uint32_t c0, uint32_t c1, uint32_t c2) {
    uint32_t rb = c0 + c1 + c2, gt = (c0 & 0xff00ff00u) + (c1 & 0xff00ff00u) + (c2 & 0xff00ff00u);
    rb -= gt, gt *= 85 * 4, rb *= 42;
    return (rb & 0x7c000000u) | (gt & 0x03e00000u) | (rb & 0xf800u) << 6;
}

// PackTSPSmoothGetI: one 555 colour of the summed hue scaled to the brightest channel, and three intensities: the deltas
// of vertices 0 and 1 to vertex 2 (times 1/det) and the absolute intensity of vertex 0
uint32_t smooth_get_i(uint32_t c0, uint32_t c1, uint32_t c2, float inv_det, float inten[3]) {
    const int i0 = static_cast<int>(get_r(c0) + get_g(c0) + get_b(c0)), i1 = static_cast<int>(get_r(c1) + get_g(c1) + get_b(c1));
    const int i2 = static_cast<int>(get_r(c2) + get_g(c2) + get_b(c2));
    int rt = static_cast<int>(get_r(c0) + get_r(c1) + get_r(c2)), gt = static_cast<int>(get_g(c0) + get_g(c1) + get_g(c2));
    int bt = static_cast<int>(get_b(c0) + get_b(c1) + get_b(c2));
    float largest;
    if (rt > gt) largest = static_cast<float>(rt > bt ? rt : bt);
    else if (gt > bt) largest = static_cast<float>(gt);
    else if (bt > 0) largest = static_cast<float>(bt);
    else return inten[0] = inten[1] = inten[2] = 0.0f, 0;
    const int total = rt + gt + bt, scale = static_cast<int>((256.0f * 255.0f) / largest);
    const float iscale = largest * (1.0f / 255.0f) / static_cast<float>(total), isd = iscale * inv_det;
    rt = (scale * rt) >> 1, gt = (scale * gt) >> 6, bt = (scale * bt) >> 11;
    inten[0] = static_cast<float>(i0 - i2) * isd, inten[1] = static_cast<float>(i1 - i2) * isd, inten[2] = static_cast<float>(i0) * iscale;
    return (static_cast<uint32_t>(rt) & 0x1fu << 10) | (static_cast<uint32_t>(gt) & 0x1fu << 5) | (static_cast<uint32_t>(bt) & 0x1f);
}

// Colours that no shared hue represents: a per channel difference of the chromaticities above 1/8
bool hue_differs(uint32_t c0, uint32_t c1, uint32_t c2) {
    const uint32_t c[3] = {c0, c1, c2};
    float h[3][3];
    uint32_t n = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t sum = get_r(c[i]) + get_g(c[i]) + get_b(c[i]);
        if (sum < 24) continue; // black carries no hue
        const float k = 1.0f / static_cast<float>(sum);
        h[n][0] = static_cast<float>(get_r(c[i])) * k, h[n][1] = static_cast<float>(get_g(c[i])) * k, h[n][2] = static_cast<float>(get_b(c[i])) * k;
        ++n;
    }
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t j = i + 1; j < n; ++j)
            for (uint32_t k = 0; k < 3; ++k)
                if (fm::fabs(h[i][k] - h[j][k]) > 0.125f) return true;
    return false;
}

void tsp_pack(const State& st, const Setup& t, uint32_t* out) {
    uint32_t ctrl = st.ctrl, col = t.color;
    uint32_t c0 = t.v[0]->color, c1 = t.v[1]->color, c2 = t.v[2]->color;
    bool smooth = st.kind == kSmooth || st.kind == kTexSmooth;
    Kind kind = st.kind;
    uint32_t rep = 0, s1 = 0, s2 = 0;
    const bool hlw = st.highlight && (!st.hl_pass || st.kind != kTexSmooth || spec_const(t)); // else the highlight pass takes it
    if (st.white) {
        c0 |= 0xffffffu, c1 |= 0xffffffu, c2 |= 0xffffffu, col |= 0xffffffu;
    } else if (st.add_spec && smooth) {
        c0 = sat_add(c0, t.v[0]->spec), c1 = sat_add(c1, t.v[1]->spec), c2 = sat_add(c2, t.v[2]->spec);
    }
    if (smooth && c0 == c1 && c1 == c2) { // one colour: the flat block keeps 8 bits per channel
        smooth = false;
        kind = kind == kSmooth ? kFlat : kTex;
        col = c0;
    }
    switch (st.alpha) {
    case kAlphaVertex: ctrl |= smooth ? avg_vertex_trans(c0, c1, c2) : avg_vertex_trans(col, col, col); break;
    case kAlphaLum:
    case kAlphaLumA: { // additive: dst (1 - o) + rgb / o * o with the opacity o of the brightest channel
        const uint32_t m = smooth ? max3(max_channel(c0), max_channel(c1), max_channel(c2)) : max_channel(col);
        const uint32_t a = st.alpha == kAlphaLum ? 255 : smooth ? ((c0 >> 24) + (c1 >> 24) + (c2 >> 24)) / 3 : col >> 24;
        const uint32_t o = (m * a + 127) / 255;
        ctrl |= (15 - (o * 15 + 127) / 255) << kTspGTransShift;
        col = normalise(col, m), c0 = normalise(c0, m), c1 = normalise(c1, m), c2 = normalise(c2, m);
        break;
    }
    case kAlphaInvLum:
    case kAlphaLumDark: { // modulate: black over dst at the opacity 1 - luminance (or luminance)
        const uint32_t c = smooth ? c0 : col;
        uint32_t l = (get_r(c) * 77 + get_g(c) * 150 + get_b(c) * 29) >> 8;
        if (st.alpha == kAlphaLumDark) l = 255 - l;
        ctrl |= ((l * 15 + 127) / 255) << kTspGTransShift;
        col = c0 = c1 = c2 = 0;
        smooth = false;
        kind = kind == kTexSmooth ? kTex : kind;
        break;
    }
    case kAlphaUnpremul: {
        const uint32_t a = smooth ? ((c0 >> 24) + (c1 >> 24) + (c2 >> 24)) / 3 : col >> 24;
        ctrl |= (15 - (a * 15 + 127) / 255) << kTspGTransShift;
        col = normalise(col, a), c0 = normalise(c0, a), c1 = normalise(c1, a), c2 = normalise(c2, a);
        break;
    }
    default: ctrl |= static_cast<uint32_t>(st.gtrans) << kTspGTransShift; break;
    }
    if (smooth) pack_smooth(t, c0, c1, c2, rep, s1, s2);
    switch (kind) {
    case kFlat:
        out[0] = le32(ctrl | (col >> 16 & 0xff) | (st.highlight ? kTspFlatHighlight : 0));
        out[1] = le32(col << 16);
        if (st.highlight) out[2] = le32(highlight_word(t.spec)), out[3] = 0;
        return;
    case kSmooth:
        out[0] = le32(ctrl | kTspSmooth), out[1] = le32(rep), out[2] = le32(s1), out[3] = le32(s2);
        return;
    default: break;
    }
    uint32_t exp = 0;
    if (st.const_uv) {
        out[2] = le32(1), out[3] = 0, out[4] = le32(st.texword << 16), out[5] = 0, out[6] = le32(st.texword & 0xffff0000u), out[7] = 0;
    } else {
        float U[3], V[3], W[3];
        tex_coords(st, t, U, V, W);
        exp = pack_tex(st, t, U, V, W, st.texword, st.mipmap, out);
    }
    if (kind == kTexSmooth) {
        out[0] = le32(ctrl | kTspTexture | kTspSmooth | exp << kTspExpShift | (hlw ? kTspFlatHighlight : 0));
        out[1] = le32(rep), out[8] = le32(s1), out[9] = le32(s2);
        if (hlw) out[10] = le32(highlight_word(t.spec)), out[11] = 0;
        return;
    }
    out[0] = le32(ctrl | kTspTexture | exp << kTspExpShift | (col >> 16 & 0xff) | (hlw ? kTspFlatHighlight : 0));
    out[1] = le32(col << 16);
    if (hlw) out[8] = le32(highlight_word(t.spec)), out[9] = 0;
}

// Extra pass block (vertex fog, smooth highlight; dtex.c): rgb blended over by the per vertex fraction k through the
// 32 x 32 ramp, perspective correct, fog never applied twice
void tsp_pack_extra(const State& st, const Setup& t, uint32_t texword, uint32_t rgb, const float k[3], uint32_t* out) {
    State ramp = st;
    ramp.mipmap = false, ramp.mip_bias = 0;
    float U[3], V[3], W[3];
    for (uint32_t i = 0; i < 3; ++i) {
        const float rhw = t.v[i]->rhw, kk = k[i] < 0.0f ? 0.0f : k[i] > 1.0f ? 1.0f : k[i];
        // two texels per step, 4 bit filtered alpha truncated to the next texel: both filters round the step
        U[i] = (kk * 29.98f + (st.ramp_bilinear ? 0.0f : 1.0f)) * rhw, V[i] = 16.0f * rhw, W[i] = rhw;
    }
    const uint32_t exp = pack_tex(ramp, t, U, V, W, texword, false, out);
    out[0] = le32(kTspTexture | kTspTrans | kTspDisableFog | (st.ctrl & kTspBilinear) | exp << kTspExpShift | (rgb >> 16 & 0xff));
    out[1] = le32(rgb << 16);
}

} // namespace fb::pcx
