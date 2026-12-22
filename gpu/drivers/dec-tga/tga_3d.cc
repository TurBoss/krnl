// DEC TGA / TGA2: triangles of the shared T&L layer as interpolated spans, hardware or CPU depth, clears and copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/dec-tga/tga_internal.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"

namespace fb::tga {

namespace fm = gpu::fmath;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeStencilOp;
using fixed::note;

namespace {

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }
constexpr double kColorOne = 4096.0, kZOne = 16777215.0 * 4096.0, kFixOne = 4294967296.0;
constexpr int64_t kColorBias = 0x800, kColorBiasDither = 0x400;
constexpr uint32_t kZFar = 0x00ffffff, kPassWords = kMaxCoord / 32 + 2;
constexpr uint32_t kBlendFactors = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcAlpha) |
                                   bit(PipeBlendFactor::kOneMinusSrcAlpha);
constexpr uint32_t kStencilOps = bit(PipeStencilOp::kKeep) | bit(PipeStencilOp::kZero) | bit(PipeStencilOp::kReplace) |
                                 bit(PipeStencilOp::kIncrSat) | bit(PipeStencilOp::kDecrSat) | bit(PipeStencilOp::kInvert);
constexpr uint8_t kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

// The engine's function codes are the GL order rotated by two: 0 GEQUAL, 1 ALWAYS, 2 NEVER, ...
uint32_t hw_compare(PipeCompare c) { return (static_cast<uint32_t>(c) + 2) & 7u; }

// Round to the nearest integer below 2^62 without the 64-bit conversion helpers 32-bit targets lack
int64_t round64(double v) {
    const double r = fm::floor_d(v + 0.5), hi = fm::floor_d(r / kFixOne);
    return static_cast<int64_t>(static_cast<uint64_t>(static_cast<int64_t>(fm::d2i(hi))) << 32 | fm::d2u(r - hi * kFixOne));
}
int32_t iceil(double v) { return fm::d2i(fm::ceil_d(v)); }

bool compare(PipeCompare f, uint32_t a, uint32_t b) {
    switch (f) {
    case PipeCompare::kNever: return false;
    case PipeCompare::kLess: return a < b;
    case PipeCompare::kEqual: return a == b;
    case PipeCompare::kLessEqual: return a <= b;
    case PipeCompare::kGreater: return a > b;
    case PipeCompare::kNotEqual: return a != b;
    case PipeCompare::kGreaterEqual: return a >= b;
    default: return true;
    }
}

PipeFmt color_fmt(const TgaDev* d) { return d->cpp == 1 ? PipeFmt::kB2G3R3Unorm : PipeFmt::kB8G8R8A8Unorm; }

uint32_t rgb332(uint32_t argb) {
    const uint32_t r = argb >> 16 & 255u, g = argb >> 8 & 255u, b = argb & 255u;
    return (r * 7 + 127) / 255 << 5 | (g * 7 + 127) / 255 << 2 | (b * 3 + 127) / 255;
}
// FOREGROUND: the 3/3/2 byte in every byte lane, the colour without its alpha byte at 32 bpp
uint32_t fg_word(const TgaDev* d, uint32_t argb) { return d->cpp == 1 ? rgb332(argb) * 0x01010101u : argb & 0x00ffffffu; }
uint32_t clear_pixel(const TgaDev* d, const float* c) {
    const uint32_t argb = fixed::pack_constant(c);
    return d->cpp == 1 ? rgb332(argb) : argb;
}
// The planes of the colour mask (bit 0 red); draws keep the alpha byte, which the spans do not have
uint32_t color_planes(const TgaDev* d, uint32_t m, bool alpha) {
    if (d->cpp == 1) return ((m & 1u ? 0xe0u : 0u) | (m & 2u ? 0x1cu : 0u) | (m & 4u ? 0x03u : 0u)) * 0x01010101u;
    return (m & 1u ? 0xff0000u : 0u) | (m & 2u ? 0xff00u : 0u) | (m & 4u ? 0xffu : 0u) | (alpha && m & 8u ? 0xff000000u : 0u);
}

// A linear surface in video memory the engine can address: pitches below 65536 pixels, at most 2048 x 2048
bool surface_at(const TgaDev* d, const pipe::Surface& s, uint32_t cpp, uint32_t& off, uint32_t& pitch) {
    if (s.tiling || s.driver_zs || s.samples > 1 || s.layer || !s.pitch || s.mem.vram >= d->vram) return false;
    off = static_cast<uint32_t>(s.mem.vram), pitch = s.pitch;
    return s.width && s.height && s.width <= kMaxCoord && s.height <= kMaxCoord && !(off % cpp) && !(pitch % cpp) &&
           pitch >= s.width * cpp && pitch / cpp < 0x10000 && uint64_t{off} + uint64_t{pitch} * (s.height - 1) + s.width * cpp <= d->vram;
}

