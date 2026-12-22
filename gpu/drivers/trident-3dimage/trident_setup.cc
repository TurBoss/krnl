// Trident 3DImage 9750 / 9850: edge setup blocks of a triangle, the vendor's and GL's, and the splitting of large ones
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/trident-3dimage/trident_setup.h"

#include "core/shader/fmath.h"
#include "drivers/trident-3dimage/trident_regs.h"

namespace fb::trident {

namespace fm = gpu::fmath;

namespace {

// Round half to even, as the vendor's 1.5 * 2^52 addition
int32_t rint(double x) { return fm::d2i(fm::round_even_d(x)); }
int64_t rint64(double x) { return static_cast<int64_t>(fm::round_even_d(x)); }
uint32_t s16(int32_t v) { return static_cast<uint32_t>(v) & 0xffffu; }
uint32_t grad_word(double dy, double dx) { return s16(rint(dy)) << 16 | s16(rint(dx)); }
bool fits16(double v) { return v > -32768.5 && v < 32767.5; }
double clampd(double v, double lo, double hi) { return v > lo ? (v < hi ? v : hi) : lo; }
double sat16(double v) { return clampd(v, -32768.0, 32767.0); }
int64_t floordiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
double absd(double v) { return v < 0.0 ? -v : v; }
float minf(float a, float b) { return a < b ? a : b; }
float maxf(float a, float b) { return a > b ? a : b; }
double mind(double a, double b) { return a < b ? a : b; }
double maxd(double a, double b) { return a > b ? a : b; }

// x * 2^e through the exponent of a positive double; frexp: mantissa in [0.5, 1)
double ldexp_d(double x, int e) { return x * fm::from_dbits(static_cast<uint64_t>(1023 + e) << 52); }
int frexp_e(double x) { return x > 0.0 ? static_cast<int>(fm::dbits(x) >> 52 & 0x7ff) - 1022 : 0; }

// Top, middle, bottom: the vendor's compare-exchange order fixes ties
template <typename T> void sort3(const T y[3], uint32_t o[3]) {
    o[0] = 0, o[1] = 1, o[2] = 2;
    auto swap = [&](uint32_t a, uint32_t b) { const uint32_t t = o[a]; o[a] = o[b], o[b] = t; };
    if (y[o[0]] > y[o[2]]) swap(0, 2);
    if (y[o[0]] >= y[o[1]]) swap(0, 1);
    if (y[o[1]] >= y[o[2]]) swap(1, 2);
}

// Gradients of a over three positions
template <typename T> void plane(const T x[3], const T y[3], const double a[3], double& gx, double& gy) {
    const double det = static_cast<double>(x[1] - x[0]) * static_cast<double>(y[2] - y[0]) - static_cast<double>(x[2] - x[0]) * static_cast<double>(y[1] - y[0]);
    const double da1 = a[1] - a[0], da2 = a[2] - a[0];
    if (det == 0.0) {
        gx = gy = 0.0;
        return;
    }
    gx = (da1 * static_cast<double>(y[2] - y[0]) - da2 * static_cast<double>(y[1] - y[0])) / det;
    gy = (static_cast<double>(x[1] - x[0]) * da2 - static_cast<double>(x[2] - x[0]) * da1) / det;
}

// Texture footprint for mip selection, high word of the W start (writer 0xB00E5FB7)
uint32_t lod_word(const double g[4], uint32_t levels, uint32_t shift) {
    const uint32_t ref = 0x41000000u + (shift << 23); // level 0 at half a texel per pixel, of the texels before enlarging
    uint32_t m = 0;
    for (int k = 0; k < 4; ++k) {
        const uint32_t b = fm::bits(fm::fabs(static_cast<float>(g[k])));
        m = b > m ? b : m;
    }
    uint32_t c = m - ref;
    if (m < ref) c = 0;
    else if ((c & 0xff800000u) > 0x3800000u) c = (c & 0x7fffffu) | 0x3800000u;
    uint32_t w = ((((c & 0xffc00000u) | 0x400000u) << 1) | (c & 0x7ff000u)) << 4;
    if ((w & 0xf0000000u) > (levels << 28)) w = (w & 0x0fffffffu) | levels << 28;
    return w & 0xffff0000u;
}

// --- vendor encoder: whole pixel vertices ---

uint32_t* edge_vendor(uint32_t* w, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    const int32_t dx = x1 - x0, dy = y1 - y0;
    uint32_t b = 0, i = 0;
    if (dy) {
        const uint32_t s = (0x10000u / static_cast<uint32_t>(dy)) * static_cast<uint32_t>(dx < 0 ? -dx : dx);
        b = (s >> 5) & 0x7f8, i = s >> 16;
    }
    w[0] = static_cast<uint32_t>(y0 & 0xfff) << 16 | static_cast<uint32_t>(x0 & 0xfff);
    w[1] = kEdgeBase | (dx < 0 ? kEdgeDec : 0u) | b << 16 | b;
    w[2] = b << 16 | i;
    return w + 3;
}

int32_t major_step(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    const int32_t dx = x1 - x0;
    const int32_t i = static_cast<int32_t>(((0x10000u / static_cast<uint32_t>(y1 - y0)) * static_cast<uint32_t>(dx < 0 ? -dx : dx)) >> 16);
    return dx < 0 ? -i : i;
}

// --- GL encoder ---

// An edge from a to b drawn on `rows` rows from row r: left edges start, right edges end at ceil(x - 0.5) of the edge at
// the row centre. X(0) is its first pixel boundary.
struct Edge {
    uint32_t w[3];
    int32_t x_first;
    int32_t step; // signed whole pixels per row
};

constexpr int64_t kMaxS = 0xffffll * 2048 + 2047;
constexpr uint32_t kSlopeTries = 8; // steps of S around the rounded slope

void edge_words(int32_t r, int64_t x0, int64_t S, int64_t E, int32_t sigma, Edge& e) {
    const uint32_t I = static_cast<uint32_t>(S >> 11), B = static_cast<uint32_t>(S & 0x7ff);
    e.w[0] = static_cast<uint32_t>(r & 0xfff) << 16 | static_cast<uint32_t>(x0);
    e.w[1] = kEdgeBase | (sigma < 0 ? kEdgeDec : 0u) | B << 16 | B;
    e.w[2] = (static_cast<uint32_t>(E) & 0xffffu) << 16 | I;
    e.x_first = static_cast<int32_t>(x0 + sigma * floordiv(E - (S >> 1), 2048));
    e.step = sigma * static_cast<int32_t>(I);
}

// The walk of rows r .. r + rows - 1 onto GL's first pixel at or right of each crossing, T_k = ceil(x_k - 0.5): an S near
// the slope and an E inside every row's window, so that ties of pixel centres on the edge fall as GL has them
bool edge_gl(double xa, double ya, double xb, double yb, int32_t r, int32_t rows, Edge& e) {
    const double dy = yb - ya, dx = xb - xa, s = dy != 0.0 ? dx / dy : 0.0;
    // from products of the vertices, exact for snapped positions
    auto target = [&](int32_t k) { return static_cast<int64_t>(dy != 0.0 ? fm::ceil_d(((xa - 0.5) * dy + dx * (r + k + 0.5 - ya)) / dy) : fm::ceil_d(xa - 0.5)); };
    const int32_t sigma = rows >= 2 && s < 0.0 ? -1 : 1;
    const int64_t S0 = rows >= 2 ? rint64(absd(s) * 2048.0) : 0, T0 = target(0);
    const int64_t x0 = T0 < 0 ? 0 : T0 > 0xfff ? 0xfff : T0;
    for (uint32_t i = 0; i <= 2 * kSlopeTries && rows >= 1; ++i) {
        const int64_t S = S0 + (i & 1 ? -1 : 1) * static_cast<int64_t>((i + 1) >> 1);
        if (S < 0 || S > kMaxS || (rows < 2 && S)) continue;
        const int64_t h = S >> 1;
        int64_t lo = -32768, hi = 32767;
        for (int32_t k = 0; k < rows && lo <= hi; ++k) {
            const int64_t a0 = 2048 * (sigma * (target(k) - x0)) + h - k * S;
            lo = a0 > lo ? a0 : lo, hi = a0 + 2047 < hi ? a0 + 2047 : hi;
        }
        if (lo <= hi) {
            edge_words(r, x0, S, (lo + hi) >> 1, sigma, e);
            return true;
        }
    }
    // no walk hits every row: the rounded slope from the first row's crossing
    const double c0 = xa + s * (r + 0.5 - ya) - 0.5;
    const int64_t S = S0, h = S >> 1;
    if (S > kMaxS) return false;
    int64_t x, E;
    if (sigma > 0) { // ceil((C + k S) / 2048) = floor((C + k S + 2047) / 2048)
        const int64_t tot = static_cast<int64_t>(fm::ceil_d(c0 * 2048.0)) + 2047 + h;
        x = floordiv(tot, 2048), E = tot - 2048 * x;
    } else { // ceil(c0 - k S / 2048) = -floor((k S + m) / 2048)
        const int64_t tot = static_cast<int64_t>(fm::floor_d(-c0 * 2048.0)) + h;
        x = -floordiv(tot, 2048), E = tot + 2048 * x;
    }
    // the start inside the 12 bit field, the error takes the rest
    for (; x < 0; ++x) E -= sigma * 2048;
    for (; x > 0xfff; --x) E += sigma * 2048;
    if (E < -32768 || E > 32767) return false;
    edge_words(r, x, S, E, sigma, e);
    return true;
}

// --- splitting ---

float extent(const SetupVertex v[3]) {
    const float x0 = minf(minf(v[0].x, v[1].x), v[2].x), x1 = maxf(maxf(v[0].x, v[1].x), v[2].x);
    const float y0 = minf(minf(v[0].y, v[1].y), v[2].y), y1 = maxf(maxf(v[0].y, v[1].y), v[2].y);
    return maxf(x1 - x0, y1 - y0);
}

// Channels at an edge midpoint, perspective correct with the weights 1/w
uint32_t mid_color(uint32_t a, uint32_t b, float wa, float wb) {
    uint32_t r = 0;
    for (uint32_t s = 0; s < 32; s += 8) {
        const float ca = static_cast<float>(a >> s & 0xff), cb = static_cast<float>(b >> s & 0xff);
        r |= static_cast<uint32_t>((ca * wa + cb * wb) / (wa + wb) + 0.5f) << s;
    }
    return r;
}

// The point at t of the edge from a to b
void lerp(const SetupState& st, const SetupVertex& a, const SetupVertex& b, float t, SetupVertex& m) {
    const float s = 1.0f - t;
    m.x = a.x * s + b.x * t, m.y = a.y * s + b.y * t, m.z = a.z * s + b.z * t, m.rhw = a.rhw * s + b.rhw * t;
    const bool w = a.rhw > 0.0f && b.rhw > 0.0f;
    const float wa = (w ? a.rhw : 1.0f) * s, wb = (w ? b.rhw : 1.0f) * t;
    m.argb = mid_color(a.argb, b.argb, wa, wb), m.spec = mid_color(a.spec, b.spec, wa, wb);
    if (st.perspective && w) {
        m.u = (a.u * wa + b.u * wb) / (wa + wb), m.v = (a.v * wa + b.v * wb) / (wa + wb);
    } else {
        m.u = a.u * s + b.u * t, m.v = a.v * s + b.v * t;
    }
}
void midpoint(const SetupState& st, const SetupVertex& a, const SetupVertex& b, SetupVertex& m) { lerp(st, a, b, 0.5f, m); }

// Halves at the midpoint of the longest edge, the winding kept
void split(const SetupState& st, const SetupVertex v[3], SetupVertex n[2][3]) {
    uint32_t l = 0;
    float best = -1.0f;
    for (uint32_t i = 0; i < 3; ++i) {
        const SetupVertex &a = v[i], &b = v[(i + 1) % 3];
        const float d = maxf(fm::fabs(a.x - b.x), fm::fabs(a.y - b.y));
        if (d > best) best = d, l = i;
    }
    n[0][0] = v[l];
    midpoint(st, v[l], v[(l + 1) % 3], n[0][1]);
    n[0][2] = v[(l + 2) % 3];
    n[1][0] = n[0][1], n[1][1] = v[(l + 1) % 3], n[1][2] = v[(l + 2) % 3];
}

constexpr uint32_t kMaxFogDepth = 6, kMaxDepth = 16, kMaxCutDepth = 64;

// The engine interpolates colours and the fog factor linearly on the screen: split while an edge midpoint differs from
// GL's perspective correct value by more than a 5 bit step
bool fog_split(const SetupState& st, const SetupVertex v[3], uint32_t depth) {
    if (!st.fog || depth >= kMaxFogDepth || extent(v) < 4.0f) return false;
    for (uint32_t i = 0; i < 3; ++i) {
        const SetupVertex &a = v[i], &b = v[(i + 1) % 3];
        if (a.rhw <= 0.0f || b.rhw <= 0.0f) continue;
        const float k = a.rhw / (a.rhw + b.rhw) - 0.5f;
        for (uint32_t s = 0; s < 32; s += 8) {
            const float ca = static_cast<float>(a.argb >> s & 0xff), cb = static_cast<float>(b.argb >> s & 0xff);
            const float fa = static_cast<float>(a.spec >> s & 0xff), fb = static_cast<float>(b.spec >> s & 0xff);
            if (fm::fabs((ca - cb) * k) > 8.0f || fm::fabs((fa - fb) * k) > 8.0f) return true;
        }
    }
    return false;
}


void pieces(const SetupState& st, const SetupVertex v[3], const SetupVertex* planes, uint32_t sat, bool gl, SetupEmit emit, void* ctx, uint32_t depth);

// The value at (x, y) of the plane through an attribute of three vertices
double plane_at(const SetupVertex* p, const double a[3], double x, double y) {
    float px[3], py[3];
    for (uint32_t i = 0; i < 3; ++i) px[i] = p[i].x, py[i] = p[i].y;
    double gx, gy;
    plane(px, py, a, gx, gy);
    return a[0] + gx * (x - px[0]) + gy * (y - py[0]);
}

// Fans of a polygon as pieces with the planes of their source
void fan(const SetupState& st, const SetupVertex* p, uint32_t n, const SetupVertex* planes, uint32_t sat, bool gl, SetupEmit emit, void* ctx, uint32_t depth) {
    for (uint32_t k = 1; k + 1 < n; ++k) {
        const SetupVertex t3[3] = {p[0], p[k], p[k + 1]};
        pieces(st, t3, planes, sat, gl, emit, ctx, depth + 1);
    }
}

// GL clamps colour + secondary colour per fragment: pieces on both sides of where a channel's sum reaches 255, the
// part above saturated; a channel above 255 in all of the piece saturates without a cut
bool spec_cut(const SetupState& st, const SetupVertex v[3], const SetupVertex* planes, uint32_t& sat, bool gl, SetupEmit emit, void* ctx, uint32_t depth) {
    const SetupVertex* P = planes ? planes : v;
    for (uint32_t ch = 0; ch < 3; ++ch) {
        if (sat >> ch & 1) continue;
        double a[3], f[3];
        for (uint32_t i = 0; i < 3; ++i) a[i] = static_cast<double>((P[i].argb >> 8 * ch & 0xff) + (P[i].spec >> 8 * ch & 0xff));
        bool lo = false, hi = false;
        for (uint32_t i = 0; i < 3; ++i) {
            f[i] = plane_at(P, a, v[i].x, v[i].y) - 255.0;
            lo |= f[i] < -1.0, hi |= f[i] > 1.0;
        }
        if (!lo) {
            if (hi) sat |= 1u << ch;
            continue;
        }
        if (!hi) continue;
        for (uint32_t side = 0; side < 2; ++side) {
            const bool above = side;
            SetupVertex p[4];
            uint32_t n = 0;
            for (uint32_t i = 0; i < 3; ++i) {
                const uint32_t j = (i + 1) % 3;
                if (above ? f[i] >= 0.0 : f[i] <= 0.0) p[n++] = v[i];
                if ((f[i] < 0.0 && f[j] > 0.0) || (f[i] > 0.0 && f[j] < 0.0)) lerp(st, v[i], v[j], static_cast<float>(f[i] / (f[i] - f[j])), p[n++]);
            }
            fan(st, p, n, P, above ? sat | 1u << ch : sat, gl, emit, ctx, depth);
        }
        return true;
    }
    return false;
}

// The parts on both sides of the pixel boundary y = cut (rows) or x = cut
void cut(const SetupState& st, const SetupVertex v[3], const SetupVertex* planes, uint32_t sat, bool rows, bool gl, SetupEmit emit, void* ctx, uint32_t depth) {
    auto c = [rows](const SetupVertex& p) { return rows ? p.y : p.x; };
    const float lo = minf(minf(c(v[0]), c(v[1])), c(v[2])), hi = maxf(maxf(c(v[0]), c(v[1])), c(v[2]));
    const float at = static_cast<float>(fm::floor_d((fm::ceil_d(lo - 0.5) + fm::ceil_d(hi - 0.5)) * 0.5));
    for (uint32_t side = 0; side < 2; ++side) {
        const bool below = !side;
        SetupVertex p[4];
        uint32_t n = 0;
        for (uint32_t i = 0; i < 3; ++i) {
            const SetupVertex &a = v[i], &b = v[(i + 1) % 3];
            const bool ia = below ? c(a) <= at : c(a) >= at, ib = below ? c(b) <= at : c(b) >= at;
            if (ia) p[n++] = a;
            if (ia != ib && c(a) != at && c(b) != at) {
                lerp(st, a, b, (at - c(a)) / (c(b) - c(a)), p[n]);
                (rows ? p[n].y : p[n].x) = at, ++n;
            }
        }
        fan(st, p, n, planes ? planes : v, sat, gl, emit, ctx, depth);
    }
}

// Splits (fog, the vendor's texture extent) take planes of their own vertices; cuts keep those of their source
void pieces(const SetupState& st, const SetupVertex v[3], const SetupVertex* planes, uint32_t sat, bool gl, SetupEmit emit, void* ctx, uint32_t depth) {
    if (depth < kMaxDepth && ((st.tex && extent(v) > kSetupMaxTexExtent) || fog_split(st, v, depth))) {
        SetupVertex n[2][3];
        split(st, v, n);
        pieces(st, n[0], nullptr, 0, gl, emit, ctx, depth + 1);
        pieces(st, n[1], nullptr, 0, gl, emit, ctx, depth + 1);
        return;
    }
    if (st.spec_add && depth < kMaxCutDepth && spec_cut(st, v, planes, sat, gl, emit, ctx, depth)) return;
    // a step or start that does not fit its field: pieces of fewer rows or columns, at last single pixels that need none
    if (gl && depth < kMaxCutDepth) {
        uint32_t w[kSetupMaxWords];
        double err = 0.0;
        const uint32_t r = setup_gl(st, v, w, st.tex ? &err : nullptr, planes, sat);
        if (r == kSetupRows || r == kSetupCols) {
            cut(st, v, planes, sat, r == kSetupRows, gl, emit, ctx, depth);
            return;
        }
        // texture coordinates drifting further than the filter hides: halves of the longer side
        if (err > st.tex_drift && extent(v) > 2.0f) {
            const float w0 = maxf(maxf(v[0].x, v[1].x), v[2].x) - minf(minf(v[0].x, v[1].x), v[2].x);
            const float h0 = maxf(maxf(v[0].y, v[1].y), v[2].y) - minf(minf(v[0].y, v[1].y), v[2].y);
            cut(st, v, planes, sat, h0 >= w0, gl, emit, ctx, depth);
            return;
        }
    }
    emit(ctx, v, planes ? planes : v, sat);
}

// Half a pixel step in x and y of an attribute: k = 0.5 / det
float half_step(float a0, float a1, float a2, float ex, float ey, float k) { return ((a1 - a0) * ex + (a2 - a0) * ey) * k; }

uint32_t shift_packed(const uint32_t c[3], uint32_t i, float ex, float ey, float k) {
    uint32_t r = 0;
    for (uint32_t s = 0; s < 32; s += 8) {
        const float a0 = static_cast<float>(c[0] >> s & 0xff), a1 = static_cast<float>(c[1] >> s & 0xff), a2 = static_cast<float>(c[2] >> s & 0xff);
        const float f = fm::clamp(static_cast<float>(c[i] >> s & 0xff) + half_step(a0, a1, a2, ex, ey, k) + 0.5f, 0.0f, 255.0f);
        r |= static_cast<uint32_t>(f) << s;
    }
    return r;
}

} // namespace

uint32_t setup_color(const SetupState& st, const SetupVertex& v, uint32_t sat) {
    if (!st.spec_add) return v.argb;
    uint32_t r = v.argb & 0xff000000u;
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t sum = (v.argb >> 8 * i & 0xff) + (v.spec >> 8 * i & 0xff);
        r |= (sum < 255 && !(sat >> i & 1) ? sum : 255) << 8 * i;
    }
    return r;
}

