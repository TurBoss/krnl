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

// GL's level of the triangle: the engine draws level exponent - 1
uint32_t gl_lod(const SetupState& st) { return (st.level < 6 ? st.level + 1 : 7) << 28 | 0x08000000u; }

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
    int32_t x0, x_first; // the start column, X(0)
    int32_t step; // signed whole pixels per row
};

constexpr int64_t kMaxS = 0xffffll * 2048 + 2047;
constexpr uint32_t kSlopeTries = 8; // steps of S around the rounded slope

void edge_words(int32_t r, int64_t x0, int64_t S, int64_t E, int32_t sigma, Edge& e) {
    const uint32_t I = static_cast<uint32_t>(S >> 11), B = static_cast<uint32_t>(S & 0x7ff);
    e.w[0] = static_cast<uint32_t>(r & 0xfff) << 16 | static_cast<uint32_t>(x0);
    e.w[1] = kEdgeBase | (sigma < 0 ? kEdgeDec : 0u) | B << 16 | B;
    e.w[2] = (static_cast<uint32_t>(E) & 0xffffu) << 16 | I;
    e.x0 = static_cast<int32_t>(x0), e.x_first = static_cast<int32_t>(x0 + sigma * floordiv(E - (S >> 1), 2048));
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


struct Run;
void pieces(Run& r, const SetupVertex v[3], const SetupVertex* planes, uint32_t sat, uint32_t depth);

// The value at (x, y) of the plane through an attribute of three vertices
double plane_at(const SetupVertex* p, const double a[3], double x, double y) {
    float px[3], py[3];
    for (uint32_t i = 0; i < 3; ++i) px[i] = p[i].x, py[i] = p[i].y;
    double gx, gy;
    plane(px, py, a, gx, gy);
    return a[0] + gx * (x - px[0]) + gy * (y - py[0]);
}

// What the pieces of one triangle go to
struct Run {
    const SetupState& st;
    bool gl;
    SetupEmit emit;
    void* ctx;
    bool dropped = false; // a piece that the setup takes nowhere
};

// Fans of a polygon as pieces with the planes of their source
void fan(Run& r, const SetupVertex* p, uint32_t n, const SetupVertex* planes, uint32_t sat, uint32_t depth) {
    for (uint32_t k = 1; k + 1 < n; ++k) {
        const SetupVertex t3[3] = {p[0], p[k], p[k + 1]};
        pieces(r, t3, planes, sat, depth + 1);
    }
}

// GL clamps colour + secondary colour per fragment: pieces on both sides of where a channel's sum reaches 255, the
// part above saturated; a channel above 255 in all of the piece saturates without a cut
bool spec_cut(Run& r, const SetupVertex v[3], const SetupVertex* planes, uint32_t& sat, uint32_t depth) {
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
                if ((f[i] < 0.0 && f[j] > 0.0) || (f[i] > 0.0 && f[j] < 0.0)) lerp(r.st, v[i], v[j], static_cast<float>(f[i] / (f[i] - f[j])), p[n++]);
            }
            fan(r, p, n, P, above ? sat | 1u << ch : sat, depth);
        }
        return true;
    }
    return false;
}

// The parts on both sides of the pixel boundary y = cut (rows) or x = cut
void cut(Run& r, const SetupVertex v[3], const SetupVertex* planes, uint32_t sat, bool rows, uint32_t depth) {
    auto c = [rows](const SetupVertex& p) { return rows ? p.y : p.x; };
    const float lo = minf(minf(c(v[0]), c(v[1])), c(v[2])), hi = maxf(maxf(c(v[0]), c(v[1])), c(v[2]));
    // the boundary between the middle rows or columns: GL's pixel centres, the vendor's whole pixel vertices
    const double r0 = r.gl ? fm::ceil_d(lo - 0.5) : rint(lo), r1 = r.gl ? fm::ceil_d(hi - 0.5) : rint(hi);
    const float at = static_cast<float>(fm::floor_d((r0 + r1) * 0.5));
    for (uint32_t side = 0; side < 2; ++side) {
        const bool below = !side;
        SetupVertex p[4];
        uint32_t n = 0;
        for (uint32_t i = 0; i < 3; ++i) {
            const SetupVertex &a = v[i], &b = v[(i + 1) % 3];
            const bool ia = below ? c(a) <= at : c(a) >= at, ib = below ? c(b) <= at : c(b) >= at;
            if (ia) p[n++] = a;
            if (ia != ib && c(a) != at && c(b) != at) {
                lerp(r.st, a, b, (at - c(a)) / (c(b) - c(a)), p[n]);
                (rows ? p[n].y : p[n].x) = at, ++n;
            }
        }
        fan(r, p, n, planes ? planes : v, sat, depth);
    }
}