enum class ZPath : uint8_t { kNone, kHw, kStore, kVram };
enum class Door : uint8_t { kOpaque, kAlpha, kInvAlpha };

struct Ctx {
    uint32_t coff = 0, cpitch = 0;
    int32_t cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0; // clip rectangle, exclusive
    uint32_t base_mode = 0, rop = 0, planemask = 0, gsmr = 0, zhi_or = 0;
    ZPath z = ZPath::kNone;
    uint32_t zoff = 0, zpitch = 0; // hardware Z and CPU Z in video memory: bytes
    ZStore* store = nullptr;
    PipeCompare zfunc = PipeCompare::kAlways;
    bool zwrite = false, stipple = false, colors = true, dither = false, spec = false, fog = false;
    Door door = Door::kOpaque;
    PipeCompare afunc = PipeCompare::kAlways;
    double aref = 0.0;
    uint32_t fog_rgb = 0, rows[32] = {};
    bool cpu_z() const { return z == ZPath::kStore || z == ZPath::kVram; }
    bool masks() const { return stipple || door != Door::kOpaque || afunc != PipeCompare::kAlways || cpu_z(); }
};

bool build_context(TgaDev* d, const pipe::State& st, bool fill, Ctx& c) {
    const FbDev* dev = &d->base;
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*dev, "tga: no colour target");
    const pipe::Surface& cs = st.color[0];
    if (cs.fmt != color_fmt(d) || !surface_at(d, cs, d->cpp, c.coff, c.cpitch))
        return pipe_decline(*dev, "tga: colour target", static_cast<uint32_t>(cs.fmt));
    pipe::Rect r;
    if (!fixed::clip_rect(st, cs.width, cs.height, r)) return false;
    c.cx0 = static_cast<int32_t>(r.x), c.cy0 = static_cast<int32_t>(r.y);
    c.cx1 = static_cast<int32_t>(r.x + r.w), c.cy1 = static_cast<int32_t>(r.y + r.h);
    const pipe::Fixed& f = *st.ff;

    // Depth: the Z planes of 24-plane-and-Z boards, else the CPU tests against a system memory copy
    const pipe::Surface& zs = st.zs;
    if (zs.valid() && st.ds.depth_test) {
        c.zfunc = st.ds.depth_func, c.zwrite = st.ds.depth_write;
        if (zs.width < cs.width || zs.height < cs.height) return pipe_decline(*dev, "tga: depth target smaller than colour");
        if (zs.driver_zs) {
            c.store = zstore(d, zs.mem.vram, zs.width, zs.height, true);
            if (!c.store) return pipe_decline(*dev, "tga: depth store");
            c.z = ZPath::kStore;
        } else if (hw_z(d) && zs.fmt == PipeFmt::kZ24UnormS8Uint && surface_at(d, zs, 4, c.zoff, c.zpitch)) {
            c.z = ZPath::kHw;
        } else {
            return pipe_decline(*dev, "tga: depth target", static_cast<uint32_t>(zs.fmt));
        }
    }
    c.gsmr = hw_compare(c.zfunc) << kStZFuncShift;
    if (st.ds.stencil && zs.valid()) {
        const pipe::Stencil& s = st.ds.front;
        const pipe::Stencil& b = st.ds.back;
        if (c.z != ZPath::kHw || !c.zwrite) {
            note(dev, c.z == ZPath::kHw ? "stencil without depth writes" : "stencil without the Z planes");
        } else {
            if (s.func != b.func || s.fail != b.fail || s.zfail != b.zfail || s.zpass != b.zpass || s.ref != b.ref || s.mask != b.mask ||
                s.writemask != b.writemask)
                note(dev, "two-sided stencil");
            auto op = [&](PipeStencilOp o) {
                if (bit(o) & kStencilOps) return static_cast<uint32_t>(o);
                note(dev, "stencil wrap");
                return static_cast<uint32_t>(o == PipeStencilOp::kIncrWrap ? PipeStencilOp::kIncrSat : PipeStencilOp::kDecrSat);
            };
            c.gsmr |= uint32_t{s.mask} | uint32_t{s.writemask} << 8 | hw_compare(s.func) << kStSFuncShift | op(s.fail) << kStFailShift |
                      op(s.zfail) << kStZFailShift | op(s.zpass) << kStZPassShift;
            c.zhi_or = uint32_t{s.ref} << 24;
        }
    }

    // Colour mask, logic operation, blending as a screen door
    const pipe::Blend& b = st.blend[0];
    c.planemask = color_planes(d, b.color_mask, false);
    c.colors = c.planemask != 0;
    c.rop = static_cast<uint32_t>(abi::PipeLogicOp::kCopy);
    if (b.logic) {
        c.rop = static_cast<uint32_t>(b.logic_op) & 15u; // RASTEROP takes the GL order
    } else if (b.enable) {
        if (b.eq_rgb != abi::PipeBlendEq::kAdd) note(dev, "blend equation");
        const PipeBlendFactor s = b.src_rgb, dd = b.dst_rgb;
        if (s == PipeBlendFactor::kZero && dd == PipeBlendFactor::kOne) c.colors = false;
        else if (s == PipeBlendFactor::kSrcAlpha && dd == PipeBlendFactor::kOneMinusSrcAlpha) c.door = Door::kAlpha;
        else if (s == PipeBlendFactor::kOneMinusSrcAlpha && dd == PipeBlendFactor::kSrcAlpha) c.door = Door::kInvAlpha;
        else if (s != PipeBlendFactor::kOne || dd != PipeBlendFactor::kZero) note(dev, "blend factors other than a screen door");
    }
    c.rop |= d->cpp == 4 ? kRopBpp24 : 0u;
    if (f.alpha_func != PipeCompare::kAlways) c.afunc = f.alpha_func, c.aref = fm::clamp(f.alpha_ref, 0.0f, 1.0f) * 255.0;
    c.stipple = fill && (st.rs.flags & abi::kPipeRsPolyStipple);
    if (c.stipple) {
        const pipe::CoordRows cr = pipe::coord_rows(st.rs.flags, st.rs.coord_row, cs.height);
        for (uint32_t y = 0; y < 32; ++y)
            c.rows[y] = st.rs.poly_stipple[static_cast<uint32_t>(fm::ifloor(cr.scale * (static_cast<float>(y) + 0.5f) + cr.offset)) & 31u];
    }
    if (c.masks() && c.z == ZPath::kHw) {
        // masked spans have no Z mode: the CPU tests against the Z planes
        if (c.gsmr & 0x0fffffffu) note(dev, "stencil with masked spans");
        c.z = ZPath::kVram;
    } else if (c.z == ZPath::kHw && !c.zwrite) {
        c.z = ZPath::kVram; // no Z write mask
    }

    // Vertex fog and the secondary colour per vertex; textures have no hardware
    c.spec = pipe::color_sum(f);
    if (f.fog != abi::PipeFog::kOff)
        c.fog = true, c.fog_rgb = fixed::unorm8(f.fog_color[0]) << 16 | fixed::unorm8(f.fog_color[1]) << 8 | fixed::unorm8(f.fog_color[2]);
    if (tnl::tex_units(st)) note(dev, "textures");
    c.dither = d->cpp == 1;
    c.base_mode = kModeWin32 | kModeLineTransparent | bpp_bits(d);
    return true;
}