uint32_t setup_attr_words(const SetupState& st) {
    return (st.z ? 3u : 0u) + (st.tex ? 3u + (st.perspective ? 2u : 0u) : 0u) + (st.color ? (st.color_rgb ? 4u : 5u) : 0u);
}

uint32_t setup_vendor(const SetupState& st, const SetupVertex v[3], uint32_t* out) {
    int32_t x[3], y[3];
    for (uint32_t i = 0; i < 3; ++i) x[i] = rint(v[i].x), y[i] = rint(v[i].y);
    uint32_t o[3];
    sort3(y, o);
    const uint32_t t = o[0], m = o[1], b = o[2];
    if (y[t] == y[b]) return 0;
    const int32_t cross = (x[b] - x[t]) * (y[m] - y[t]) - (x[m] - x[t]) * (y[b] - y[t]);
    if (!cross) return 0;
    const uint32_t rbit = cross > 0 ? kHdrRight : 0u;
    const double sdir = cross > 0 ? -1.0 : 1.0;
    const int32_t step = major_step(x[t], y[t], x[b], y[b]); // y gradients follow the major edge's whole pixel x step
    uint32_t flags = 0, attrs[16], *a = attrs;
    double gx, gy, val[3];

    if (st.z) {
        flags |= kHdrZ;
        for (uint32_t i = 0; i < 3; ++i) val[i] = v[i].z;
        plane(x, y, val, gx, gy);
        *a++ = static_cast<uint32_t>(rint(v[t].z * static_cast<double>(1 << 23)));
        *a++ = static_cast<uint32_t>(rint((gy + step * gx) * static_cast<double>(1 << 24)));
        *a++ = static_cast<uint32_t>(rint(sdir * gx * static_cast<double>(1 << 24)));
    }
    if (st.tex) {
        const double tw = static_cast<double>(1u << st.log2w) * 16.0, th = static_cast<double>(1u << st.log2h) * 16.0;
        double wn[3] = {1.0, 1.0, 1.0}, uu[3], vv[3], ux, uy, vx, vy;
        float uo = 0.0f, vo = 0.0f;
        flags |= kHdrTex;
        if (!st.clamp) // whole texture repeats keep the 12.4 coordinates small
            uo = fm::trunc(minf(minf(v[0].u, v[1].u), v[2].u)), vo = fm::trunc(minf(minf(v[0].v, v[1].v), v[2].v));
        if (st.perspective) {
            const double mx = maxf(maxf(v[0].rhw, v[1].rhw), v[2].rhw);
            int e = frexp_e(mx);
            if (ldexp_d(mx, -e) == 0.5) --e; // largest 1/w into (0.5, 1]
            flags |= kHdrW;
            for (uint32_t i = 0; i < 3; ++i) wn[i] = ldexp_d(v[i].rhw, -e);
        }
        for (uint32_t i = 0; i < 3; ++i) uu[i] = rint((v[i].u - uo) * tw * wn[i]), vv[i] = rint((v[i].v - vo) * th * wn[i]);
        plane(x, y, uu, ux, uy);
        plane(x, y, vv, vx, vy);
        *a++ = s16(static_cast<int32_t>(vv[t])) << 16 | s16(static_cast<int32_t>(uu[t]));
        *a++ = grad_word((uy + step * ux) * 16, sdir * ux * 16);
        *a++ = grad_word((vy + step * vx) * 16, sdir * vx * 16);
        if (st.perspective) {
            double ws[3], wx, wy;
            const double g[4] = {ux, uy, vx, vy};
            for (uint32_t i = 0; i < 3; ++i) ws[i] = wn[i] * static_cast<double>(1 << 15);
            plane(x, y, ws, wx, wy);
            *a++ = lod_word(g, st.levels, st.lod_shift) | ((static_cast<uint32_t>(rint(ws[t])) >> 1) & 0xffff);
            *a++ = grad_word(wy + step * wx, sdir * wx);
        }
    }
    if (st.color) {
        static constexpr uint32_t kShift[4] = {16, 8, 0, 24}; // R G B A
        const uint32_t n = st.color_rgb ? 3 : 4;
        flags |= st.color_rgb ? kHdrColorRgb : kHdrColor;
        *a++ = st.flat ? v[st.provoking].argb : v[t].argb;
        for (uint32_t i = 0; i < n; ++i) {
            if (st.flat) {
                *a++ = 0;
                continue;
            }
            for (uint32_t k = 0; k < 3; ++k) val[k] = static_cast<double>(v[k].argb >> kShift[i] & 0xff);
            plane(x, y, val, gx, gy);
            *a++ = grad_word((gy + step * gx) * 256, sdir * gx * 256);
        }
    }

    const uint32_t last = static_cast<uint32_t>((y[m] == y[t] || y[m] >= y[b] ? y[b] : y[m]) - 1);
    uint32_t* w = out;
    *w++ = kHdrFirst | flags | rbit | (last & 0xfff);
    w = edge_vendor(w, x[t], y[t], x[b], y[b]);
    for (uint32_t* p = attrs; p < a; ++p) *w++ = *p;
    if (y[m] == y[t]) {
        w = edge_vendor(w, x[m], y[m], x[b], y[b]);
    } else {
        w = edge_vendor(w, x[t], y[t], x[m], y[m]);
        if (y[m] < y[b]) {
            *w++ = kHdrNext | rbit | (static_cast<uint32_t>(y[b] - 1) & 0xfff);
            w = edge_vendor(w, x[m], y[m], x[b], y[b]);
        }
    }
    *w++ = kSetupClose;
    return static_cast<uint32_t>(w - out);
}