// Splits (fog, the vendor's texture extent) take planes of their own vertices; cuts keep those of their source
void pieces(Run& r, const SetupVertex v[3], const SetupVertex* planes, uint32_t sat, uint32_t depth) {
    const SetupState& st = r.st;
    if (depth < kMaxDepth && ((st.tex && extent(v) > kSetupMaxTexExtent) || fog_split(st, v, depth))) {
        SetupVertex n[2][3];
        split(st, v, n);
        pieces(r, n[0], nullptr, 0, depth + 1);
        pieces(r, n[1], nullptr, 0, depth + 1);
        return;
    }
    if (st.spec_add && depth < kMaxCutDepth && spec_cut(r, v, planes, sat, depth)) return;
    // a step or start that does not fit its field: pieces of fewer rows or columns, at last single pixels that need none
    if (r.gl && depth < kMaxCutDepth) { // the GL encoder checks its fields and the texture drift first
        uint32_t w[kSetupMaxWords];
        double err = 0.0;
        const uint32_t k = setup_gl(st, v, w, st.tex ? &err : nullptr, planes, sat);
        if (k == kSetupRows || k == kSetupCols) return cut(r, v, planes, sat, k == kSetupRows, depth);
        // texture coordinates drifting further than the filter hides: halves of the longer side
        if (err > st.tex_drift && extent(v) > 2.0f) {
            const float w0 = maxf(maxf(v[0].x, v[1].x), v[2].x) - minf(minf(v[0].x, v[1].x), v[2].x);
            const float h0 = maxf(maxf(v[0].y, v[1].y), v[2].y) - minf(minf(v[0].y, v[1].y), v[2].y);
            return cut(r, v, planes, sat, h0 >= w0, depth);
        }
    }
    const uint32_t k = r.emit(r.ctx, v, planes ? planes : v, sat);
    if (k != kSetupRows && k != kSetupCols) return;
    if (depth < kMaxCutDepth) return cut(r, v, planes, sat, k == kSetupRows, depth);
    r.dropped = true;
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

uint32_t setup_vendor(const SetupState& st, const SetupVertex v[3], uint32_t* out, bool hal) {
    const bool fit = !hal;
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
    // a gradient beyond its field: fewer rows or columns; one row needs no row step, single pixels saturate
    const bool one_row = y[b] - y[t] == 1;
    const int32_t xl = x[0] < x[1] ? (x[0] < x[2] ? x[0] : x[2]) : (x[1] < x[2] ? x[1] : x[2]);
    const int32_t xr = x[0] > x[1] ? (x[0] > x[2] ? x[0] : x[2]) : (x[1] > x[2] ? x[1] : x[2]);
    const bool one_col = xr - xl <= 1;
    bool rows_cut = false, cols_cut = false;
    auto row = [&](double d, double lim) {
        if (!fit) return d; // the vendor's words, wrapped
        rows_cut |= !one_row && absd(d) > lim;
        return clampd(d, -lim, lim);
    };
    auto col = [&](double d, double lim) {
        if (!fit) return d;
        if (absd(d) > lim) cols_cut |= !one_col, rows_cut |= one_col && !one_row;
        return clampd(d, -lim, lim);
    };
    auto grad = [&](double dy, double dx) { return grad_word(row(dy, 32767.0), col(dx, 32767.0)); };

    if (st.z) {
        flags |= kHdrZ;
        for (uint32_t i = 0; i < 3; ++i) val[i] = v[i].z;
        plane(x, y, val, gx, gy);
        constexpr double kLim = 2147483647.0;
        *a++ = static_cast<uint32_t>(rint(v[t].z * static_cast<double>(1 << 23)));
        *a++ = static_cast<uint32_t>(rint(row((gy + step * gx) * static_cast<double>(1 << 24), kLim)));
        *a++ = static_cast<uint32_t>(rint(col(sdir * gx * static_cast<double>(1 << 24), kLim)));
    }
    if (st.tex) {
        const double tw = static_cast<double>(1u << st.log2w) * 16.0, th = static_cast<double>(1u << st.log2h) * 16.0;
        double wn[3] = {1.0, 1.0, 1.0}, uu[3], vv[3], ux, uy, vx, vy;
        float uo = 0.0f, vo = 0.0f;
        flags |= kHdrTex;
        // whole texture repeats keep the 12.4 coordinates small; clamped ones all beyond an edge stay beyond it
        auto rebase = [&](float p, float q, float r) {
            const float lo = minf(minf(p, q), r), hi = maxf(maxf(p, q), r);
            if (!st.clamp) return fm::trunc(lo);
            return lo >= 1.0f ? fm::floor(lo) - 1.0f : hi <= 0.0f ? fm::ceil(hi) : 0.0f;
        };
        uo = rebase(v[0].u, v[1].u, v[2].u), vo = rebase(v[0].v, v[1].v, v[2].v);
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
        *a++ = s16(static_cast<int32_t>(fit ? sat16(vv[t]) : vv[t])) << 16 | s16(static_cast<int32_t>(fit ? sat16(uu[t]) : uu[t]));
        *a++ = grad((uy + step * ux) * 16, sdir * ux * 16);
        *a++ = grad((vy + step * vx) * 16, sdir * vx * 16);
        if (st.perspective) {
            double ws[3], wx, wy;
            const double g[4] = {ux, uy, vx, vy};
            for (uint32_t i = 0; i < 3; ++i) ws[i] = wn[i] * static_cast<double>(1 << 15);
            plane(x, y, ws, wx, wy);
            if (one_row && one_col) wx = wy = 0.0; // a pixel: its start
            // W stays positive on what the walk covers: each edge a row late, its run of a row beyond the vertices
            double run = 0.0;
            for (uint32_t i = 0; i < 3; ++i) {
                const int32_t dx = x[(i + 1) % 3] - x[i], dy = y[(i + 1) % 3] - y[i];
                if (dy) run = maxd(run, absd(static_cast<double>(dx) / dy));
            }
            if (fit && mind(mind(ws[0], ws[1]), ws[2]) - absd(wx) * (run + 1.0) - absd(wy) <= 0.0 && !(one_row && one_col)) (one_col ? rows_cut : cols_cut) = true;
            *a++ = (hal ? lod_word(g, st.levels, st.lod_shift) : gl_lod(st)) | ((static_cast<uint32_t>(rint(ws[t])) >> 1) & 0xffff);
            *a++ = grad(wy + step * wx, sdir * wx);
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
            *a++ = grad((gy + step * gx) * 256, sdir * gx * 256);
        }
    }
    if (rows_cut) return kSetupRows;
    if (cols_cut) return kSetupCols;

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
    // the reference column: the major edge's start, row r0 (right majors step once before their first pixel); attributes
    // from the planes' vertices
    const SetupVertex* P = planes ? planes : v;
    float xp[3], yp[3];
    for (uint32_t i = 0; i < 3; ++i) xp[i] = P[i].x, yp[i] = P[i].y;
    const int32_t step = major.step;
    // steps or starts beyond their fields: pieces of fewer rows or columns; one row needs no row step, one column no
    // pixel step, its start lies on its pixels
    const float xl = minf(minf(x[0], x[1]), x[2]), xr = maxf(maxf(x[0], x[1]), x[2]);
    const bool one_row = re - r0 == 1, one_col = fm::ceil_d(xr - 0.5) - fm::ceil_d(xl - 0.5) <= 1.0;
    const double px = (one_col ? fm::ceil_d(xl - 0.5) : major.x0) + 0.5 - xp[0], py = r0 + 0.5 - yp[0];
    auto sx = [one_col](double g) { return one_col ? 0.0 : g; }; // x gradient of the steps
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
        // Z16 truncates the accumulator: half a step rounds it
        const double z0 = at(val, gx, gy) * kZ + 128.0, dy = row_step((gy + step * sx(gx)) * kZ, kLim), dx = px_step(sdir * sx(gx) * kZ, kLim);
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
        *a++ = grad_word(row_step((uy + step * sx(ux)) * 16, 32767.0), px_step(sdir * sx(ux) * 16, 32767.0));
        *a++ = grad_word(row_step((vy + step * sx(vx)) * 16, 32767.0), px_step(sdir * sx(vx) * 16, 32767.0));
        if (st.perspective) {
            *a++ = gl_lod(st) | ((static_cast<uint32_t>(rint(clampd(w0, 0.0, 131071.0))) >> 1) & 0xffff);
            *a++ = grad_word(row_step(wy + step * sx(wx), 32767.0), px_step(sdir * sx(wx), 32767.0));
        }
        // texels the rounded steps add up to across the piece (u w and w for perspective), at the level drawn
        if (tex_err) {
            auto res = [](double d) { return absd(d - rint(d)); };
            const double nx = xr - xl + 1.0, ny = re - r0, ry = one_row ? 0.0 : ny;
            auto walk = [&](double gx, double gy, double scale) { return (res(sdir * sx(gx) * scale) * (nx + ry) + res((gy + step * sx(gx)) * scale) * ry); };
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
            const double c0 = at(val, gx, gy), dy = row_step((gy + step * sx(gx)) * 256, i < n ? 32767.0 : 1e300), dx = i < n ? px_step(sdir * sx(gx) * 256, 32767.0) : 0.0;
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

// --- vertex setup (port of mesa-remeber tr_setup_vtx, the vendor's fn 0xB00D58C0) ---

namespace {

// x * 2^frac rounded half to even, modulo 2^32 (the vendor's magic add)
uint32_t vtx_magic(double x, int frac) { return static_cast<uint32_t>(rint64(ldexp_d(x, frac))); }
float vtx_exp_add(float f, uint32_t e) {
    const uint32_t b = fm::bits(f);
    return b & 0x7fffffffu ? fm::from_bits(b + (e << 23)) : 0.0f;
}
uint32_t vtx_pos(float c) { return fm::bits(c) & 0x80000000u ? 0u : vtx_magic(c, 0) << 4; }
int32_t iabs(int32_t v) { return v < 0 ? -v : v; }
int32_t vtx_spread(const uint32_t a[3]) {
    const int32_t d0 = iabs(static_cast<int32_t>(a[1] - a[0])), d1 = iabs(static_cast<int32_t>(a[2] - a[1])), d2 = iabs(static_cast<int32_t>(a[2] - a[0]));
    return d0 > d1 ? (d0 > d2 ? d0 : d2) : (d1 > d2 ? d1 : d2);
}
// Mode word bits 7:0: top, middle and bottom slot, the shared rows
uint32_t vtx_order(const uint32_t y[3]) {
    uint32_t t, m, b;
    if (y[0] < y[1]) {
        if (y[1] < y[2]) t = 0, m = 1, b = 2;
        else if (y[0] < y[2]) t = 0, m = 2, b = 1;
        else t = 2, m = 0, b = 1;
    } else if (y[1] < y[2]) {
        if (y[0] < y[2]) t = 1, m = 0, b = 2;
        else t = 1, m = 2, b = 0;
    } else {
        t = 2, m = 1, b = 0;
    }
    uint32_t o = t << 4 | m << 2 | b;
    if (!((y[t] ^ y[m]) & ~0xfu)) o |= kVtxTieTop;
    if (!((y[m] ^ y[b]) & ~0xfu)) o |= kVtxTieBottom;
    return o;
}
// Texture coordinates rebased by trunc(min) once one reaches |u| >= 2, each step rounded to a float as the vendor's
void vtx_rebase(float u[3]) {
    if (!((fm::bits(u[0]) | fm::bits(u[1]) | fm::bits(u[2])) & 0x40000000u)) return;
    const double k = fm::trunc(minf(u[0], minf(u[1], u[2])));
    for (uint32_t i = 0; i < 3; ++i) u[i] = static_cast<float>(static_cast<double>(u[i]) - k);
}

} // namespace

uint32_t setup_vtx(const SetupState& st, const SetupVertex v[3], uint32_t* out, bool hal) {
    uint32_t x[3], y[3], z[3], col[3], uu[3] = {}, vv[3] = {}, w[3] = {};
    for (uint32_t i = 0; i < 3; ++i) {
        x[i] = vtx_pos(v[i].x), y[i] = vtx_pos(v[i].y), z[i] = vtx_magic(v[i].z, 20);
        col[i] = st.flat ? v[st.provoking].argb : v[i].argb;
    }
    const int32_t cross = static_cast<int32_t>((y[2] - y[1]) * (x[1] - x[0]) - (x[2] - x[1]) * (y[1] - y[0]));
    if (!cross) return 0;
    for (uint32_t i = 0; i < 3; ++i) { // the decision of the vendor's fn 0xB00D52A0
        const uint32_t j = (i + 1) % 3;
        if (iabs(static_cast<int32_t>(x[j] - x[i])) > static_cast<int32_t>(kVtxLimit << 4) || iabs(static_cast<int32_t>(y[j] - y[i])) > static_cast<int32_t>(kVtxLimit << 4)) return 0;
    }
    if (st.z && vtx_spread(z) > static_cast<int32_t>(kVtxRange)) return 0;
    if (st.tex) {
        float u[3], tv[3];
        for (uint32_t i = 0; i < 3; ++i) u[i] = v[i].u, tv[i] = v[i].v;
        vtx_rebase(u), vtx_rebase(tv);
        uint32_t adj = 0;
        if (st.perspective) {
            uint32_t mx = 0;
            for (uint32_t i = 0; i < 3; ++i) {
                const uint32_t b = fm::bits(v[i].rhw) & 0x7fffffffu;
                mx = b > mx ? b : mx;
            }
            adj = (0x3f800000u - mx) & 0xff800000u;
        }
        for (uint32_t i = 0; i < 3; ++i) {
            float a = u[i], b = tv[i];
            if (st.perspective) {
                const float rhw = fm::from_bits(fm::bits(v[i].rhw) + adj);
                a = static_cast<float>(static_cast<double>(a) * rhw), b = static_cast<float>(static_cast<double>(b) * rhw);
                w[i] = vtx_magic(rhw, 15);
            }
            uu[i] = vtx_magic(vtx_exp_add(a, st.log2w), 4), vv[i] = vtx_magic(vtx_exp_add(b, st.log2h), 4);
        }
        if (vtx_spread(uu) + vtx_spread(vv) > static_cast<int32_t>(kVtxRange)) return 0;
        if (!hal && st.perspective) { // W positive where the walk covers (see setup_vendor), else the edge setup's cuts
            int32_t px[3], py[3];
            double a[3], gx, gy, run = 0.0, lo = 1e300;
            for (uint32_t i = 0; i < 3; ++i) px[i] = static_cast<int32_t>(x[i] >> 4), py[i] = static_cast<int32_t>(y[i] >> 4), a[i] = w[i], lo = mind(lo, a[i]);
            plane(px, py, a, gx, gy);
            for (uint32_t i = 0; i < 3; ++i) {
                const int32_t dx = px[(i + 1) % 3] - px[i], dy = py[(i + 1) % 3] - py[i];
                if (dy) run = maxd(run, absd(static_cast<double>(dx) / dy));
            }
            if (lo - absd(gx) * (run + 1.0) - absd(gy) <= 0.0) return 0;
        }
        if (!hal && st.levels > 1) { // the engine's level (the HAL's LOD formula on its gradients) only where it is GL's
            int32_t px[3], py[3];
            double a[3], b[3], g[4];
            for (uint32_t i = 0; i < 3; ++i) px[i] = static_cast<int32_t>(x[i] >> 4), py[i] = static_cast<int32_t>(y[i] >> 4), a[i] = static_cast<int16_t>(uu[i]), b[i] = static_cast<int16_t>(vv[i]);
            plane(px, py, a, g[0], g[1]), plane(px, py, b, g[2], g[3]);
            const uint32_t e = lod_word(g, st.levels, 0) >> 28;
            if ((e ? e - 1 : 0) != (st.level < st.levels - 1 ? st.level : st.levels - 1)) return 0;
        }
    }
    uint32_t* o = out + 1;
    out[0] = kVtxFull | (st.z ? kVtxZOn : 0u) | (st.color ? kVtxColorOn : 0u) | (st.tex ? kVtxTexOn | (st.perspective ? kVtxWOn : 0u) : 0u) | vtx_order(y);
    for (uint32_t i = 0; i < 3; ++i) {
        if (st.z) *o++ = z[i];
        if (st.color) *o++ = col[i];
        if (st.tex) {
            *o++ = vv[i] << 16 | (uu[i] & 0xffffu);
            if (st.perspective) *o++ = w[i];
        }
        *o++ = y[i] << 16 | (x[i] & 0xffffu);
    }
    return static_cast<uint32_t>(o - out);
}

void setup_snap(const SetupState& st, SetupVertex v[3], const SetupVertex planes[3], bool spec) {
    float px[3], py[3], sx[3], sy[3];
    for (uint32_t i = 0; i < 3; ++i) {
        px[i] = planes[i].x, py[i] = planes[i].y;
        v[i].x = static_cast<float>(rint(v[i].x)), v[i].y = static_cast<float>(rint(v[i].y));
        sx[i] = v[i].x + 0.5f, sy[i] = v[i].y + 0.5f;
    }
    const double det = static_cast<double>(px[1] - px[0]) * (py[2] - py[0]) - static_cast<double>(px[2] - px[0]) * (py[1] - py[0]);
    if (absd(det) < 1e-6) return;
    double a[3], gx, gy;
    auto put = [&](uint32_t i) { return a[0] + gx * (sx[i] - px[0]) + gy * (sy[i] - py[0]); }; // the plane at a centre
    auto packed = [&](uint32_t SetupVertex::*m) {
        uint32_t r[3] = {};
        for (uint32_t sh = 0; sh < 32; sh += 8) {
            for (uint32_t i = 0; i < 3; ++i) a[i] = static_cast<double>(planes[i].*m >> sh & 0xff);
            plane(px, py, a, gx, gy);
            for (uint32_t i = 0; i < 3; ++i) r[i] |= static_cast<uint32_t>(clampd(put(i) + 0.5, 0.0, 255.0)) << sh;
        }
        for (uint32_t i = 0; i < 3; ++i) v[i].*m = r[i];
    };
    if (st.z) {
        for (uint32_t i = 0; i < 3; ++i) a[i] = planes[i].z;
        plane(px, py, a, gx, gy);
        // Z16 truncates z * 2^16: half a step rounds it
        for (uint32_t i = 0; i < 3; ++i) v[i].z = static_cast<float>(clampd(put(i), 0.0, 1.0) * (65535.0 / 65536.0) + 0.5 / 65536.0);
    }
    if (st.color && !st.flat) packed(&SetupVertex::argb);
    if (spec && !st.flat) packed(&SetupVertex::spec);
    if (!st.tex) return;
    double q[3] = {1.0, 1.0, 1.0}, u[3], t[3];
    if (st.perspective) {
        for (uint32_t i = 0; i < 3; ++i) a[i] = planes[i].rhw;
        plane(px, py, a, gx, gy);
        for (uint32_t i = 0; i < 3; ++i) q[i] = put(i);
        for (uint32_t i = 0; i < 3; ++i)
            if (q[i] <= 0.0) return;
    }
    for (uint32_t i = 0; i < 3; ++i) a[i] = planes[i].u * (st.perspective ? planes[i].rhw : 1.0f);
    plane(px, py, a, gx, gy);
    for (uint32_t i = 0; i < 3; ++i) u[i] = put(i) / q[i];
    for (uint32_t i = 0; i < 3; ++i) a[i] = planes[i].v * (st.perspective ? planes[i].rhw : 1.0f);
    plane(px, py, a, gx, gy);
    for (uint32_t i = 0; i < 3; ++i) t[i] = put(i) / q[i];
    for (uint32_t i = 0; i < 3; ++i) {
        v[i].u = static_cast<float>(u[i]), v[i].v = static_cast<float>(t[i]);
        if (st.perspective) v[i].rhw = static_cast<float>(q[i]);
    }
}

bool setup_pieces(const SetupState& st, const SetupVertex v[3], bool gl, SetupEmit emit, void* ctx, const SetupVertex* planes) {
    SetupVertex c[3] = {v[0], v[1], v[2]}, p[3];
    if (planes) p[0] = planes[0], p[1] = planes[1], p[2] = planes[2];
    if (st.flat)
        for (uint32_t i = 0; i < 3; ++i) c[i].argb = p[i].argb = v[st.provoking].argb, c[i].spec = p[i].spec = v[st.provoking].spec;
    Run r{st, gl, emit, ctx};
    pieces(r, c, planes ? p : nullptr, 0, 0);
    return !r.dropped;
}

} // namespace fb::trident