struct Plane {
    int64_t base = 0, dx = 0, dy = 0; // fixed point at pixel centres from (0, 0)
    int64_t at(int32_t x, int32_t y) const { return base + dx * x + dy * y; }
};
struct PlaneD {
    double base = 0, dx = 0, dy = 0;
};

// Start of a span whose n values stay within [0, max]: the engine does not saturate
int64_t span_start(int64_t s, int64_t d, uint32_t n, int64_t max) {
    s = s < 0 ? 0 : s > max ? max : s;
    const int64_t e = s + d * static_cast<int64_t>(n - 1);
    if (e > max) s -= e - max;
    else if (e < 0) s -= e;
    return s < 0 ? 0 : s > max ? max : s;
}

uint32_t vertex_color(const Ctx& c, const tnl::Vertex& v) {
    uint32_t argb = c.spec ? tnl::color_with_spec(v) : v.argb;
    if (!c.fog) return argb;
    const uint32_t f = v.spec >> 24, g = 255u - f;
    uint32_t r = argb & 0xff000000u;
    for (uint32_t k = 0; k < 24; k += 8) r |= (((argb >> k & 255u) * f + (c.fog_rgb >> k & 255u) * g + 127u) / 255u) << k;
    return r;
}

struct Draw {
    TgaDev* d;
    const Ctx& c;
    uint32_t mode = ~0u;
    bool cpu_planes = false;
    uint32_t in[kPassWords] = {}, pass[kPassWords] = {};
};

