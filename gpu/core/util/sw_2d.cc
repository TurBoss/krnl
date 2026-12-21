// Software 2D fills, copies, composition and text (rivr JIT on JIT-enabled targets, C++ fallback otherwise)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/util/sw_2d.h"
#include "abi/endian.h"
#include "core/util/sw_2d_jit.h"
#include "core/util/sw_pool.h"
#include "core/vec.h"

namespace gpu::sw2d {

namespace {

using abi::CompOp;
using abi::Fmt2d;

// Premultiplied or straight components, 65535 = 1.0
struct Px {
    uint16_t r, g, b, a;
};

uint32_t div65535(uint32_t t) { // rounds to nearest, t < 2^32 - 2^16
    t += 0x8000u;
    return (t + (t >> 16)) >> 16;
}
uint16_t mul(uint32_t a, uint32_t b) { return static_cast<uint16_t>(div65535(a * b)); }

template <uint32_t N> struct Widen {
    uint16_t v[1u << N];
    constexpr Widen() : v{} {
        const uint32_t max = (1u << N) - 1u;
        for (uint32_t i = 0; i <= max; ++i) v[i] = static_cast<uint16_t>((i * 65535u + max / 2) / max);
    }
};
constexpr Widen<5> kW5;
constexpr Widen<6> kW6;

uint16_t widen(uint32_t v, Chan2d c, uint16_t absent) {
    v = v >> c.shift & ((1u << c.bits) - 1u);
    switch (c.bits) {
    case 8: return static_cast<uint16_t>(v * 257u);
    case 5: return kW5.v[v];
    case 6: return kW6.v[v];
    case 10: return static_cast<uint16_t>((v * 65535u + 511u) / 1023u);
    case 4: return static_cast<uint16_t>(v * 4369u);
    case 2: return static_cast<uint16_t>(v * 21845u);
    case 1: return v ? 65535 : 0;
    default: return absent;
    }
}
uint32_t narrow(uint32_t v, Chan2d c) { return div65535(v * ((1u << c.bits) - 1u)) << c.shift; }

uint32_t load(const volatile uint8_t* p, uint32_t bytes) {
    switch (bytes) {
    case 4: return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(p));
    case 2: return abi::le16_to_cpu(*reinterpret_cast<const volatile uint16_t*>(p));
    case 3: return p[0] | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16;
    default: return p[0];
    }
}
void store(volatile uint8_t* p, uint32_t bytes, uint32_t v) {
    switch (bytes) {
    case 4: *reinterpret_cast<volatile uint32_t*>(p) = abi::cpu_to_le32(v); break;
    case 2: *reinterpret_cast<volatile uint16_t*>(p) = abi::cpu_to_le16(static_cast<uint16_t>(v)); break;
    case 3:
        p[2] = static_cast<uint8_t>(v >> 16);
        p[1] = static_cast<uint8_t>(v >> 8);
        [[fallthrough]];
    default: p[0] = static_cast<uint8_t>(v);
    }
}

volatile uint8_t* at(const Surf& s, uint32_t x, uint32_t y) {
    return s.p + size_t{y} * s.pitch + size_t{x} * fmt2d(s.fmt).bytes();
}

Px unpack(uint32_t v, const Fmt2dInfo& f) {
    return {widen(v, f.r, 0), widen(v, f.g, 0), widen(v, f.b, 0), widen(v, f.a, 65535)};
}
uint32_t pack(const Px& c, const Fmt2dInfo& f) {
    return narrow(c.r, f.r) | narrow(c.g, f.g) | narrow(c.b, f.b) | narrow(c.a, f.a);
}

Px read_px(const Surf& s, uint32_t x, uint32_t y) {
    const Fmt2dInfo& f = fmt2d(s.fmt);
    if (f.bpp == 1) return {0, 0, 0, static_cast<uint16_t>(s.p[size_t{y} * s.pitch + x / 8] >> (7 - x % 8) & 1 ? 65535 : 0)};
    return unpack(load(at(s, x, y), f.bytes()), f);
}

// Straight ARGB8888 as premultiplied components.
Px premultiply(uint32_t argb) {
    const uint32_t a = (argb >> 24) * 257u;
    return {mul((argb >> 16 & 0xff) * 257u, a), mul((argb >> 8 & 0xff) * 257u, a), mul((argb & 0xff) * 257u, a),
            static_cast<uint16_t>(a)};
}

struct Tap {
    uint32_t i0, i1, f;
};

int64_t ifloor(double v) {
    const auto i = static_cast<int64_t>(v);
    return static_cast<double>(i) > v ? i - 1 : i;
}

Tap tap(const Axis& a, uint32_t i, bool linear) {
    double u = a.u0 + a.du * i;
    if (linear) {
        const double lo = a.lo, hi = a.hi - 1;
        u -= 0.5;
        u = u < lo ? lo : u > hi ? hi : u;
        const int64_t q = ifloor(u * 256.0 + 0.5);
        const auto i0 = static_cast<uint32_t>(q >> 8);
        return {i0, i0 + 1 < static_cast<uint32_t>(a.hi) ? i0 + 1 : i0, static_cast<uint32_t>(q & 0xff)};
    }
    u += kNearestBias;
    const uint32_t k = u < a.lo ? a.lo : u >= a.hi ? a.hi - 1 : static_cast<uint32_t>(ifloor(u));
    return {k, k, 0};
}

bool inside_axis(const Axis a[2], uint32_t w, uint32_t h, uint32_t& sx, uint32_t& sy) {
    if (a[0].du != 1.0 || a[1].du != 1.0) return false;
    const int64_t x = ifloor(a[0].u0), y = ifloor(a[1].u0);
    if (x < a[0].lo || y < a[1].lo || x + w > a[0].hi || y + h > a[1].hi) return false;
    sx = static_cast<uint32_t>(x), sy = static_cast<uint32_t>(y);
    return true;
}

#if defined(GPU_HAVE_RIVR_JIT) && GPU_HAVE_RIVR_JIT
uint32_t px_to_argb8888(const Px& c) {
    return narrow(c.a, {24, 8}) | narrow(c.r, {16, 8}) | narrow(c.g, {8, 8}) | narrow(c.b, {0, 8});
}
#else
constexpr uint32_t kSpan = 64;

void read_span(const Surf& s, const Tap* x, Tap y, uint32_t n, Px* out) {
    const Fmt2dInfo& f = fmt2d(s.fmt);
    const uint32_t bytes = f.bytes();
    if (f.bpp >= 8) {
        const volatile uint8_t* row = at(s, 0, y.i0);
        for (uint32_t i = 0; i < n; ++i) out[i] = unpack(load(row + size_t{x[i].i0} * bytes, bytes), f);
    } else {
        for (uint32_t i = 0; i < n; ++i) out[i] = read_px(s, x[i].i0, y.i0);
    }
}

void read_linear(const Surf& s, const Tap* x, Tap y, uint32_t n, Px* out) {
    for (uint32_t i = 0; i < n; ++i) {
        const Tap& t = x[i];
        const Px p[4] = {read_px(s, t.i0, y.i0), read_px(s, t.i1, y.i0), read_px(s, t.i0, y.i1), read_px(s, t.i1, y.i1)};
        const uint32_t w[4] = {(256 - t.f) * (256 - y.f), t.f * (256 - y.f), (256 - t.f) * y.f, t.f * y.f};
        uint32_t r = 0x8000, g = 0x8000, b = 0x8000, a = 0x8000;
        for (uint32_t k = 0; k < 4; ++k) r += p[k].r * w[k], g += p[k].g * w[k], b += p[k].b * w[k], a += p[k].a * w[k];
        out[i] = {static_cast<uint16_t>(r >> 16), static_cast<uint16_t>(g >> 16), static_cast<uint16_t>(b >> 16),
                  static_cast<uint16_t>(a >> 16)};
    }
}

enum class Factor : uint8_t { kZero, kOne, kAlpha, kInvAlpha };
struct OpFactors {
    Factor s, d;
};
constexpr OpFactors kOps[] = {
    {Factor::kZero, Factor::kZero},     {Factor::kOne, Factor::kZero},      {Factor::kZero, Factor::kOne},
    {Factor::kOne, Factor::kInvAlpha},  {Factor::kInvAlpha, Factor::kOne},  {Factor::kAlpha, Factor::kZero},
    {Factor::kZero, Factor::kAlpha},    {Factor::kInvAlpha, Factor::kZero}, {Factor::kZero, Factor::kInvAlpha},
    {Factor::kAlpha, Factor::kInvAlpha}, {Factor::kInvAlpha, Factor::kAlpha}, {Factor::kInvAlpha, Factor::kInvAlpha},
    {Factor::kOne, Factor::kOne},
};
static_assert(sizeof(kOps) / sizeof(kOps[0]) == static_cast<uint32_t>(CompOp::kCount));

uint32_t factor(Factor f, uint32_t a) {
    return f == Factor::kZero ? 0 : f == Factor::kOne ? 65535 : f == Factor::kAlpha ? a : 65535 - a;
}

uint16_t blend_ch(uint32_t s, uint32_t fs, uint32_t d, uint32_t fd) {
    const uint64_t t = uint64_t{s} * fs + uint64_t{d} * fd;
    return t >= 65535ull * 65535ull ? 65535 : static_cast<uint16_t>(div65535(static_cast<uint32_t>(t)));
}

void blend_span(volatile uint8_t* p, const Fmt2dInfo& f, CompOp op, const Px* s, uint32_t n) {
    const uint32_t bytes = f.bytes();
    const OpFactors o = kOps[static_cast<uint32_t>(op)];
    if (o.s == Factor::kOne && o.d == Factor::kZero) {
        for (uint32_t i = 0; i < n; ++i, p += bytes) store(p, bytes, pack(s[i], f));
        return;
    }
    for (uint32_t i = 0; i < n; ++i, p += bytes) {
        const Px d = unpack(load(p, bytes), f);
        const uint32_t fs = factor(o.s, d.a), fd = factor(o.d, s[i].a);
        const Px r = {blend_ch(s[i].r, fs, d.r, fd), blend_ch(s[i].g, fs, d.g, fd), blend_ch(s[i].b, fs, d.b, fd),
                      blend_ch(s[i].a, fs, d.a, fd)};
        store(p, bytes, pack(r, f));
    }
}

void scale_span(Px* s, uint32_t n, const Px& c) {
    for (uint32_t i = 0; i < n; ++i) s[i] = {mul(s[i].r, c.r), mul(s[i].g, c.g), mul(s[i].b, c.b), mul(s[i].a, c.a)};
}
#endif

} // namespace

