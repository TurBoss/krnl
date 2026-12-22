// Elite3D fog by the depth cue unit: a 4 segment piecewise linear factor of the 28-bit window Z, tables as Sun's
// oglSUNWafb.so.8 builds them (exact for linear orthographic fog, chords with small offsets otherwise)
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

void linear_ortho(const FogCtx& f, float s, float e, float* F, float* Z) {
    const float dn = f.I[10] - f.I[14], df = -f.I[10] - f.I[14];
    float k, b;
    Z[2] = Z[3] = Z[4] = 1.0f;
    F[2] = F[3] = F[4] = 0.0f;
    if (dn > df) swap(s, e);
    if (s == e) {
        k = 0.0f, b = 1.0f;
    } else {
        k = static_cast<float>(-1.0 / static_cast<double>(e - s)), b = static_cast<float>(1.0 - static_cast<double>(k * s));
        if (s > e) swap(s, e);
    }
    // the whole volume before the fog start or beyond its end
    if (s > df || e < dn) {
        Z[0] = 0.0f, F[0] = k * (s > df ? s : e) + b, Z[1] = 1.0f, F[1] = F[0];
        return;
    }
    // volume behind the eye: mirrored
    if (df <= 0.0f && dn < 0.0f) {
        const float t = s;
        s = -e, e = -t, k = -k;
    }
    if (dn >= 0.0f || df <= 0.0f) {
        const float n = dn > s ? dn : s, fa = df < e ? df : e;
        Z[0] = fog_wz(f, n), F[0] = k * n + b, Z[1] = fog_wz(f, fa), F[1] = k * fa + b;
        return;
    }
    // eye inside the volume, fog of |d|
    const float n = dn <= -e ? -e : dn, fa = df < e ? df : e;
    Z[0] = fog_wz(f, n), F[0] = -k * n + b, Z[1] = fog_wz(f, -s), F[1] = k * s + b;
    uint32_t i = 2;
    if (s != 0.0f) Z[2] = fog_wz(f, s), F[2] = k * s + b, i = 3;
    Z[i] = fog_wz(f, fa), F[i] = k * fa + b;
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

// EXP and EXP2: breakpoints at fractions of the factor range, cut off at f = 0.01
void fog_exp(const FogCtx& f, bool exp2, float density, float* F, float* Z) {
    static constexpr float kFrac[2][2][3] = {{{0.3f, 0.63f, 0.9f}, {0.07f, 0.24f, 0.55f}}, {{0.08f, 0.34f, 0.86f}, {0.04f, 0.16f, 0.48f}}};
    static constexpr float kOff[2][3] = {{0.025f, 0.03f, 0.03f}, {0.01f, 0.025f, 0.03f}};
    const float d = density < 1e-8f ? 1e-8f : density;
    const float zmax = (exp2 ? 2.145966f : 4.6051702f) / d;
    float dn, df;
    if (f.ortho) {
        dn = f.I[10] - f.I[14], df = -f.I[10] - f.I[14];
        if (dn < 0.0f) df -= dn, dn = 0.0f;
    } else {
        dn = (f.I[10] - f.I[14]) / (f.I[15] - f.I[11]), df = -(f.I[10] + f.I[14]) / (f.I[11] + f.I[15]);
    }
    const float Fn = fog_f(exp2, d, dn), r = zmax < df ? Fn - 0.01f : Fn - fog_f(exp2, d, df);
    Z[0] = fog_wz(f, dn), F[0] = Fn;
    for (uint32_t j = 1; j <= 3; ++j) {
        const float l = -fm::log(Fn - kFrac[exp2][!f.ortho][j - 1] * r), dj = (exp2 ? fm::sqrt(l) : l) / d;
        Z[j] = fog_wz(f, dj), F[j] = fog_f(exp2, d, dj) + (f.ortho ? 0.0f : kOff[exp2][j - 1] * r);
    }
    if (zmax < df) Z[4] = fog_wz(f, zmax), F[4] = 0.0f;
    else Z[4] = fog_wz(f, df), F[4] = fog_f(exp2, d, df) + (f.ortho ? 0.0f : 0.03f * r);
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
