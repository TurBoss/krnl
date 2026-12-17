// BC6H and BC7 (BPTC) block encoder: one subset, endpoints along the principal axis refined by least squares
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/util/bptc.h"

namespace gpu::bptc {

struct BitsOut {
    uint8_t* b;
    uint32_t pos = 0;

    void put(uint32_t v, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i, ++pos) b[pos / 8] = static_cast<uint8_t>(b[pos / 8] | (v >> i & 1u) << (pos & 7));
    }
    // 16 indices; the highest bit of the first one is 0 and not stored
    void indices(const uint8_t idx[16], uint32_t n) {
        for (uint32_t i = 0; i < 16; ++i) put(idx[i], i ? n : n - 1u);
    }
};

// Two endpoints as stored (raw) and as interpolated, the index of each texel and the squared error
struct Fit {
    int32_t raw[2][5] = {}, e[2][4] = {}; // raw[4]: p-bit
    uint8_t idx[16] = {};
    float err = -1.0f;

    // The first texel has an index in the lower half
    void anchor(uint32_t bits) {
        if (!(idx[0] >> (bits - 1))) return;
        for (int c = 0; c < 5; ++c) {
            const int32_t t = raw[0][c];
            raw[0][c] = raw[1][c], raw[1][c] = t;
        }
        for (uint8_t& i : idx) i = static_cast<uint8_t>((1u << bits) - 1u - i);
    }
};

// Best line through 16 points of n components with indices of `bits`; quant(v, raw, e) stores an endpoint
template <class Q> Fit fit_line(const float p[16][4], uint32_t n, uint32_t bits, Q quant) {
    float mean[4] = {}, cov[4][4] = {}, axis[4] = {}, a[4], b[4];
    for (uint32_t i = 0; i < 16; ++i)
        for (uint32_t c = 0; c < n; ++c) mean[c] += p[i][c] / 16.0f;
    for (uint32_t i = 0; i < 16; ++i)
        for (uint32_t r = 0; r < n; ++r)
            for (uint32_t c = 0; c < n; ++c) cov[r][c] += (p[i][r] - mean[r]) * (p[i][c] - mean[c]);
    // Power iteration from the component with the largest variance, which is never orthogonal to the axis
    uint32_t big = 0;
    for (uint32_t c = 1; c < n; ++c) big = cov[c][c] > cov[big][big] ? c : big;
    for (uint32_t c = 0; c < n; ++c) axis[c] = cov[big][c];
    for (int it = 0; it < 9; ++it) {
        float v[4] = {}, m = 0.0f;
        for (uint32_t r = 0; r < n; ++r) {
            for (uint32_t c = 0; c < n; ++c) v[r] += it ? cov[r][c] * axis[c] : r == c ? axis[c] : 0.0f;
            m = v[r] > m ? v[r] : -v[r] > m ? -v[r] : m;
        }
        for (uint32_t c = 0; c < n; ++c) axis[c] = m > 0.0f ? v[c] / m : 0.0f;
    }
    float len = 0.0f, lo = 0.0f, hi = 0.0f;
    for (uint32_t c = 0; c < n; ++c) len += axis[c] * axis[c];
    for (uint32_t i = 0; i < 16 && len > 0.0f; ++i) {
        float t = 0.0f;
        for (uint32_t c = 0; c < n; ++c) t += (p[i][c] - mean[c]) * axis[c] / len;
        lo = t < lo ? t : lo, hi = t > hi ? t : hi;
    }
    for (uint32_t c = 0; c < n; ++c) a[c] = mean[c] + lo * axis[c], b[c] = mean[c] + hi * axis[c];

    const uint8_t* const w = kWeights[bits - 2];
    Fit best;
    for (int round = 0; round < 4; ++round) {
        Fit f;
        quant(a, f.raw[0], f.e[0]), quant(b, f.raw[1], f.e[1]);
        float pal[16][4];
        for (uint32_t k = 0; k < 1u << bits; ++k)
            for (uint32_t c = 0; c < n; ++c) pal[k][c] = static_cast<float>(mix(f.e[0][c], f.e[1][c], w[k]));
        f.err = 0.0f;
        float aa = 0.0f, ab = 0.0f, bb = 0.0f, ap[4] = {}, bp[4] = {};
        for (uint32_t i = 0; i < 16; ++i) {
            float be = 0.0f;
            for (uint32_t k = 0; k < 1u << bits; ++k) {
                float e = 0.0f;
                for (uint32_t c = 0; c < n; ++c) e += (pal[k][c] - p[i][c]) * (pal[k][c] - p[i][c]);
                if (!k || e < be) be = e, f.idx[i] = static_cast<uint8_t>(k);
            }
            f.err += be;
            const float y = static_cast<float>(w[f.idx[i]]) / 64.0f, x = 1.0f - y;
            aa += x * x, ab += x * y, bb += y * y;
            for (uint32_t c = 0; c < n; ++c) ap[c] += x * p[i][c], bp[c] += y * p[i][c];
        }
        if (best.err >= 0.0f && f.err >= best.err) break;
        best = f;
        // Endpoints with the least squared error for these indices
        const float det = aa * bb - ab * ab;
        if (det < 1e-4f || f.err == 0.0f) break;
        for (uint32_t c = 0; c < n; ++c) a[c] = (ap[c] * bb - bp[c] * ab) / det, b[c] = (bp[c] * aa - ap[c] * ab) / det;
    }
    return best;
}

