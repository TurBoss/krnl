// Elite3D fog by the depth cue unit: a 4 segment piecewise linear factor of the 28-bit window Z. Perspective tables as Sun's
// oglSUNWafb.so.8 builds them (chords with small offsets), orthographic ones of GL's |z_eye| on both sides of the eye
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/fmath.h"
#include "drivers/sun-ffb/ffb_3d.h"

namespace fb::ffb {

namespace fm = gpu::fmath;

namespace {

struct FogCtx {
    float P[16], I[16]; // projection and its inverse, columns
    float zs, zo;       // window depth scale and offset
    bool ortho;
};

bool invert(const float* m, float* inv) {
    float t[16];
    t[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    t[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    t[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    t[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    t[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    t[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    t[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    t[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    t[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    t[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    t[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    t[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    t[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    t[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    t[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    t[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * t[0] + m[1] * t[4] + m[2] * t[8] + m[3] * t[12];
    if (det == 0.0f) return false;
    for (uint32_t i = 0; i < 16; ++i) inv[i] = t[i] / det;
    return true;
}

// Window Z of the eye distance d
float fog_wz(const FogCtx& f, float d) {
    const float z = -f.P[10] * d + f.P[14];
    return f.ortho ? f.zs * z + f.zo : f.zs * (z / (-f.P[11] * d + f.P[15])) + f.zo;
}

// Slope word: signed 10-bit mantissa with 8 fraction bits, exponent 0..19
uint32_t fog_slope(float slope) {
    const uint32_t u = fm::bits(slope);
    int32_t e = static_cast<int32_t>(u >> 23 & 0xff) - 127, mant;
    const uint32_t m24 = (u & 0x7fffffu) | 0x800000u;
    if (e < -8) mant = 0, e = 0;
    else if (e < 0) mant = static_cast<int32_t>(m24 >> (15 - e)), e = 0;
    else if (e <= 19) mant = static_cast<int32_t>(m24 >> 15);
    else mant = 0x1ff, e = 19;
    if (u >> 31) mant = -mant;
    return static_cast<uint32_t>(mant) << 22 | (static_cast<uint32_t>(e) & 0x1f);
}

void swap(float& a, float& b) {
    const float t = a;
    a = b, b = t;
}

// Breakpoints D[0..n) of the eye distance with factors V into the table in the order of the window Z, the unused ones
// repeat the last (flat)
void table(const FogCtx& f, const float* D, const float* V, uint32_t n, float* F, float* Z) {
    const bool down = n > 1 && fog_wz(f, D[n - 1]) < fog_wz(f, D[0]);
    for (uint32_t i = 0; i < 5; ++i) {
        const uint32_t k = down ? n - 1 - (i < n ? i : n - 1) : (i < n ? i : n - 1);
        Z[i] = fog_wz(f, D[k]), F[i] = V[k];
    }
}

// Linear fog of |d| over the orthographic volume: exact, corners at +-start and +-end. Sun leaves a volume behind the eye
// and one around it beyond the fog range unfogged.
void linear_ortho(const FogCtx& f, float s, float e, float* F, float* Z) {
    const float dn = f.I[10] - f.I[14], df = -f.I[10] - f.I[14], lo = fm::min(dn, df), hi = fm::max(dn, df);
    float k = 0.0f, b = 1.0f;
    if (s != e) k = static_cast<float>(-1.0 / static_cast<double>(e - s)), b = static_cast<float>(1.0 - static_cast<double>(k * s));
    auto g = [&](float x) { return fm::clamp(k * fm::fabs(x) + b, 0.0f, 1.0f); };
    // corners of the factor of |d|: at the eye unless the fog starts beyond it
    const float a = fm::max(fm::min(s, e), 0.0f), c = fm::max(fm::max(s, e), 0.0f), corner[4] = {-c, -a, a, c};
    float D[6], V[6];
    uint32_t n = 0;
    D[n++] = lo;
    for (const float x : corner)
        if (x > lo && x < hi && x > D[n - 1]) D[n++] = x;
    D[n++] = hi;
    // ends flat to their neighbours continue the table
    uint32_t first = 0;
    if (n > 2 && g(D[0]) == g(D[1])) first = 1;
    if (n - first > 2 && g(D[n - 1]) == g(D[n - 2])) --n;
    for (uint32_t i = first; i < n; ++i) V[i] = g(D[i]);
    table(f, D + first, V + first, n - first, F, Z);
}

void linear_persp(const FogCtx& f, float s, float e, float* F, float* Z) {
    const float dn = (f.I[10] - f.I[14]) / (f.I[15] - f.I[11]), df = -(f.I[10] + f.I[14]) / (f.I[11] + f.I[15]);
    static constexpr float kFrac[3] = {0.07f, 0.24f, 0.55f}, kOff[3] = {0.02f, 0.025f, 0.035f};
    float k, b;
    if (s == e) {
        k = 0.0f, b = 1.0f;
    } else {
        k = static_cast<float>(-1.0 / static_cast<double>(e - s)), b = static_cast<float>(1.0 - static_cast<double>(k * s));
        if (s > e) swap(s, e);
    }
    if (e >= df) e = df;
    if (s <= dn) s = dn;
    // fog interval outside the volume: constant
    if (s > e) {
        Z[0] = 0.0f, F[0] = k * (s > df ? s : e) + b;
        for (uint32_t j = 1; j < 5; ++j) Z[j] = 1.0f, F[j] = F[0];
        return;
    }
    const float r = (k * s + b) - (k * e + b);
    Z[0] = fog_wz(f, s), F[0] = k * s + b;
    for (uint32_t j = 1; j <= 3; ++j) {
        const float d = s + kFrac[j - 1] * (e - s);
        Z[j] = fog_wz(f, d), F[j] = (k * d + b) + kOff[j - 1] * r;
    }
    Z[4] = fog_wz(f, e), F[4] = k * e + b;
}

float fog_f(bool exp2, float d, float x) { return exp2 ? fm::exp(-d * d * x * x) : fm::exp(-d * x); }

// EXP and EXP2 of |d| over the orthographic volume, cut off at f = 0.01: chords through the factor, knots at equal shares
// of the integral of sqrt|F''| (equal chord errors), each knot moved by the middle of its chords' errors. EXP has a corner
// at the eye: a knot there when inside, the sides share the four segments by that integral. Sun shifts a volume around
// the eye to start at it.
void exp_ortho(const FogCtx& f, bool exp2, float d, float* F, float* Z) {
    constexpr uint32_t kSteps = 64;
    const float dn = f.I[10] - f.I[14], df = -f.I[10] - f.I[14], cut = (exp2 ? 2.145966f : 4.6051702f) / d;
    const float lo = fm::clamp(fm::min(dn, df), -cut, cut), hi = fm::clamp(fm::max(dn, df), -cut, cut);
    auto g = [&](float x) {
        const float a = fm::fabs(x);
        return a >= cut ? 0.0f : fog_f(exp2, d, a);
    };
    auto curve = [&](float x) { // sqrt|F''|
        const float v = fog_f(exp2, d, fm::fabs(x));
        return fm::sqrt(exp2 ? fm::fabs(4.0f * d * d * x * x - 2.0f) * d * d * v : d * d * v);
    };
    struct Part {
        float a, b, w, cum[kSteps + 1];
        uint32_t n;
    } part[2];
    uint32_t np = 0;
    if (!exp2 && lo < 0.0f && hi > 0.0f) part[np++] = {lo, 0.0f, 0.0f, {}, 0}, part[np++] = {0.0f, hi, 0.0f, {}, 0};
    else part[np++] = {lo, hi, 0.0f, {}, 0};
    for (uint32_t k = 0; k < np; ++k) {
        Part& t = part[k];
        t.cum[0] = 0.0f;
        for (uint32_t i = 0; i < kSteps; ++i) t.cum[i + 1] = t.cum[i] + curve(t.a + (t.b - t.a) * (i + 0.5f) / kSteps) * (t.b - t.a) / kSteps;
        t.w = t.cum[kSteps];
    }
    if (np == 1) part[0].n = 4;
    else {
        const float share = part[0].w + part[1].w > 0.0f ? 4.0f * part[0].w / (part[0].w + part[1].w) : 2.0f;
        part[0].n = share < 1.5f ? 1 : share < 2.5f ? 2 : 3, part[1].n = 4 - part[0].n;
    }
    float D[5];
    uint32_t n = 0;
    for (uint32_t k = 0; k < np; ++k) {
        const Part& t = part[k];
        for (uint32_t j = 0; j <= t.n; ++j) {
            const float want = t.w * j / t.n;
            uint32_t i = 0;
            while (i + 1 < kSteps && t.cum[i + 1] < want) ++i;
            const float in = t.cum[i + 1] > t.cum[i] ? fm::clamp((want - t.cum[i]) / (t.cum[i + 1] - t.cum[i]), 0.0f, 1.0f) : 0.0f;
            float x = t.w > 0.0f ? t.a + (t.b - t.a) * (i + in) / kSteps : t.a + (t.b - t.a) * j / t.n;
            if (j == 0) x = t.a;
            if (j == t.n) x = t.b;
            if (!n || x != D[n - 1]) D[n++] = x;
        }
    }
    float V[5], mid[4], W[5];
    for (uint32_t j = 0; j < n; ++j) V[j] = g(D[j]);
    for (uint32_t j = 0; j + 1 < n; ++j) {
        float lo_e = 0.0f, hi_e = 0.0f;
        for (uint32_t i = 1; i < 16; ++i) {
            const float t = i / 16.0f, e = V[j] + (V[j + 1] - V[j]) * t - g(D[j] + (D[j + 1] - D[j]) * t);
            lo_e = fm::min(lo_e, e), hi_e = fm::max(hi_e, e);
        }
        mid[j] = (lo_e + hi_e) * 0.5f;
    }
    for (uint32_t j = 0; j < n; ++j) W[j] = n == 1 ? V[0] : V[j] - (j == 0 ? mid[0] : j + 1 == n ? mid[j - 1] : (mid[j - 1] + mid[j]) * 0.5f);
    table(f, D, W, n, F, Z);
}

// EXP and EXP2 of perspective as Sun's: breakpoints at fractions of the factor range raised by chord offsets, cut off at
// f = 0.01
void fog_exp(const FogCtx& f, bool exp2, float density, float* F, float* Z) {
    static constexpr float kFrac[2][3] = {{0.07f, 0.24f, 0.55f}, {0.04f, 0.16f, 0.48f}};
    static constexpr float kOff[2][3] = {{0.025f, 0.03f, 0.03f}, {0.01f, 0.025f, 0.03f}};
    const float d = density < 1e-8f ? 1e-8f : density;
    if (f.ortho) return exp_ortho(f, exp2, d, F, Z);
    const float zmax = (exp2 ? 2.145966f : 4.6051702f) / d;
    const float dn = (f.I[10] - f.I[14]) / (f.I[15] - f.I[11]), df = -(f.I[10] + f.I[14]) / (f.I[11] + f.I[15]);
    const float Fn = fog_f(exp2, d, dn), r = zmax < df ? Fn - 0.01f : Fn - fog_f(exp2, d, df);
    Z[0] = fog_wz(f, dn), F[0] = Fn;
    for (uint32_t j = 1; j <= 3; ++j) {
        const float l = -fm::log(Fn - kFrac[exp2][j - 1] * r), dj = (exp2 ? fm::sqrt(l) : l) / d;
        Z[j] = fog_wz(f, dj), F[j] = fog_f(exp2, d, dj) + kOff[exp2][j - 1] * r;
    }
    if (zmax < df) Z[4] = fog_wz(f, zmax), F[4] = 0.0f;
    else Z[4] = fog_wz(f, df), F[4] = fog_f(exp2, d, df) + 0.03f * r;
}

} // namespace

bool fog_regs(const gpu::pipe::State& st, Fog& out) {
    const gpu::pipe::Fixed& ff = *st.ff;
    FogCtx f;
    for (uint32_t i = 0; i < 16; ++i) f.P[i] = ff.projection.m[i];
    if (!invert(f.P, f.I)) return false;
    const bool half = st.rs.flags & abi::kPipeRsClipHalfZ;
    f.zs = half ? st.vp.zfar - st.vp.znear : (st.vp.zfar - st.vp.znear) * 0.5f;
    f.zo = half ? st.vp.znear : (st.vp.zfar + st.vp.znear) * 0.5f;
    f.ortho = f.P[3] == 0.0f && f.P[7] == 0.0f && f.P[11] == 0.0f && f.P[15] == 1.0f;
    float F[5], Z[5];
    if (ff.fog == abi::PipeFog::kLinear) {
        if (f.ortho) linear_ortho(f, ff.fog_start, ff.fog_end, F, Z);
        else linear_persp(f, ff.fog_start, ff.fog_end, F, Z);
    } else {
        fog_exp(f, ff.fog == abi::PipeFog::kExp2, ff.fog_density, F, Z);
    }
    for (uint32_t i = 0; i < 5; ++i) {
        F[i] = fm::clamp(F[i], 0.0f, 1.0f), Z[i] = fm::clamp(Z[i], 0.0f, 1.0f);
        out.dcs[i] = static_cast<uint32_t>(F[i] * 256.0f);
        out.dcz[i] = static_cast<uint32_t>(static_cast<double>(Z[i]) * 268435455.0);
    }
    for (uint32_t i = 0; i < 4; ++i) out.dcss[i] = fog_slope(Z[i + 1] == Z[i] ? 0.0f : (F[i] - F[i + 1]) / (Z[i + 1] - Z[i]));
    // 9-bit two's complement colours: C' = f * (C - fog) + fog
    out.c1 = out.c2 = 0;
    for (uint32_t c = 0; c < 3; ++c) {
        const int32_t v = static_cast<int32_t>(fm::clamp(ff.fog_color[c], 0.0f, 1.0f) * 255.0f);
        out.c1 |= (static_cast<uint32_t>(-v) & 0x1ffu) << (9 * c);
        out.c2 |= (static_cast<uint32_t>(v) & 0x1ffu) << (9 * c);
    }
    return true;
}

} // namespace fb::ffb