bool inside(const Quad& q, uint32_t& sx, uint32_t& sy) { return inside_axis(q.s, q.w, q.h, sx, sy); }

void fill(const Surf& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    const uint32_t bytes = fmt2d(d.fmt).bytes();
#if defined(GPU_HAVE_RIVR_JIT) && GPU_HAVE_RIVR_JIT
    if (w >= 16 && (bytes == 1 || bytes == 2 || bytes == 4)) {
        if (const jit::FillRowFn fn = jit::lookup_fill(static_cast<uint8_t>(bytes))) {
            const int nt = (uint64_t{w} * h >= 65536 && h >= 32) ? sw_pool::ncpus() : 1;
            if (nt > 1) {
                sw_pool::parallel(nt, [&](int tid) {
                    const uint32_t r0 = (uint32_t(tid) * h) / uint32_t(nt);
                    const uint32_t r1 = (uint32_t(tid + 1) * h) / uint32_t(nt);
                    for (uint32_t r = r0; r < r1; ++r) fn(at(d, x, y + r), pixel, w);
                });
            } else {
                for (uint32_t r = 0; r < h; ++r) fn(at(d, x, y + r), pixel, w);
            }
            return;
        }
    }
#endif
    for (uint32_t r = 0; r < h; ++r) {
        volatile uint8_t* p = at(d, x, y + r);
        uint32_t i = 0;
        if (bytes == 3) {
            for (; i < w; ++i) store(p + size_t{i} * 3, 3, pixel);
            continue;
        }
        uint64_t v = bytes == 4 ? abi::cpu_to_le32(pixel)
                   : bytes == 2 ? abi::cpu_to_le16(static_cast<uint16_t>(pixel)) * 0x00010001u
                                : (pixel & 0xffu) * 0x01010101u;
        v |= v << 32;
        for (; i < w && (reinterpret_cast<uintptr_t>(p + size_t{i} * bytes) & 7); ++i) store(p + size_t{i} * bytes, bytes, pixel);
        for (; w - i >= 8 / bytes; i += 8 / bytes) *reinterpret_cast<volatile uint64_t*>(p + size_t{i} * bytes) = v;
        for (; i < w; ++i) store(p + size_t{i} * bytes, bytes, pixel);
    }
}