uint32_t zword_r(const Draw& dr, uint32_t x, uint32_t y) {
    if (dr.c.z == ZPath::kStore) return dr.c.store->words[size_t{y} * dr.c.store->pitch_px + x];
    return r32(fb_base(dr.d), dr.c.zoff + y * dr.c.zpitch + x * 4);
}
void zword_w(Draw& dr, uint32_t x, uint32_t y, uint32_t v) {
    if (dr.c.z == ZPath::kStore) dr.c.store->words[size_t{y} * dr.c.store->pitch_px + x] = v;
    else w32(fb_base(dr.d), dr.c.zoff + y * dr.c.zpitch + x * 4, v);
}

void set_mode(Draw& dr, uint32_t mode) {
    if (mode != dr.mode) reg_w(dr.d, kMode, mode), dr.mode = mode;
}
// CPU access to the Z planes: simple mode, and for stores all planes and the copy operation
void cpu_access(Draw& dr, bool on) {
    if (on) set_mode(dr, kModeSimple | bpp_bits(dr.d));
    if (!dr.c.zwrite || on == dr.cpu_planes) return;
    dr.cpu_planes = on;
    reg_w(dr.d, kPlanemask, on ? ~0u : dr.c.colors ? dr.c.planemask : 0u);
    reg_w(dr.d, kRasterop, on ? kRopCopy | (dr.d->cpp == 4 ? kRopBpp24 : 0u) : dr.c.rop);
}

// Pass bits of a span from the stipple, the screen door and the alpha test, then the CPU's depth test; trims the span to
// its first and last passing pixel
uint32_t span_masks(Draw& dr, int32_t& x, int32_t y, uint32_t n, const Plane& pz, const PlaneD& pa) {
    const Ctx& c = dr.c;
    for (uint32_t k = 0; k <= n / 32 + 1; ++k) dr.in[k] = ~0u, dr.pass[k] = 0;
    if (c.stipple) {
        const uint32_t row = c.rows[static_cast<uint32_t>(y) & 31u];
        for (uint32_t k = 0; k < n; ++k)
            if (!(row >> (31u - (static_cast<uint32_t>(x) + k) % 32u) & 1u)) dr.in[k / 32] &= ~(1u << k % 32);
    }
    if (c.door != Door::kOpaque || c.afunc != PipeCompare::kAlways) {
        double a = pa.base + pa.dx * x + pa.dy * y;
        for (uint32_t k = 0; k < n; ++k, a += pa.dx) {
            const double av = a < 0.0 ? 0.0 : a > 255.0 ? 255.0 : a;
            bool ok = true;
            switch (c.afunc) {
            case PipeCompare::kNever: ok = false; break;
            case PipeCompare::kLess: ok = av < c.aref; break;
            case PipeCompare::kEqual: ok = fm::fabs(static_cast<float>(av - c.aref)) < 0.5f; break;
            case PipeCompare::kLessEqual: ok = av <= c.aref; break;
            case PipeCompare::kGreater: ok = av > c.aref; break;
            case PipeCompare::kNotEqual: ok = fm::fabs(static_cast<float>(av - c.aref)) >= 0.5f; break;
            case PipeCompare::kGreaterEqual: ok = av >= c.aref; break;
            default: break;
            }
            if (ok && c.door != Door::kOpaque) {
                const double cover = c.door == Door::kAlpha ? av : 255.0 - av;
                ok = cover * 16.0 > (kBayer[y & 3][(x + static_cast<int32_t>(k)) & 3] + 0.5) * 255.0;
            }
            if (!ok) dr.in[k / 32] &= ~(1u << k % 32);
        }
    }
    uint32_t lo = 0, hi = 0, npass = 0;
    int64_t z = pz.at(x, y);
    for (uint32_t k = 0; k < n; ++k, z += pz.dx) {
        if (!(dr.in[k / 32] >> k % 32 & 1u)) continue;
        if (c.cpu_z()) {
            const uint32_t px = static_cast<uint32_t>(x) + k, zb = zword_r(dr, px, static_cast<uint32_t>(y));
            const uint32_t zv = static_cast<uint32_t>((z < 0 ? 0 : z > kZMax ? kZMax : z) >> 12);
            if (!compare(c.zfunc, zv, zb & kZFar)) continue;
            if (c.zwrite) zword_w(dr, px, static_cast<uint32_t>(y), (zb & ~kZFar) | zv);
        }
        dr.pass[k / 32] |= 1u << k % 32;
        if (!npass++) lo = k;
        hi = k;
    }
    if (!npass) return 0;
    x += static_cast<int32_t>(lo);
    const uint32_t m = hi - lo + 1;
    // realign the pass bits to the new start
    if (lo) {
        for (uint32_t k = 0; k < m; ++k) {
            const uint32_t from = lo + k;
            const bool on = dr.pass[from / 32] >> from % 32 & 1u;
            dr.in[k / 32] = (dr.in[k / 32] & ~(1u << k % 32)) | (on ? 1u << k % 32 : 0u);
        }
        for (uint32_t k = 0; k <= m / 32; ++k) dr.pass[k] = dr.in[k];
    }
    return npass == m ? m | 0x80000000u : m;
}