inline int32_t nearest(float v, int32_t max) { return v <= 0.0f ? 0 : v >= static_cast<float>(max) ? max : static_cast<int32_t>(v + 0.5f); }

// 16 texels in row order as R, G, B, A
inline void encode7(const uint8_t rgba[64], uint8_t block[16]) {
    float p[16][4], alpha[16][4];
    bool opaque = true;
    for (uint32_t i = 0; i < 16; ++i) {
        for (uint32_t c = 0; c < 4; ++c) p[i][c] = rgba[4 * i + c];
        alpha[i][0] = rgba[4 * i + 3], opaque &= rgba[4 * i + 3] == 255;
    }
    // Mode 6: seven bits and a shared lowest one per endpoint, which opaque blocks need set
    Fit six = fit_line(p, 4, 4, [opaque](const float v[4], int32_t raw[5], int32_t e[4]) {
        float err = -1.0f;
        for (int32_t bit = opaque; bit < 2; ++bit) {
            int32_t q[4];
            float sum = 0.0f;
            for (int c = 0; c < 4; ++c) {
                q[c] = nearest((v[c] - static_cast<float>(bit)) / 2.0f, 127);
                const float d = static_cast<float>(2 * q[c] + bit) - v[c];
                sum += d * d;
            }
            if (err >= 0.0f && sum >= err) continue;
            err = sum, raw[4] = bit;
            for (int c = 0; c < 4; ++c) raw[c] = q[c], e[c] = 2 * q[c] + bit;
        }
    });
    for (int i = 0; i < 16; ++i) block[i] = 0;
    BitsOut o{block};
    if (!opaque) { // mode 5: alpha with endpoints and indices of its own
        Fit rgb = fit_line(p, 3, 2, [](const float v[4], int32_t raw[5], int32_t e[4]) {
            for (int c = 0; c < 3; ++c) raw[c] = nearest(v[c] * 127.0f / 255.0f, 127), e[c] = raw[c] << 1 | raw[c] >> 6;
        });
        Fit al = fit_line(alpha, 1, 2, [](const float v[4], int32_t raw[5], int32_t e[4]) { raw[0] = e[0] = nearest(v[0], 255); });
        if (rgb.err + al.err < six.err) {
            rgb.anchor(2), al.anchor(2);
            o.put(1u << 5, 8);
            for (int c = 0; c < 3; ++c)
                for (int k = 0; k < 2; ++k) o.put(static_cast<uint32_t>(rgb.raw[k][c]), 7);
            for (int k = 0; k < 2; ++k) o.put(static_cast<uint32_t>(al.raw[k][0]), 8);
            return o.indices(rgb.idx, 2), o.indices(al.idx, 2);
        }
    }
    six.anchor(4);
    o.put(1u << 6, 7);
    for (int c = 0; c < 4; ++c)
        for (int k = 0; k < 2; ++k) o.put(static_cast<uint32_t>(six.raw[k][c]), 7);
    for (int k = 0; k < 2; ++k) o.put(static_cast<uint32_t>(six.raw[k][4]), 1);
    o.indices(six.idx, 4);
}