// Rows [ceil(y_top - 0.5), ceil(y_bottom - 0.5)); attributes from the plane through the vertices at the centre of the
// major edge's first pixel, the walk of the edges as in edge_gl
uint32_t setup_gl(const SetupState& st, const SetupVertex v[3], uint32_t* out, double* tex_err, const SetupVertex* planes, uint32_t sat) {
    float x[3], y[3];
    for (uint32_t i = 0; i < 3; ++i) x[i] = v[i].x, y[i] = v[i].y;
    uint32_t o[3];
    sort3(y, o);
    const uint32_t t = o[0], m = o[1], b = o[2];
    const int32_t r0 = fm::d2i(fm::ceil_d(y[t] - 0.5)), rm = fm::d2i(fm::ceil_d(y[m] - 0.5)), re = fm::d2i(fm::ceil_d(y[b] - 0.5));
    if (r0 >= re || r0 < 0 || re > static_cast<int32_t>(kMaxCoord) + 1) return 0;
    const double cross = (static_cast<double>(x[b]) - x[t]) * (static_cast<double>(y[m]) - y[t]) - (static_cast<double>(x[m]) - x[t]) * (static_cast<double>(y[b]) - y[t]);
    if (cross == 0.0) return 0;
    const bool right = cross > 0.0;
    const uint32_t rbit = right ? kHdrRight : 0u;
    const double sdir = right ? -1.0 : 1.0;
    Edge major, minor1, minor2;
    const int32_t mid = rm < re ? rm : re;
    if (!edge_gl(x[t], y[t], x[b], y[b], r0, re - r0, major)) return kSetupRows;
    if (rm == r0) {
        if (!edge_gl(x[m], y[m], x[b], y[b], r0, re - r0, minor1)) return kSetupRows;
    } else {
        if (!edge_gl(x[t], y[t], x[m], y[m], r0, mid - r0, minor1)) return kSetupRows;
        if (rm < re && !edge_gl(x[m], y[m], x[b], y[b], rm, re - rm, minor2)) return kSetupRows;
    }
    // the reference pixel: first of the span on the major edge's side, row r0; attributes from the planes' vertices
    const SetupVertex* P = planes ? planes : v;
    float xp[3], yp[3];
    for (uint32_t i = 0; i < 3; ++i) xp[i] = P[i].x, yp[i] = P[i].y;
    const double px = (right ? major.x_first - 1 : major.x_first) + 0.5 - xp[0], py = r0 + 0.5 - yp[0];
    const int32_t step = major.step;
    // steps or starts beyond their fields: pieces of fewer rows or columns; one row needs no row step, a single pixel
    // no pixel step, and its start lies on it
    const float xl = minf(minf(x[0], x[1]), x[2]), xr = maxf(maxf(x[0], x[1]), x[2]);
    const bool one_row = re - r0 == 1, one_col = fm::ceil_d(xr - 0.5) - fm::ceil_d(xl - 0.5) <= 1.0;
    bool rows_cut = false, cols_cut = false, bad_start = false;
    auto row_step = [&](double d, double lim) {
        if (one_row) return 0.0;
        rows_cut |= absd(d) > lim;
        return d;
    };
    auto px_step = [&](double d, double lim) { // the carries of the major edge use it too: single pixels saturate
        if (absd(d) <= lim) return d;
        cols_cut |= !one_col, rows_cut |= one_col && !one_row;
        return clampd(d, -lim, lim);
    };
    uint32_t flags = 0, attrs[16], *a = attrs;
    double gx, gy, val[3];
    auto at = [&](const double* a3, double ax, double ay) { return a3[0] + ax * px + ay * py; };

    if (st.z) {
        constexpr double kZ = 65535.0 / 65536.0 * (1 << 24);
        flags |= kHdrZ;
        for (uint32_t i = 0; i < 3; ++i) val[i] = fm::clamp(P[i].z, 0.0f, 1.0f);
        plane(xp, yp, val, gx, gy);
        constexpr double kLim = 2147483647.0;
        const double z0 = at(val, gx, gy) * kZ, dy = row_step((gy + step * gx) * kZ, kLim), dx = px_step(sdir * gx * kZ, kLim);
        bad_start |= z0 < -1.0 || z0 > 2.0 * 4294967295.0; // an extrapolated start beyond the field
        *a++ = static_cast<uint32_t>(rint(clampd(z0, 0.0, 2.0 * 4294967295.0) * 0.5));
        *a++ = static_cast<uint32_t>(static_cast<int32_t>(rint(dy))), *a++ = static_cast<uint32_t>(static_cast<int32_t>(rint(dx)));
    }
    if (st.tex) {
        const double tw = static_cast<double>(1u << st.log2w) * 16.0, th = static_cast<double>(1u << st.log2h) * 16.0;
        double wn[3] = {1.0, 1.0, 1.0}, uu[3], vv[3], ux, uy, vx, vy;
        double uo = 0.0, vo = 0.0;
        flags |= kHdrTex;
        // whole repeats off the coordinates; clamped ones all beyond an edge stay beyond it
        auto rebase = [&](float a, float b, float c) {
            const double lo = minf(minf(a, b), c), hi = maxf(maxf(a, b), c);
            if (!st.clamp) return fm::floor_d(lo);
            return lo >= 1.0 ? fm::floor_d(lo) - 1.0 : hi <= 0.0 ? fm::ceil_d(hi) : 0.0;
        };
        uo = rebase(v[0].u, v[1].u, v[2].u), vo = rebase(v[0].v, v[1].v, v[2].v);
        int e = 0;
        if (st.perspective) {
            const double mx = maxf(maxf(v[0].rhw, v[1].rhw), v[2].rhw);
            e = frexp_e(mx);
            if (ldexp_d(mx, -e) == 0.5) --e;
            flags |= kHdrW;
            for (uint32_t i = 0; i < 3; ++i) wn[i] = ldexp_d(v[i].rhw, -e);
        }
        // the planes of u w, v w and w, w normalized for the piece
        double pu[3], pv[3], ws[3], wx, wy;
        for (uint32_t i = 0; i < 3; ++i) {
            const double wp = st.perspective ? ldexp_d(P[i].rhw, -e) : 1.0;
            uu[i] = (v[i].u - uo) * tw * wn[i], vv[i] = (v[i].v - vo) * th * wn[i];
            pu[i] = (P[i].u - uo) * tw * wp, pv[i] = (P[i].v - vo) * th * wp, ws[i] = wp * static_cast<double>(1 << 15);
        }
        plane(xp, yp, pu, ux, uy), plane(xp, yp, pv, vx, vy), plane(xp, yp, ws, wx, wy);
        const double u0 = at(pu, ux, uy), v0 = at(pv, vx, vy), w0 = at(ws, wx, wy);
        bad_start |= !fits16(u0) || !fits16(v0) || (st.perspective && (w0 < 0.0 || w0 > 131071.0));
        *a++ = s16(rint(sat16(v0))) << 16 | s16(rint(sat16(u0)));
        *a++ = grad_word(row_step((uy + step * ux) * 16, 32767.0), px_step(sdir * ux * 16, 32767.0));
        *a++ = grad_word(row_step((vy + step * vx) * 16, 32767.0), px_step(sdir * vx * 16, 32767.0));
        if (st.perspective) {
            const uint32_t lod = (st.level < 15 ? st.level : 15) << 28 | 0x08000000u;
            *a++ = lod | ((static_cast<uint32_t>(rint(clampd(w0, 0.0, 131071.0))) >> 1) & 0xffff);
            *a++ = grad_word(row_step(wy + step * wx, 32767.0), px_step(sdir * wx, 32767.0));
        }
        // texels the rounded steps add up to across the piece (u w and w for perspective), at the level drawn
        if (tex_err) {
            auto res = [](double d) { return absd(d - rint(d)); };
            const double nx = xr - xl + 1.0, ny = re - r0, ry = one_row ? 0.0 : ny;
            auto walk = [&](double gx, double gy, double scale) { return (res(sdir * gx * scale) * (nx + ry) + res((gy + step * gx) * scale) * ry); };
            double e = maxd(walk(ux, uy, 16), walk(vx, vy, 16)) / 256;
            if (st.perspective) {
                double wmin = 1.0, umax = 0.0;
                for (uint32_t i = 0; i < 3; ++i) wmin = mind(wmin, wn[i]), umax = maxd(umax, maxd(absd(uu[i]), absd(vv[i])) / (16 * wn[i]));
                e = (e + umax * (walk(wx, wy, 1) + 1.0) / 32768) / wmin;
            }
            *tex_err = e / static_cast<double>(1u << (st.level < 15 ? st.level : 15));
        }
    }
    if (st.color) {
        static constexpr uint32_t kShift[4] = {16, 8, 0, 24}; // R G B A
        const uint32_t n = st.color_rgb ? 3 : 4;
        uint32_t start = 0, grads[4];
        flags |= st.color_rgb ? kHdrColorRgb : kHdrColor;
        for (uint32_t i = 0; i < 4; ++i) { // the secondary colour summed, channels at 255 in all of the piece saturated
            const uint32_t sh = kShift[i];
            for (uint32_t k = 0; k < 3; ++k)
                val[k] = sh < 24 && (sat >> (sh / 8) & 1) ? 255.0 : static_cast<double>((P[k].argb >> sh & 0xff) + (st.spec_add && sh < 24 ? P[k].spec >> sh & 0xff : 0));
            plane(xp, yp, val, gx, gy);
            if (st.flat) gx = gy = 0.0;
            const double c0 = at(val, gx, gy), dy = row_step((gy + step * gx) * 256, i < n ? 32767.0 : 1e300), dx = i < n ? px_step(sdir * gx * 256, 32767.0) : 0.0;
            bad_start |= i < n && (c0 < -0.5 || c0 > 255.5); // 8 bits without a sign at the reference pixel
            // the 8.8 accumulators truncate: the start rounded up keeps exact values exact and centres the error
            start |= static_cast<uint32_t>(fm::ceil_d(clampd(c0, 0.0, 255.0) - 1.0 / 64)) << sh;
            grads[i] = grad_word(dy, dx);
        }
        *a++ = start;
        for (uint32_t i = 0; i < n; ++i) *a++ = grads[i];
    }
    if (rows_cut || (bad_start && !one_row)) return kSetupRows;
    if (cols_cut || (bad_start && !one_col)) return kSetupCols;

    const uint32_t last = static_cast<uint32_t>((rm == r0 || rm >= re ? re : rm) - 1);
    uint32_t* w = out;
    *w++ = kHdrFirst | flags | rbit | last;
    for (uint32_t i = 0; i < 3; ++i) *w++ = major.w[i];
    for (uint32_t* p = attrs; p < a; ++p) *w++ = *p;
    for (uint32_t i = 0; i < 3; ++i) *w++ = minor1.w[i];
    if (rm != r0 && rm < re) {
        *w++ = kHdrNext | rbit | static_cast<uint32_t>(re - 1);
        for (uint32_t i = 0; i < 3; ++i) *w++ = minor2.w[i];
    }
    *w++ = kSetupClose;
    return static_cast<uint32_t>(w - out);
}