// One span: Z address and value, address, colour, then the length starts the first chunk of ((n - 1) & 15) + 1 pixels
// and each CONTINUE the next 16; a masked one takes its chunks' masks, the leftmost pixel in bit 0
void emit_span(Draw& dr, bool smooth, bool masked, int32_t x, int32_t y, uint32_t n, int64_t z, const int64_t* rgb) {
    TgaDev* d = dr.d;
    const Ctx& c = dr.c;
    if (c.z == ZPath::kHw) {
        reg_w(d, kZAddr, c.zoff + static_cast<uint32_t>(y) * c.zpitch + static_cast<uint32_t>(x) * 4);
        w64(d->regs, kZValueLo, static_cast<uint32_t>(z), (static_cast<uint32_t>(z >> 32) & 0xfu) | c.zhi_or);
    }
    reg_w(d, kSpanAddr, c.coff + static_cast<uint32_t>(y) * c.cpitch + static_cast<uint32_t>(x) * d->cpp);
    if (smooth) {
        const uint32_t dy = c.dither ? (static_cast<uint32_t>(y) & 31u) << 27 : 0u, dx = c.dither ? (static_cast<uint32_t>(x) & 31u) << 27 : 0u;
        reg_w(d, kRedValue, (static_cast<uint32_t>(rgb[0]) & 0x07ffffffu) | dy);
        reg_w(d, kGreenValue, (static_cast<uint32_t>(rgb[1]) & 0x07ffffffu) | dx);
        reg_w(d, kBlueValue, static_cast<uint32_t>(rgb[2]) & 0x07ffffffu);
    }
    ++d->spans;
    if (masked) {
        ++d->masked;
        reg_w(d, noslope(kOctLtr), n);
        for (uint32_t k = 0, chunk = ((n - 1) & 15u) + 1; k < n; k += chunk, chunk = 16) {
            const uint64_t v = uint64_t{dr.pass[k / 32 + 1]} << 32 | dr.pass[k / 32];
            reg_w(d, kContinue, 0xffff0000u | (static_cast<uint32_t>(v >> (k % 32)) & ((1u << chunk) - 1u)));
        }
        return;
    }
    reg_w(d, kSpanWidth, n);
    for (uint32_t left = n; left > 16; left -= 16) reg_w(d, kContinue, ~0u);
}