void copy(const Surf& d, uint32_t dx, uint32_t dy, const Surf& s, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t bytes = fmt2d(d.fmt).bytes();
    const size_t n = size_t{w} * bytes;
    const uintptr_t da0 = reinterpret_cast<uintptr_t>(at(d, dx, dy));
    const uintptr_t sa0 = reinterpret_cast<uintptr_t>(at(s, sx, sy));
    const bool back = da0 > sa0;
#if defined(GPU_HAVE_RIVR_JIT) && GPU_HAVE_RIVR_JIT
    // Non-overlapping fast path using rivr JIT SIMD MemCopy.
    const uintptr_t dist0 = back ? da0 - sa0 : sa0 - da0;
    if (n >= 64 && dist0 >= n) {
        if (const jit::CopyRowFn fn = jit::lookup_copy()) {
            const uintptr_t d_end = da0 + uintptr_t{h} * d.pitch;
            const uintptr_t s_end = sa0 + uintptr_t{h} * s.pitch;
            const bool disjoint = d_end <= sa0 || s_end <= da0;
            const int nt = (disjoint && uint64_t{n} * h >= 262144 && h >= 32) ? sw_pool::ncpus() : 1;
            if (nt > 1) {
                sw_pool::parallel(nt, [&](int tid) {
                    const uint32_t r0 = (uint32_t(tid) * h) / uint32_t(nt);
                    const uint32_t r1 = (uint32_t(tid + 1) * h) / uint32_t(nt);
                    for (uint32_t r = r0; r < r1; ++r) fn(at(d, dx, dy + r), at(s, sx, sy + r), n);
                });
            } else {
                for (uint32_t i = 0; i < h; ++i) {
                    const uint32_t r = back ? h - 1 - i : i;
                    fn(at(d, dx, dy + r), at(s, sx, sy + r), n);
                }
            }
            return;
        }
    }
#endif
    for (uint32_t i = 0; i < h; ++i) {
        const uint32_t r = back ? h - 1 - i : i;
        volatile uint8_t* dp = at(d, dx, dy + r);
        const volatile uint8_t* sp = at(s, sx, sy + r);
        const uintptr_t both = reinterpret_cast<uintptr_t>(dp) | reinterpret_cast<uintptr_t>(sp);
        const uintptr_t dist = back ? reinterpret_cast<uintptr_t>(dp) - reinterpret_cast<uintptr_t>(sp)
                                    : reinterpret_cast<uintptr_t>(sp) - reinterpret_cast<uintptr_t>(dp);
        const size_t unit = !(both & 7) && dist >= 8 ? 8 : !(both & 3) && dist >= 4 ? 4 : !(both & 1) && bytes == 2 ? 2 : 1;
        const size_t whole = n / unit;
        auto one = [&](size_t i0) {
            if (unit == 8) reinterpret_cast<volatile uint64_t*>(dp)[i0] = reinterpret_cast<const volatile uint64_t*>(sp)[i0];
            else if (unit == 4) reinterpret_cast<volatile uint32_t*>(dp)[i0] = reinterpret_cast<const volatile uint32_t*>(sp)[i0];
            else if (unit == 2) reinterpret_cast<volatile uint16_t*>(dp)[i0] = reinterpret_cast<const volatile uint16_t*>(sp)[i0];
            else dp[i0] = sp[i0];
        };
        auto tail = [&] {
            if (bytes == 4 && n % unit)
                reinterpret_cast<volatile uint32_t*>(dp)[n / 4 - 1] = reinterpret_cast<const volatile uint32_t*>(sp)[n / 4 - 1];
            else if (back)
                for (size_t k = n; k-- > whole * unit;) dp[k] = sp[k];
            else
                for (size_t k = whole * unit; k < n; ++k) dp[k] = sp[k];
        };
        if (back) {
            tail();
            for (size_t k = whole; k-- > 0;) one(k);
        } else {
            for (size_t k = 0; k < whole; ++k) one(k);
            tail();
        }
    }
}