void setup_center(const SetupState& st, SetupVertex v[3], bool color, bool spec) {
    const float x1 = v[1].x - v[0].x, y1 = v[1].y - v[0].y, x2 = v[2].x - v[0].x, y2 = v[2].y - v[0].y;
    const float det = x1 * y2 - x2 * y1;
    const float ex = y2 - x2, ey = x1 - y1; // d(gx + gy) = (da1 * (y2 - x2) + da2 * (x1 - y1)) / det
    if (fm::fabs(det) < 1e-6f) return;
    const float k = 0.5f / det;
    uint32_t c[3];
    if (st.z) {
        const float d = half_step(v[0].z, v[1].z, v[2].z, ex, ey, k);
        for (uint32_t i = 0; i < 3; ++i) v[i].z = fm::clamp(v[i].z + d, 0.0f, 1.0f);
    }
    if (color && !st.flat) {
        for (uint32_t i = 0; i < 3; ++i) c[i] = v[i].argb;
        for (uint32_t i = 0; i < 3; ++i) v[i].argb = shift_packed(c, i, ex, ey, k);
    }
    if (spec && !st.flat) {
        for (uint32_t i = 0; i < 3; ++i) c[i] = v[i].spec;
        for (uint32_t i = 0; i < 3; ++i) v[i].spec = shift_packed(c, i, ex, ey, k);
    }
    if (!st.tex) return;
    if (!st.perspective) {
        const float du = half_step(v[0].u, v[1].u, v[2].u, ex, ey, k), dv = half_step(v[0].v, v[1].v, v[2].v, ex, ey, k);
        for (uint32_t i = 0; i < 3; ++i) v[i].u += du, v[i].v += dv;
        return;
    }
    float q[3];
    for (uint32_t i = 0; i < 3; ++i) q[i] = v[i].rhw;
    const float d = half_step(q[0], q[1], q[2], ex, ey, k);
    for (uint32_t i = 0; i < 3; ++i)
        if (q[i] + d <= 0.0f) return;
    const float du = half_step(v[0].u * q[0], v[1].u * q[1], v[2].u * q[2], ex, ey, k);
    const float dv = half_step(v[0].v * q[0], v[1].v * q[1], v[2].v * q[2], ex, ey, k);
    for (uint32_t i = 0; i < 3; ++i) {
        const float rq = 1.0f / (q[i] + d);
        v[i].u = (v[i].u * q[i] + du) * rq, v[i].v = (v[i].v * q[i] + dv) * rq, v[i].rhw = q[i] + d;
    }
}

void setup_pieces(const SetupState& st, const SetupVertex v[3], bool gl, SetupEmit emit, void* ctx) {
    SetupVertex c[3] = {v[0], v[1], v[2]};
    if (st.flat)
        for (uint32_t i = 0; i < 3; ++i) c[i].argb = v[st.provoking].argb, c[i].spec = v[st.provoking].spec;
    pieces(st, c, nullptr, 0, gl, emit, ctx, 0);
}

} // namespace fb::trident