void triangle(Draw& dr, const tnl::Vertex* const* vin, const uint32_t* col) {
    TgaDev* d = dr.d;
    const Ctx& c = dr.c;
    uint32_t o[3] = {0, 1, 2};
    if (vin[o[0]]->y > vin[o[1]]->y) o[0] = 1, o[1] = 0;
    if (vin[o[1]]->y > vin[o[2]]->y) {
        const uint32_t t = o[1];
        o[1] = o[2], o[2] = t;
    }
    if (vin[o[0]]->y > vin[o[1]]->y) {
        const uint32_t t = o[0];
        o[0] = o[1], o[1] = t;
    }
    double x[3], y[3], a[3];
    for (uint32_t i = 0; i < 3; ++i) x[i] = vin[o[i]]->x, y[i] = vin[o[i]]->y;
    const int32_t iy0 = fm::max(iceil(y[0] - 0.5), c.cy0), iy1 = fm::min(iceil(y[2] - 0.5), c.cy1);
    if (iy0 >= iy1) return;
    double det = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    if (!(det != 0.0)) return;
    const bool long_left = det > 0;
    const double long_dxdy = (x[2] - x[0]) / (y[2] - y[0]);
    const double top_dxdy = y[1] > y[0] ? (x[1] - x[0]) / (y[1] - y[0]) : 0.0, bot_dxdy = y[2] > y[1] ? (x[2] - x[1]) / (y[2] - y[1]) : 0.0;
    const double inv = 1.0 / det;
    auto setup = [&]() {
        const double da1 = a[1] - a[0], da2 = a[2] - a[0];
        const double dadx = (da1 * (y[2] - y[0]) - da2 * (y[1] - y[0])) * inv, dady = (da2 * (x[1] - x[0]) - da1 * (x[2] - x[0])) * inv;
        return PlaneD{a[0] + dadx * (0.5 - x[0]) + dady * (0.5 - y[0]), dadx, dady};
    };
    auto fixed_plane = [&](double scale) {
        const PlaneD p = setup();
        return Plane{round64(p.base * scale), round64(p.dx * scale), round64(p.dy * scale)};
    };

    const bool smooth = col[0] != col[1] || col[0] != col[2];
    Plane pc[3], pz;
    PlaneD pa;
    if (smooth) {
        const int64_t bias = c.dither ? kColorBiasDither : kColorBias;
        for (uint32_t k = 0; k < 3; ++k) {
            for (uint32_t i = 0; i < 3; ++i) a[i] = static_cast<double>(col[o[i]] >> (16 - 8 * k) & 255u);
            pc[k] = fixed_plane(kColorOne);
            pc[k].base += bias;
        }
    }
    if (c.z != ZPath::kNone) {
        for (uint32_t i = 0; i < 3; ++i) a[i] = fm::clamp(vin[o[i]]->z, 0.0f, 1.0f);
        pz = fixed_plane(kZOne);
    }
    if (c.door != Door::kOpaque || c.afunc != PipeCompare::kAlways) {
        for (uint32_t i = 0; i < 3; ++i) a[i] = static_cast<double>(col[o[i]] >> 24);
        pa = setup();
    }
    const bool masks = c.masks();
    set_mode(dr, c.base_mode | (smooth ? kModeCinter | (c.dither ? kModeDither : 0u) : 0u) | (c.z == ZPath::kHw ? kModeZ : 0u));
    if (smooth) {
        reg_w(d, kRedIncr, static_cast<uint32_t>(pc[0].dx));
        reg_w(d, kGreenIncr, static_cast<uint32_t>(pc[1].dx));
        reg_w(d, kBlueIncr, static_cast<uint32_t>(pc[2].dx));
    } else {
        reg_w(d, kForeground, fg_word(d, col[2])); // the provoking vertex
    }
    if (c.z == ZPath::kHw) w64(d->regs, kZIncrLo, static_cast<uint32_t>(pz.dx), static_cast<uint32_t>(pz.dx >> 32) & 0xfu);

    // edges in 32.32 fixed point from the first scan line centre, as the vendor walks them
    const int32_t iymid = iceil(y[1] - 0.5);
    const double yc = iy0 + 0.5;
    int64_t xl = round64((x[0] + (yc - y[0]) * long_dxdy) * kFixOne), dl = round64(long_dxdy * kFixOne), xs, ds;
    if (iy0 < iymid) xs = round64((x[0] + (yc - y[0]) * top_dxdy) * kFixOne), ds = round64(top_dxdy * kFixOne);
    else xs = round64((x[1] + (yc - y[1]) * bot_dxdy) * kFixOne), ds = round64(bot_dxdy * kFixOne);
    for (int32_t iy = iy0; iy < iy1; ++iy, xl += dl, xs += ds) {
        if (iy == iymid && iy != iy0) xs = round64((x[1] + (iy + 0.5 - y[1]) * bot_dxdy) * kFixOne), ds = round64(bot_dxdy * kFixOne);
        // ceil(x - 0.5): the first pixel centre at or right of the edge
        int32_t ix0 = static_cast<int32_t>(((long_left ? xl : xs) + 0x7fffffff) >> 32);
        int32_t ix1 = static_cast<int32_t>(((long_left ? xs : xl) + 0x7fffffff) >> 32);
        ix0 = fm::max(ix0, c.cx0), ix1 = fm::min(ix1, c.cx1);
        if (ix0 >= ix1) continue;
        uint32_t n = static_cast<uint32_t>(ix1 - ix0);
        bool masked = false;
        if (masks) {
            if (c.z == ZPath::kVram) cpu_access(dr, true);
            const uint32_t m = span_masks(dr, ix0, iy, n, pz, pa);
            if (!m || !c.colors) continue;
            n = m & 0x7fffffffu, masked = !(m >> 31);
            if (c.z == ZPath::kVram) cpu_access(dr, false);
            set_mode(dr, c.base_mode | (smooth ? kModeCinter | (c.dither ? kModeDither : 0u) : 0u));
        }
        int64_t rgb[3] = {}, z = 0;
        if (smooth)
            for (uint32_t k = 0; k < 3; ++k) rgb[k] = span_start(pc[k].at(ix0, iy), pc[k].dx, n, kColorMax);
        if (c.z == ZPath::kHw) z = span_start(pz.at(ix0, iy), pz.dx, n, kZMax);
        emit_span(dr, smooth, masked, ix0, iy, n, z, rgb);
    }
    ++d->triangles;
}

} // namespace