bool composite(const Surf& d, const Paint& p, const Surf& src, const Surf& mask, const Quad* q, size_t n) {
    const Fmt2dInfo &df = fmt2d(d.fmt), &sf = fmt2d(src.fmt);
    if (p.op == CompOp::kDst) return true;
    const bool straight = p.flags & abi::kCompStraight, linear = p.flags & abi::kCompLinear;
    const bool plain = p.has_src && !p.has_mask && p.color == 0xffffffffu && (!straight || !sf.a.bits);
    const bool clear = p.op == CompOp::kClear || (!p.has_src && !p.has_mask && p.op == CompOp::kSrc);
    const Px c = p.has_src || straight ? premultiply(p.color) : Px{widen(p.color, {16, 8}, 0), widen(p.color, {8, 8}, 0),
                                                                   widen(p.color, {0, 8}, 0), widen(p.color, {24, 8}, 0)};
#if !defined(GPU_HAVE_RIVR_JIT) || !GPU_HAVE_RIVR_JIT
    Vec<Tap> sx, mx;
#endif
    for (; n; --n, ++q) {
        if (clear) {
            fill(d, q->x, q->y, q->w, q->h, p.op == CompOp::kClear ? 0 : pack(c, df));
            continue;
        }
        uint32_t ux = 0, uy = 0, mx0 = 0, my0 = 0;
        if (plain && inside(*q, ux, uy)) {
            if (p.op == CompOp::kSrc && fmt2d_same_layout(d.fmt, src.fmt) && (!df.a.bits || sf.a.bits)) {
                copy(d, q->x, q->y, src, ux, uy, q->w, q->h);
                continue;
            }
        }
#if defined(GPU_HAVE_RIVR_JIT) && GPU_HAVE_RIVR_JIT
        const bool mlin = linear && fmt2d(mask.fmt).bpp != 1;
        const bool src1to1 = p.has_src && !linear && inside_axis(q->s, q->w, q->h, ux, uy);
        const bool msk1to1 = p.has_mask && !mlin && inside_axis(q->m, q->w, q->h, mx0, my0);
        const int64_t s_u0 = ifloor((q->s[0].u0 + (linear ? -0.5 : kNearestBias)) * 65536.0);
        const int64_t s_du = ifloor(q->s[0].du * 65536.0 + 0.5);
        const int64_t m_u0 = ifloor((q->m[0].u0 + (mlin ? -0.5 : kNearestBias)) * 65536.0);
        const int64_t m_du = ifloor(q->m[0].du * 65536.0 + 0.5);
        auto axis_in_bounds = [&](int64_t u0, int64_t du, int32_t lo, int32_t hi, bool lin) -> bool {
            if (hi - lo <= (lin ? 1 : 0)) return false;
            const int64_t u1 = u0 + int64_t{q->w - 1} * du;
            const int64_t minU = u0 < u1 ? u0 : u1;
            const int64_t maxU = u0 > u1 ? u0 : u1;
            const int64_t loFp = int64_t{lo} << 16;
            const int64_t hiFp = (int64_t{hi - (lin ? 1 : 0)} << 16) - (lin ? 0x100 : 1);
            return minU >= loFp && maxU <= hiFp;
        };
        uint16_t jflags = 0;
        if (p.has_src) {
            jflags |= jit::kFlagHasSrc;
            if (linear) jflags |= jit::kFlagSrcLinear;
            else if (!src1to1) jflags |= jit::kFlagSrcSampled;
            if (!src1to1 && axis_in_bounds(s_u0, s_du, q->s[0].lo, q->s[0].hi, linear)) jflags |= jit::kFlagSrcInBounds;
            if (p.color != 0xffffffffu) jflags |= jit::kFlagModColor;
            if (straight) jflags |= jit::kFlagStraightSrc;
        }
        if (p.has_mask) {
            jflags |= jit::kFlagHasMask;
            if (mlin) jflags |= jit::kFlagMskLinear;
            else if (!msk1to1) jflags |= jit::kFlagMskSampled;
            if (!msk1to1 && axis_in_bounds(m_u0, m_du, q->m[0].lo, q->m[0].hi, mlin)) jflags |= jit::kFlagMskInBounds;
        }
        const jit::SpanFn span = jit::lookup_or_compile(p.op, d.fmt, src.fmt, mask.fmt, jflags);
        if (!span) return false;

        const uint32_t col8 = px_to_argb8888(c);
        const Fmt2dInfo& mf = fmt2d(mask.fmt);
        auto run_rows = [&](uint32_t y0, uint32_t y1) {
            for (uint32_t y = y0; y < y1; ++y) {
                jit::SpanArgs args{};
                args.dst = at(d, q->x, q->y + y);
                args.color = col8;
                args.n = q->w;
                if (p.has_src) {
                    if (src1to1) {
                        args.src0 = sf.bpp == 1 ? src.p + size_t{uy + y} * src.pitch : at(src, ux, uy + y);
                        args.src_x0 = ux;
                    } else {
                        const Tap sy = tap(q->s[1], y, linear);
                        args.src0 = src.p + size_t{sy.i0} * src.pitch;
                        args.src1 = src.p + size_t{sy.i1} * src.pitch;
                        args.s_u0 = s_u0;
                        args.s_du = s_du;
                        args.s_lo = q->s[0].lo;
                        args.s_hi = q->s[0].hi;
                        args.sy_f = sy.f;
                    }
                }
                if (p.has_mask) {
                    if (msk1to1) {
                        args.msk0 = mf.bpp == 1 ? mask.p + size_t{my0 + y} * mask.pitch : at(mask, mx0, my0 + y);
                        args.msk_x0 = mx0;
                    } else {
                        const Tap my = tap(q->m[1], y, mlin);
                        args.msk0 = mask.p + size_t{my.i0} * mask.pitch;
                        args.msk1 = mask.p + size_t{my.i1} * mask.pitch;
                        args.m_u0 = m_u0;
                        args.m_du = m_du;
                        args.m_lo = q->m[0].lo;
                        args.m_hi = q->m[0].hi;
                        args.my_f = my.f;
                    }
                }
                span(&args);
            }
        };
        const int nt = (uint64_t{q->w} * q->h >= 65536 && q->h >= 32) ? sw_pool::ncpus() : 1;
        if (nt > 1) {
            sw_pool::parallel(nt, [&](int tid) {
                const uint32_t y0 = (uint32_t(tid) * q->h) / uint32_t(nt);
                const uint32_t y1 = (uint32_t(tid + 1) * q->h) / uint32_t(nt);
                run_rows(y0, y1);
            });
        } else {
            run_rows(0, q->h);
        }
#else
        if ((p.has_src && !sx.resize(q->w)) || (p.has_mask && !mx.resize(q->w))) return false;
        const bool mlin = linear && fmt2d(mask.fmt).bpp != 1;
        for (uint32_t i = 0; i < q->w; ++i) {
            if (p.has_src) sx[i] = tap(q->s[0], i, linear);
            if (p.has_mask) mx[i] = tap(q->m[0], i, mlin);
        }
        for (uint32_t y = 0; y < q->h; ++y) {
            const Tap sy = tap(q->s[1], y, linear), my = tap(q->m[1], y, mlin);
            volatile uint8_t* row = at(d, q->x, q->y + y);
            for (uint32_t x = 0; x < q->w; x += kSpan) {
                const uint32_t k = q->w - x < kSpan ? q->w - x : kSpan;
                Px s[kSpan], m[kSpan];
                if (p.has_src) {
                    (linear ? read_linear : read_span)(src, sx.data() + x, sy, k, s);
                    if (straight && sf.a.bits)
                        for (uint32_t i = 0; i < k; ++i)
                            s[i] = {mul(s[i].r, s[i].a), mul(s[i].g, s[i].a), mul(s[i].b, s[i].a), s[i].a};
                    if (p.color != 0xffffffffu) scale_span(s, k, c);
                } else {
                    for (uint32_t i = 0; i < k; ++i) s[i] = c;
                }
                if (p.has_mask) {
                    (mlin ? read_linear : read_span)(mask, mx.data() + x, my, k, m);
                    for (uint32_t i = 0; i < k; ++i)
                        s[i] = {mul(s[i].r, m[i].a), mul(s[i].g, m[i].a), mul(s[i].b, m[i].a), mul(s[i].a, m[i].a)};
                }
                blend_span(row + size_t{x} * df.bytes(), df, p.op, s, k);
            }
        }
#endif
    }
    return true;
}