// 16 texels in row order as half floats R, G, B; NaN becomes 0, infinity and, without a sign, negative values are clamped
inline void encode6(const uint16_t rgb[48], bool sgned, uint8_t block[16]) {
    // Values the decoder scales by 31 / 32 or 31 / 64 to a half float
    float p[16][4] = {}, lo[3], hi[3];
    for (uint32_t i = 0; i < 16; ++i)
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t h = rgb[3 * i + c], m = (h & 0x7fffu) > 0x7c00u || (!sgned && h >> 15) ? 0u : (h & 0x7fffu) > 0x7bffu ? 0x7bffu : h & 0x7fffu;
            const float v = !m ? 0.0f : (static_cast<float>(m) + 0.5f) * (sgned ? 32.0f : 64.0f) / 31.0f, top = sgned ? 32767.0f : 65535.0f;
            p[i][c] = (h >> 15 ? -1.0f : 1.0f) * (v < top ? v : top);
            lo[c] = i && lo[c] < p[i][c] ? lo[c] : p[i][c], hi[c] = i && hi[c] > p[i][c] ? hi[c] : p[i][c];
        }
    Fit best;
    const Mode6* mode = nullptr;
    for (const Mode6& m : kModes6) {
        if (m.two) continue;
        Fit f = fit_line(p, 3, 4, [&](const float ideal[4], int32_t raw[5], int32_t e[4]) {
            for (int c = 0; c < 3; ++c) {
                // The scale is close to logarithmic: an endpoint beyond the texels can be many times as bright
                const float x = ideal[c] < lo[c] ? lo[c] : ideal[c] > hi[c] ? hi[c] : ideal[c];
                const float a = x < 0.0f ? -x : x;
                const uint32_t bits = sgned ? m.bits - 1u : m.bits;
                const int32_t max = (1 << bits) - 1, neg = sgned && x < 0.0f ? -1 : 1;
                const float full = sgned ? 32768.0f : 65536.0f;
                const int32_t q = x < 0.0f && !sgned ? 0 : nearest(a * static_cast<float>(1 << bits) / full - 0.5f, max);
                // Both ends of the range have codes of their own
                float be = -1.0f;
                for (int32_t t = q > 0 ? q - 1 : 0; t <= (q < max ? q + 1 : max); ++t) {
                    const int32_t u = unquantize(neg * t, m.bits, sgned);
                    const float d = static_cast<float>(u) - x, err = d < 0.0f ? -d : d;
                    if (be < 0.0f || err < be) be = err, raw[c] = neg * t, e[c] = u;
                }
            }
        });
        f.anchor(4);
        bool fits = true;
        for (int c = 0; c < 3 && m.delta[0]; ++c) {
            const int32_t d = f.raw[1][c] - f.raw[0][c], lim = 1 << (m.delta[c] - 1);
            fits = fits && d >= -lim && d < lim;
        }
        if (fits && (!mode || f.err < best.err)) best = f, mode = &m;
    }
    for (int i = 0; i < 16; ++i) block[i] = 0;
    BitsOut o{block};
    o.put(mode->id, 5);
    for (const char* s = mode->layout; *s; s += *s == ' ') {
        auto number = [&s] {
            uint32_t v = 0;
            while (*s >= '0' && *s <= '9') v = 10 * v + static_cast<uint32_t>(*s++ - '0');
            return v;
        };
        const int c = s[0] == 'r' ? 0 : s[0] == 'g' ? 1 : 2, k = s[1] - 'w';
        const uint32_t v = static_cast<uint32_t>(best.raw[k][c] - (k && mode->delta[c] ? best.raw[0][c] : 0));
        s += 2;
        const uint32_t first = number(), last = *s == ':' ? (++s, number()) : first;
        if (first >= last) o.put(v >> last, first - last + 1);
        else for (uint32_t b = last + 1; b-- > first;) o.put(v >> b, 1);
    }
    o.indices(best.idx, 4);
}

} // namespace gpu::bptc