bool tga_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    TgaDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "tga: engine locked up");
    Ctx c;
    if (!build_context(d, st, b.fill, c)) return d->dead ? false : true;
    if (b.verts < 3 || (!c.colors && (!c.zwrite || c.z == ZPath::kNone))) return true;
    if (c.cpu_z() && !wait_idle(d)) return false; // earlier Z mode spans
    Draw dr{d, c};
    reg_w(d, kPlanemask, c.colors ? c.planemask : 0u);
    reg_w(d, kRasterop, c.rop);
    reg_w(d, kStencil, c.gsmr);
    reg_w(d, kData, 0xffff);
    reg_w(d, kBresWidth, (c.z == ZPath::kHw ? c.zpitch / 4 : 0u) << 16 | c.cpitch / d->cpp);
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) {
        const tnl::Vertex* v[3] = {&b.vertex(i), &b.vertex(i + 1), &b.vertex(i + 2)};
        const uint32_t col[3] = {vertex_color(c, *v[0]), vertex_color(c, *v[1]), vertex_color(c, *v[2])};
        triangle(dr, v, col);
    }
    simple_mode(d);
    return true;
}

ZStore* zstore(TgaDev* d, uint64_t off, uint32_t pitch_px, uint32_t height, bool create) {
    ZStore* z = nullptr;
    for (ZStore& s : d->zs)
        if (s.off == off) z = &s;
    if (z && z->pitch_px == pitch_px && z->height == height) return z;
    if (!create) return nullptr;
    auto* words = static_cast<uint32_t*>(usr::malloc(size_t{pitch_px} * height * 4));
    if (!words) return nullptr;
    for (size_t i = 0; i < size_t{pitch_px} * height; ++i) words[i] = kZFar;
    if (z) {
        usr::free(z->words);
    } else {
        if (!d->zs.push({})) return usr::free(words), nullptr;
        z = &d->zs.back();
    }
    *z = {off, pitch_px, height, words};
    return z;
}

void zstore_free(TgaDev* d, uint64_t off, uint64_t bytes) {
    for (size_t i = 0; i < d->zs.size();) {
        if (d->zs[i].off >= off && d->zs[i].off - off < bytes) {
            usr::free(d->zs[i].words);
            d->zs[i] = d->zs.back();
            d->zs.pop();
        } else {
            ++i;
        }
    }
}

namespace {

// Colour, depth and stencil by block fills inside the scissor; a depth store by the CPU
bool tga_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    TgaDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "tga: engine locked up");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (clr.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        uint32_t off, pitch;
        if (s.fmt != color_fmt(d) || !surface_at(d, s, d->cpp, off, pitch)) return pipe_decline(*self, "tga: clear target", static_cast<uint32_t>(s.fmt));
        const uint32_t mask = color_planes(d, all ? 15u : st.blend[0].color_mask, true);
        if (fixed::clip_rect(st, s.width, s.height, r) && !fill_2d(d, off, pitch, r.x, r.y, r.w, r.h, clear_pixel(d, clr.color), mask))
            return pipe_decline(*self, "tga: clear");
    }
    const pipe::Surface& s = st.zs;
    const bool depth = (clr.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
    const uint32_t smask = !(clr.mask & abi::kPipeClearStencil) ? 0u : all ? 0xffu : st.ds.front.writemask;
    if (!s.valid() || (!depth && !smask) || !fixed::clip_rect(st, s.width, s.height, r)) return true;
    const bool z16 = s.fmt == PipeFmt::kZ16Unorm;
    if (!z16 && s.fmt != PipeFmt::kZ24UnormS8Uint) return pipe_decline(*self, "tga: clear depth target", static_cast<uint32_t>(s.fmt));
    const double zc = fm::clamp(clr.depth, 0.0f, 1.0f);
    uint32_t zv = fm::d2u(zc * 16777215.0 + 0.5);
    if (z16) zv = fm::d2u(zc * 65535.0 + 0.5), zv = zv << 8 | zv >> 8; // the 24 bit value that reads back as it
    const uint32_t v = zv | uint32_t{clr.stencil} << 24, mask = (depth ? kZFar : 0u) | (z16 ? 0u : smask << 24);
    if (!mask) return true;
    if (s.driver_zs) {
        ZStore* z = zstore(d, s.mem.vram, s.width, s.height, true);
        if (!z) return pipe_decline(*self, "tga: depth store");
        for (uint32_t y = r.y; y < r.y + r.h; ++y)
            for (uint32_t x = r.x; x < r.x + r.w; ++x) {
                uint32_t& w = z->words[size_t{y} * z->pitch_px + x];
                w = (w & ~mask) | (v & mask);
            }
        return true;
    }
    uint32_t off, pitch;
    if (!hw_z(d) || z16 || !surface_at(d, s, 4, off, pitch) || !fill_2d(d, off, pitch, r.x, r.y, r.w, r.h, v, mask))
        return pipe_decline(*self, "tga: clear depth");
    return true;
}