void text(const Surf& d, const Surf& atlas, bool background, const Glyph* g, size_t n) {
    const Fmt2dInfo &df = fmt2d(d.fmt), &af = fmt2d(atlas.fmt);
#if defined(GPU_HAVE_RIVR_JIT) && GPU_HAVE_RIVR_JIT
    if (!n) return;
    // Hoist JIT span lookups out of the per-glyph loop (eliminates per-glyph cache lock).
    const uint16_t bgFlag = background ? jit::kFlagTextBg : 0u;
    const jit::SpanFn spanMask = jit::lookup_or_compile(CompOp::kOver, d.fmt, Fmt2d::kNative, atlas.fmt,
                                                        static_cast<uint16_t>(jit::kFlagHasMask | bgFlag));
    const jit::SpanFn spanBlank = background ? jit::lookup_or_compile(CompOp::kOver, d.fmt, Fmt2d::kNative, atlas.fmt, bgFlag) : nullptr;
    auto draw_glyph = [&](const Glyph& gl) {
        const Px fg = premultiply(gl.fg), bg = background ? premultiply(gl.bg) : Px{0, 0, 0, 0};
        const uint32_t bpx = pack(bg, df);
        const bool solid = background && bg.a == 65535;
        if (gl.blank) {
            if (solid) fill(d, gl.x, gl.y, gl.w, gl.h, bpx);
            if (!background || solid) return;
        }
        const jit::SpanFn span = gl.blank ? spanBlank : spanMask;
        if (!span) return;
        const uint32_t fg8 = gl.blank ? 0u : px_to_argb8888(fg);
        const uint32_t bg8 = background ? px_to_argb8888(bg) : 0u;
        for (uint32_t y = 0; y < gl.h; ++y) {
            jit::SpanArgs args{};
            args.dst = at(d, gl.x, gl.y + y);
            args.color = fg8;
            args.bg_color = bg8;
            args.n = gl.w;
            if (!gl.blank) {
                args.msk0 = af.bpp == 1 ? atlas.p + size_t{gl.ay + y} * atlas.pitch : at(atlas, gl.ax, gl.ay + y);
                args.msk_x0 = gl.ax;
            }
            span(&args);
        }
    };
    // Parallelize large non-overlapping glyph runs (e.g. terminal/UI redraws) across the SMP pool.
    bool disjoint = n >= 64;
    uint32_t rowBottom = n ? g[0].y + g[0].h : 0;
    for (size_t i = 1; disjoint && i < n; ++i) {
        const Glyph &a = g[i - 1], &b = g[i];
        if (b.y >= rowBottom) {
            rowBottom = b.y + b.h;
        } else if (b.y == a.y && b.x >= a.x + a.w) {
            if (b.y + b.h > rowBottom) rowBottom = b.y + b.h;
        } else {
            disjoint = false;
        }
    }
    const int nt = disjoint ? sw_pool::ncpus() : 1;
    if (nt > 1) {
        sw_pool::parallel(nt, [&](int tid) {
            const size_t i0 = (size_t(tid) * n) / size_t(nt);
            const size_t i1 = (size_t(tid + 1) * n) / size_t(nt);
            for (size_t i = i0; i < i1; ++i) draw_glyph(g[i]);
        });
    } else {
        for (size_t i = 0; i < n; ++i) draw_glyph(g[i]);
    }
#else
    for (; n; --n, ++g) {
        const Px fg = premultiply(g->fg), bg = background ? premultiply(g->bg) : Px{0, 0, 0, 0};
        const uint32_t bpx = pack(bg, df);
        const bool solid = background && bg.a == 65535;
        if (g->blank) {
            if (solid) fill(d, g->x, g->y, g->w, g->h, bpx);
            if (!background || solid) continue;
        }
        const uint32_t bytes = df.bytes();
        const uint32_t fpx = pack(fg, df);
        const bool mono = af.bpp == 1 && fg.a == 65535 && (solid || !background) && !g->blank;
        for (uint32_t y = 0; y < g->h; ++y) {
            volatile uint8_t* row = at(d, g->x, g->y + y);
            if (mono) {
                const volatile uint8_t* bits = atlas.p + size_t{g->ay + y} * atlas.pitch;
                for (uint32_t x = 0; x < g->w; ++x) {
                    const uint32_t ax = g->ax + x;
                    const bool on = bits[ax / 8] >> (7 - ax % 8) & 1;
                    if (on || solid) store(row + size_t{x} * bytes, bytes, on ? fpx : bpx);
                }
                continue;
            }
            for (uint32_t x = 0; x < g->w; x += kSpan) {
                const uint32_t k = g->w - x < kSpan ? g->w - x : kSpan;
                Px s[kSpan];
                for (uint32_t i = 0; i < k; ++i) {
                    const uint32_t m = g->blank ? 0 : read_px(atlas, g->ax + x + i, g->ay + y).a;
                    const Px f = {mul(fg.r, m), mul(fg.g, m), mul(fg.b, m), mul(fg.a, m)};
                    const uint32_t ia = 65535u - f.a;
                    s[i] = {blend_ch(f.r, 65535, bg.r, ia), blend_ch(f.g, 65535, bg.g, ia), blend_ch(f.b, 65535, bg.b, ia),
                            blend_ch(f.a, 65535, bg.a, ia)};
                }
                blend_span(row + size_t{x} * bytes, df, CompOp::kOver, s, k);
            }
        }
    }
#endif
}

uint32_t read_argb(const Surf& s, uint32_t x, uint32_t y) {
    const Px c = read_px(s, x, y);
    return narrow(c.a, {24, 8}) | narrow(c.r, {16, 8}) | narrow(c.g, {8, 8}) | narrow(c.b, {0, 8});
}

} // namespace gpu::sw2d