// The CPU's depth copies of boards without Z planes; Z16 as the high 16 of the 24 bits
uint64_t tga_pipe_zs_size(FbDev* self, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t pitch) {
    if (fmt != PipeFmt::kZ16Unorm && fmt != PipeFmt::kZ24UnormS8Uint) return 0;
    if (hw_z(dev_of(self)) && fmt == PipeFmt::kZ24UnormS8Uint) return 0;
    return w && h && w <= kMaxCoord && h <= kMaxCoord ? uint64_t{pitch} * h : 0;
}

bool zs_rows(TgaDev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data,
             bool write) {
    if (!t.driver_zs || level || layer || !w || !h || x + w > t.width || y + h > t.height) return false;
    const bool z16 = t.fmt == PipeFmt::kZ16Unorm;
    if (!z16 && t.fmt != PipeFmt::kZ24UnormS8Uint) return false;
    ZStore* z = zstore(d, t.mem.vram, t.width, t.height, true);
    if (!z) return false;
    for (uint32_t j = 0; j < h; ++j) {
        uint32_t* row = z->words + size_t{y + j} * z->pitch_px + x;
        for (uint32_t i = 0; i < w; ++i) {
            if (z16) {
                uint8_t* p = data + (size_t{j} * w + i) * 2;
                if (write) {
                    const uint32_t v = uint32_t{p[0]} | uint32_t{p[1]} << 8;
                    row[i] = (row[i] & ~kZFar) | v << 8 | v >> 8;
                } else {
                    const uint32_t v = (row[i] & kZFar) >> 8;
                    p[0] = static_cast<uint8_t>(v), p[1] = static_cast<uint8_t>(v >> 8);
                }
                continue;
            }
            uint8_t* p = data + (size_t{j} * w + i) * 4;
            if (write) row[i] = uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24;
            else p[0] = static_cast<uint8_t>(row[i]), p[1] = static_cast<uint8_t>(row[i] >> 8), p[2] = static_cast<uint8_t>(row[i] >> 16), p[3] = static_cast<uint8_t>(row[i] >> 24);
        }
    }
    return true;
}

bool tga_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        const void* data) {
    return zs_rows(dev_of(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool tga_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                       void* data) {
    return zs_rows(dev_of(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of the board's pixel size by the copy engine; gpu-srv does the others
bool tga_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter,
                   bool mirror_x, bool mirror_y) {
    TgaDev* d = dev_of(self);
    uint32_t doff, dpitch, soff, spitch;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h || pipe::fmt_info(ds.fmt).bytes != d->cpp)
        return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (!surface_at(d, ds, d->cpp, doff, dpitch) || !surface_at(d, ss, d->cpp, soff, spitch)) return pipe_decline(*self, "blit: layout");
    if (!copy_2d(d, doff, dpitch, dr.x, dr.y, soff, spitch, sr.x, sr.y, sr.w, sr.h)) return pipe_decline(*self, "blit: copy engine");
    return true;
}

void tga_pipe_caps(FbDev* self, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = 0, c.max_fs_units = 0, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = 0;
    c.blend_src = c.blend_dst = kBlendFactors;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_ops = hw_z(dev_of(self)) ? kStencilOps : 0u;
    c.tex_wraps = 0;
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedPolyStipple | abi::kPipeFixedColorMask;
}

uint32_t tga_pipe_fmt_caps(FbDev* self, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (f == color_fmt(dev_of(self))) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm || f == PipeFmt::kZ24UnormS8Uint ? c | abi::kFmtCapRender : c;
}

} // namespace

void init_pipe(FbDev& b) {
    b.pipe_caps = tga_pipe_caps, b.pipe_fmt_caps = tga_pipe_fmt_caps, b.pipe_zs_size = tga_pipe_zs_size;
    b.pipe_tex_write = tga_pipe_tex_write, b.pipe_tex_read = tga_pipe_tex_read;
    b.pipe_clear = tga_pipe_clear, b.pipe_blit = tga_pipe_blit, b.draw_tris = tga_draw_tris;
}

} // namespace fb::tga
