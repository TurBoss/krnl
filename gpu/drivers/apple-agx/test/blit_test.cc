// Host test of AGX blit passes: resolves and copies of multisampled and single-sampled surfaces by the background
// program on the interpreter, against the software pipeline's sw_pipe_blit_region
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/encode.h"
#include "drivers/apple-agx/format.h"
#include "drivers/apple-agx/layout.h"
#include "core/util/sw_fmt.h"
#include "core/util/sw_pipe.h"
#include "agx_sim.h"

#include <cstdio>
#include <cstdlib>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx;
namespace pp = gpu::pipe;
namespace sw = gpu::sw;
using abi::PipeFmt;

namespace {

int failures = 0, checks = 0, cases = 0;
std::mt19937 rng(3);
uint32_t rnd(uint32_t n) { return static_cast<uint32_t>(rng() % n); }

constexpr uint64_t kUscBase = 0x100000000ull, kVramVa = 0x200000000ull;

struct Mock {
    std::map<uint64_t, std::vector<uint8_t>> mem;
    std::vector<uint8_t> vram = std::vector<uint8_t>(1 << 21);
    uint64_t next_usc = kUscBase + 0x10000, next_data = 0x300000000ull;
    enc::Gpu gpu() {
        enc::Gpu g;
        g.ctx = this;
        g.alloc = [](void* c, uint64_t bytes, uint32_t align, bool usc, uint64_t& va, uint8_t*& cpu) {
            Mock& m = *static_cast<Mock*>(c);
            if (!bytes || (align & (align - 1))) return false;
            uint64_t& next = usc ? m.next_usc : m.next_data;
            va = (next + align - 1) & ~uint64_t{align - 1};
            next = va + bytes;
            cpu = (m.mem[va] = std::vector<uint8_t>(bytes)).data();
            return true;
        };
        g.code_alloc = [](void* c, uint64_t bytes, uint64_t& va, uint8_t*& cpu) {
            Mock& m = *static_cast<Mock*>(c);
            va = (m.next_usc + 127) & ~uint64_t{127};
            m.next_usc = va + bytes;
            cpu = (m.mem[va] = std::vector<uint8_t>(bytes)).data();
            return true;
        };
        g.code_free = [](void* c, uint64_t va) { static_cast<Mock*>(c)->mem.erase(va); };
        g.va = [](void*, uint64_t vram) { return kVramVa + vram; };
        g.cpu = [](void* c, uint64_t vram) -> const uint8_t* { return static_cast<Mock*>(c)->vram.data() + vram; };
        g.usc_base = kUscBase;
        return g;
    }
    const uint8_t* at(uint64_t va, size_t n, size_t* avail = nullptr) const {
        auto it = mem.upper_bound(va);
        if (it == mem.begin()) return nullptr;
        --it;
        if (va + n > it->first + it->second.size()) return nullptr;
        if (avail) *avail = it->first + it->second.size() - va;
        return it->second.data() + (va - it->first);
    }
};

uint64_t bits(const uint8_t* p, uint32_t start, uint32_t size) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; ++i) v |= uint64_t{(p[(start + i) / 8] >> ((start + i) % 8)) & 1u} << i;
    return v;
}

// Texture binding and code of the background USC words (cmdbuf.xml:640-735)
struct Usc {
    uint64_t textures = 0, code = 0;
    uint32_t ntex = 0;
    struct Uniform {
        uint32_t start, count;
        uint64_t buffer;
    };
    std::vector<Uniform> uniforms;
    bool ok = false;
};
Usc decode_usc(const Mock& m, uint64_t va) {
    Usc u;
    size_t avail = 0;
    const uint8_t* p = m.at(va, 1, &avail);
    for (size_t o = 0; p && o < avail;) {
        const uint8_t* q = p + o;
        switch (q[0]) {
        case 0x1d: case 0x3d: { // as encode_test
            const uint32_t n = uint32_t(bits(q, 20, 6));
            u.uniforms.push_back({uint32_t(bits(q, 8, 8)) + (q[0] == 0x3d ? 256u : 0u), n ? n : 64u, bits(q, 26, 38) << 2});
            o += 8;
            break;
        }
        case 0x9d: o += 8; break;
        case 0xdd: u.ntex = uint32_t(bits(q, 20, 7)), u.textures = bits(q, 27, 36) << 3, o += 8; break;
        case 0x4d: case 0x8d: case 0x58: o += 4; break;
        case 0x0d: u.code = bits(q, 16, 32), o += 6; break;
        case 0x88: u.ok = true; return u;
        default: return u;
        }
    }
    return u;
}

bool unpack(PipeFmt fmt, const uint8_t* p, float o[4]) {
    switch (fmt) {
#define X(F) case PipeFmt::F: sw::Px<PipeFmt::F>::unpack(p, o); return true;
        SW_COLOR_FORMATS(X)
#undef X
    default: return false;
    }
}
void pack(PipeFmt fmt, const float c[4], uint8_t* p) {
    switch (fmt) {
#define X(F) case PipeFmt::F: sw::Px<PipeFmt::F>::pack(c, p); return;
        SW_COLOR_FORMATS(X)
#undef X
    default: return;
    }
}
uint32_t raw_channel(PipeFmt fmt, const uint8_t* p, uint32_t c) {
    sw::ChanLayout l;
    if (!sw::chan_layout(fmt, l) || !l.bits[c]) return 0;
    uint64_t v[2] = {};
    std::memcpy(v, p, pp::fmt_info(fmt).bytes);
    const uint32_t off = l.off[c];
    const uint64_t w = off >= 64 ? v[1] >> (off - 64) : v[0] >> off;
    return static_cast<uint32_t>(l.bits[c] >= 32 ? w : w & ((1ull << l.bits[c]) - 1));
}

// A surface in the driver layout and the same pixels as linear sample planes for the reference
struct Img {
    PipeFmt fmt;
    uint32_t w, h, samples, bpp;
    uint64_t vram;
    layout::Layout l;
    std::vector<uint8_t> lin; // sample planes of w * bpp rows
    pp::Surface agx() const {
        pp::Surface s;
        s.mem = {vram, l.size};
        s.width = s.tex_width = w, s.height = s.tex_height = h, s.fmt = fmt, s.samples = samples, s.levels = 1;
        s.target = samples > 1 ? abi::PipeTexTarget::k2DMS : abi::PipeTexTarget::k2D;
        return s;
    }
    pp::Surface ref() {
        pp::Surface s;
        s.mem = {reinterpret_cast<uintptr_t>(lin.data()), lin.size()};
        s.width = w, s.height = h, s.pitch = w * bpp, s.fmt = fmt, s.samples = samples;
        s.sample_stride = uint64_t{s.pitch} * h;
        return s;
    }
    const uint8_t* px(uint32_t smp, uint32_t x, uint32_t y) const { return lin.data() + ((smp * h + y) * w + x) * bpp; }
};

bool make_img(Mock& m, uint64_t at, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t samples, Img& img) {
    img.fmt = fmt, img.w = w, img.h = h, img.samples = samples, img.bpp = pp::fmt_info(fmt).bytes, img.vram = at;
    if (!enc::tex_layout(fmt, samples > 1 ? abi::PipeTexTarget::k2DMS : abi::PipeTexTarget::k2D, w, h, 1, 1, samples, img.l) ||
        at + img.l.size > m.vram.size())
        return false;
    img.lin.resize(size_t{w} * h * samples * img.bpp);
    const bool flt = pp::fmt_info(fmt).kind == pp::kFloat;
    for (uint32_t i = 0; i < w * h * samples; ++i) {
        uint8_t* p = img.lin.data() + size_t{i} * img.bpp;
        if (flt) {
            const float c[4] = {float(rnd(4001)) / 1000.0f - 2.0f, float(rnd(1001)) / 1000.0f, float(rnd(3001)) / 1000.0f,
                                float(rnd(1001)) / 1000.0f};
            pack(fmt, c, p);
        } else {
            for (uint32_t k = 0; k < img.bpp; ++k) p[k] = static_cast<uint8_t>(rng());
        }
    }
    for (uint32_t s = 0; s < samples; ++s)
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                std::memcpy(m.vram.data() + at + layout::offset(img.l, 0, 0, x, y) + s * img.bpp, img.px(s, x, y), img.bpp);
    return true;
}

// texture_load of the two surfaces the descriptors point at: format conversion of the software pipeline
struct TexModel {
    const Mock& m;
    uint64_t descs = 0;
    const Img* img[2];
    int calls = 0, bad = 0;
    void operator()(const agxsim::TexCall& c, uint32_t out[4]) {
        ++calls;
        const uint8_t* d = c.texture < 2 ? m.at(descs + 24 * c.texture, 24) : nullptr;
        const Img* t = c.texture < 2 ? img[c.texture] : nullptr;
        if (!d || !t || !c.load) return void(++bad);
        const uint32_t w = uint32_t(bits(d, 28, 14)) + 1, h = uint32_t(bits(d, 42, 14)) + 1;
        const uint64_t addr = bits(d, 66, 36) << 4;
        const bool ms = t->samples > 1;
        const uint32_t x = c.coord[0], y = c.coord[1], s = ms ? c.sample : 0;
        if (addr != kVramVa + t->vram || w != t->w || h != t->h || c.dim != (ms ? 4u : 2u) || x >= w || y >= h ||
            s >= t->samples || (!ms && (c.lod_mode != 6 || c.lod_raw)))
            return void(++bad);
        const uint8_t* p = t->px(s, x, y);
        if (pp::fmt_is_integer(t->fmt)) {
            // sint channels sign extend
            sw::ChanLayout cl;
            sw::chan_layout(t->fmt, cl);
            for (uint32_t k = 0; k < 4; ++k) {
                out[k] = k < pp::fmt_info(t->fmt).comps ? raw_channel(t->fmt, p, k) : k == 3;
                const uint32_t b = cl.bits[k];
                if (pp::fmt_info(t->fmt).kind == pp::kSint && b && b < 32 && (out[k] >> (b - 1) & 1)) out[k] |= ~0u << b;
            }
            return;
        }
        float v[4];
        unpack(t->fmt, p, v);
        for (uint32_t k = 0; k < 4; ++k) out[k] = agxsim::u(v[k]);
    }
};

const char* fname(PipeFmt f) {
    switch (f) {
#define X(F) case PipeFmt::F: return #F;
        SW_COLOR_FORMATS(X)
#undef X
    case PipeFmt::kZ16Unorm: return "kZ16Unorm";
    case PipeFmt::kZ32Float: return "kZ32Float";
    case PipeFmt::kZ24UnormS8Uint: return "kZ24UnormS8Uint";
    case PipeFmt::kZ32FloatS8X24Uint: return "kZ32FloatS8X24Uint";
    case PipeFmt::kS8Uint: return "kS8Uint";
    default: return "?";
    }
}

struct Case {
    PipeFmt dfmt, sfmt;
    uint32_t dw, dh, sw, sh, dn, sn;
    pp::Blit b;
};

void run(const Case& k) {
    ++cases;
    Mock m;
    Img src, dst, ref;
    char what[200];
    std::snprintf(what, sizeof(what), "%s x%u -> %s x%u dst %d,%d-%d,%d src %d,%d-%d,%d", fname(k.sfmt), k.sn, fname(k.dfmt), k.dn,
                  k.b.dst[0], k.b.dst[1], k.b.dst[2], k.b.dst[3], k.b.src[0], k.b.src[1], k.b.src[2], k.b.src[3]);
    ++checks;
    if (!make_img(m, 0x10000, k.sfmt, k.sw, k.sh, k.sn, src) || !make_img(m, 0x100000, k.dfmt, k.dw, k.dh, k.dn, dst)) {
        std::printf("FAIL %s: layout\n", what);
        return void(++failures);
    }
    ref = dst;
    const bool refd = sw::sw_pipe_blit_region(nullptr, ~uint64_t{0}, ref.ref(), src.ref(), k.b);
    enc::Pass p;
    bool empty = false;
    const char* why = nullptr;
    const enc::Gpu g = m.gpu();
    const bool ok = enc::pass_blit(dst.agx(), src.agx(), k.b, p, empty, &why);
    if (!ok || !refd) {
        std::printf("FAIL %s: %s\n", what, !refd ? "reference" : why ? why : "?");
        return void(++failures);
    }
    if (empty) {
        // Nothing to do: the reference left the destination as it was
        ++checks;
        if (ref.lin != dst.lin) std::printf("FAIL %s: empty, reference changed pixels\n", what), ++failures;
        return;
    }
    enc::PassWords w;
    ++checks;
    if (!enc::pass_end(g, p, w, &why) || !w.process_empty_tiles || w.samples != k.dn) {
        std::printf("FAIL %s: pass end %s\n", what, why ? why : "");
        return void(++failures);
    }
    const Usc u = decode_usc(m, kUscBase + w.bg_usc);
    ++checks;
    if (!u.ok || u.ntex != 2) {
        std::printf("FAIL %s: background words\n", what);
        return void(++failures);
    }
    size_t avail = 0;
    const uint8_t* code = m.at(kUscBase + u.code, 1, &avail);
    const std::vector<uint8_t> prog(code, code + avail);
    TexModel tm{m, u.textures, {&src, &dst}};
    fmt::Info fi;
    fmt::info(k.dfmt, fi);
    const uint32_t comps = pp::fmt_info(k.dfmt).comps, off = p.tib.offset[0];
    int bad = 0;
    for (uint32_t base = 0; base < k.dw * k.dh; base += agxsim::kMaxLanes) {
        agxsim::Machine s;
        s.lanes = k.dw * k.dh - base < agxsim::kMaxLanes ? k.dw * k.dh - base : agxsim::kMaxLanes;
        s.samples = k.dn;
        s.garbage(5);
        for (uint32_t l = 0; l < s.lanes; ++l) s.sr_pos[0][l] = (base + l) % k.dw, s.sr_pos[1][l] = (base + l) / k.dw;
        s.tex = std::ref(tm);
        ++checks;
        if (!s.run(prog) || tm.bad) {
            std::printf("FAIL %s: program: %s, %d bad texture loads\n", what, s.err.c_str(), tm.bad);
            return void(++failures);
        }
        for (uint32_t l = 0; l < s.lanes; ++l)
            for (uint32_t smp = 0; smp < k.dn; ++smp) {
                const uint32_t x = s.sr_pos[0][l], y = s.sr_pos[1][l];
                const uint8_t* want = ref.px(smp, x, y);
                uint32_t got[4];
                for (uint32_t c = 0; c < 4; ++c)
                    got[c] = c < comps ? agxsim::Machine::tile_load(static_cast<uint32_t>(fi.tib), s.tile_of(l, smp), off, c) : 0;
                uint8_t buf[16] = {};
                if (!pp::fmt_is_integer(k.dfmt)) {
                    float v[4] = {0, 0, 0, 1};
                    for (uint32_t c = 0; c < comps; ++c) v[c] = agxsim::f(got[c]);
                    pack(k.dfmt, v, buf);
                }
                for (uint32_t c = 0; c < comps; ++c) {
                    sw::ChanLayout cl;
                    sw::chan_layout(k.dfmt, cl);
                    const uint32_t mask = cl.bits[c] >= 32 ? ~0u : (1u << cl.bits[c]) - 1u;
                    const uint32_t g0 = pp::fmt_is_integer(k.dfmt) ? got[c] & mask : raw_channel(k.dfmt, buf, c);
                    const uint32_t w0 = raw_channel(k.dfmt, want, c);
                    ++checks;
                    if ((g0 > w0 ? g0 - w0 : w0 - g0) <= (pp::fmt_is_integer(k.dfmt) ? 0u : 1u)) continue;
                    ++failures;
                    if (++bad <= 2)
                        std::printf("FAIL %s: pixel %u,%u sample %u comp %u: got %#x want %#x\n", what, x, y, smp, c, g0, w0);
                }
            }
    }
}

constexpr PipeFmt kFmts[] = {PipeFmt::kR8G8B8A8Unorm, PipeFmt::kB8G8R8A8Srgb, PipeFmt::kR16G16B16A16Float,
                             PipeFmt::kR32Float, PipeFmt::kR10G10B10A2Unorm, PipeFmt::kR16G16Snorm, PipeFmt::kB5G6R5Unorm};
constexpr PipeFmt kInts[] = {PipeFmt::kR8G8B8A8Uint, PipeFmt::kR16Sint, PipeFmt::kR32G32Uint};

void t_random(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        Case k;
        const bool ints = rnd(4) == 0;
        k.sfmt = ints ? kInts[rnd(3)] : kFmts[rnd(7)];
        k.dfmt = ints ? (rnd(2) ? k.sfmt : kInts[rnd(3)]) : rnd(2) ? k.sfmt : kFmts[rnd(7)];
        const uint32_t kind = rnd(4); // resolve, sample copy, broadcast, plain copy
        k.sn = kind <= 1 ? 2u << rnd(2) : 1;
        k.dn = kind == 1 ? k.sn : kind == 2 ? 2u << rnd(2) : 1;
        k.dw = 5 + rnd(30), k.dh = 3 + rnd(14), k.sw = 5 + rnd(30), k.sh = 3 + rnd(14);
        const int32_t bw = 1 + static_cast<int32_t>(rnd(k.dw + 4)), bh = 1 + static_cast<int32_t>(rnd(k.dh + 4));
        const int32_t dx = static_cast<int32_t>(rnd(k.dw + 6)) - 4, dy = static_cast<int32_t>(rnd(k.dh + 6)) - 4;
        const int32_t sx = static_cast<int32_t>(rnd(k.sw + 6)) - 4, sy = static_cast<int32_t>(rnd(k.sh + 6)) - 4;
        k.b.dst[0] = dx, k.b.dst[2] = dx + bw, k.b.dst[1] = dy, k.b.dst[3] = dy + bh;
        k.b.src[0] = sx, k.b.src[2] = sx + bw, k.b.src[1] = sy, k.b.src[3] = sy + bh;
        if (rnd(3) == 0) std::swap(k.b.dst[0], k.b.dst[2]);
        if (rnd(3) == 0) std::swap(k.b.src[1], k.b.src[3]);
        k.b.clip = {rnd(3), rnd(3), k.dw, k.dh};
        if (rnd(2)) k.b.clip.w -= rnd(4), k.b.clip.h -= rnd(3);
        run(k);
    }
}

// The whole surface: every destination pixel from the source
void t_whole() {
    for (PipeFmt f : kFmts)
        for (uint32_t sn : {2u, 4u}) {
            Case k;
            k.sfmt = k.dfmt = f, k.sn = sn, k.dn = 1;
            k.dw = k.sw = 16, k.dh = k.sh = 8;
            k.b.dst[2] = k.b.src[2] = 16, k.b.dst[3] = k.b.src[3] = 8;
            k.b.clip = {0, 0, 16, 8};
            run(k);
        }
}

// Blits as draws (enc::pass_blit_draws): each draw's fragment program over the destination pixels of the clipped
// rectangle, the background keeps the rest. Colour into the tile buffer, depth from the depth output and stencil
// one bit per draw from the lanes the program did not kill.
uint32_t w32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }

// Nearest blits whose source coordinate is an exact texel edge: the programs step in integers (pipe::blit_steps), the
// reference rounds s0 + (p + 0.5 - d0) * scale in double, which may land on the other side; such pixels are skipped
bool edge_pixel(const pp::Blit& b, uint32_t x, uint32_t y) {
    if (b.filter == abi::PipeFilter::kLinear) return false;
    for (uint32_t a = 0; a < 2; ++a) {
        const int64_t d0 = b.dst[a], d1 = b.dst[a + 2], s0 = b.src[a], s1 = b.src[a + 2], p = a ? y : x;
        const double scale = double(s1 - s0) / double(d1 - d0), at = double(s0) + (double(p) + 0.5 - double(d0)) * scale;
        int64_t n = (2 * p + 1 - 2 * d0) * (s1 - s0), d = 2 * (d1 - d0);
        if (d < 0) n = -n, d = -d;
        const int64_t exact = s0 + (n >= 0 ? n / d : -((-n + d - 1) / d));
        if (static_cast<int64_t>(std::floor(at)) != exact) return true;
    }
    return false;
}

struct DrawFs {
    uint32_t word[9] = {}; // PPP words of header bits 0-8: control, faces, stencils, depth bias and scissor
    uint64_t vs = 0;       // vertex pipeline
    std::vector<uint8_t> code;
    Usc usc;
    uint32_t ncf = 0;
    std::vector<std::array<uint32_t, 2>> cf; // register, components
};

// The fragment program of each draw of the control stream (cmdbuf.xml:419-1009, as encode_test decodes it)
bool draw_programs(const Mock& m, const enc::Pass& p, std::vector<DrawFs>& out) {
    const uint8_t* v = p.vdm.data();
    size_t o = 0;
    while (o + 4 <= p.vdm.size() && bits(v + o, 29, 3) == 2) {
        const uint8_t* q = v + o;
        const uint32_t h = w32(q);
        DrawFs d;
        if (h & 4) d.vs = bits(q + 4 + (h & 1 ? 4 : 0) + (h & 2 ? 4 : 0), 6, 26) << 6;
        size_t k = 4 + (h & 1 ? 4 : 0) + (h & 2 ? 4 : 0) + (h & 4 ? 4 : 0) + (h & 8 ? 4 : 0) + (h & 32 ? 4 : 0);
        k = (k + 7) & ~size_t{7};
        const uint64_t ppp = bits(q + k, 0, 8) << 32 | bits(q + k, 32, 32);
        const uint32_t words = uint32_t(bits(q + k, 8, 8));
        k += 8;
        const uint8_t* il = q + k;
        k += 4;
        for (uint32_t b : {21u, 22u, 23u, 24u, 20u}) k += bits(il, b, 1) ? 4 : 0;
        o += k;
        const uint8_t* pw = m.at(ppp, words * 4);
        if (!pw) return false;
        const uint32_t hdr = w32(pw), views = uint32_t(bits(pw, 12, 4)) + 1;
        size_t x = 4;
        for (uint32_t b = 0; b <= 8; ++b)
            if (hdr >> b & 1) d.word[b] = w32(pw + x), x += 4;
        if (hdr >> 10 & 1) x += 8 * views;
        if (hdr >> 11 & 1) x += 4 + 24 * views;
        for (uint32_t b : {16u, 17u, 18u, 19u, 21u, 22u}) x += hdr >> b & 1 ? 4 : 0;
        if (!(hdr >> 23 & 1)) return false;
        uint32_t fs[4];
        for (int i = 0; i < 4; ++i) fs[i] = w32(pw + x + 4 * i);
        d.usc = decode_usc(m, kUscBase + (uint64_t{fs[1]} >> 6 << 6));
        d.ncf = fs[0] >> 16 & 0x7f;
        const uint8_t* cf = m.at(kUscBase + (uint64_t{fs[2]} >> 2 << 2), 4 + 4 * d.ncf);
        size_t avail = 0;
        const uint8_t* code = d.usc.ok ? m.at(kUscBase + d.usc.code, 1, &avail) : nullptr;
        if (!cf || !code) return false;
        for (uint32_t i = 0; i < d.ncf; ++i)
            d.cf.push_back({uint32_t(bits(cf + 4 + 4 * i, 16, 8)), uint32_t(bits(cf + 4 + 4 * i, 0, 2)) + 1});
        d.code.assign(code, code + avail);
        out.push_back(std::move(d));
    }
    return !out.empty();
}

// Every draw: scissored to r (scissor of its index) and a vertex program whose three vertices cover the target
bool draw_frame(const Mock& m, const enc::Pass& p, const DrawFs& d, const pp::Rect& r, std::string& err) {
    const uint32_t idx = d.word[8] & 0xffff;
    if (size_t{idx + 1} * desc::kScissorBytes > p.scissors.size()) return err = "scissor index", false;
    const uint8_t* sc = p.scissors.data() + idx * desc::kScissorBytes;
    if (bits(sc, 16, 16) != r.x || bits(sc, 0, 16) != r.x + r.w || bits(sc, 48, 16) != r.y || bits(sc, 32, 16) != r.y + r.h)
        return err = "scissor", false;
    const Usc vu = decode_usc(m, kUscBase + d.vs);
    size_t avail = 0;
    const uint8_t* code = vu.ok ? m.at(kUscBase + vu.code, 1, &avail) : nullptr;
    if (!code) return err = "vertex program", false;
    agxsim::Machine s;
    s.lanes = 3;
    s.garbage(9);
    for (uint32_t l = 0; l < 3; ++l) s.s32(2 * kVsVertexIdReg, l, l), s.s32(2 * kVsInstanceIdReg, l, 0);
    if (!s.run(std::vector<uint8_t>(code, code + avail))) return err = "vertex program: " + s.err, false;
    static constexpr float kPos[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    for (uint32_t l = 0; l < 3; ++l)
        for (uint32_t c = 0; c < 2; ++c)
            if (agxsim::f(s.vary[l][c]) != kPos[l][c]) return err = "vertex position", false;
    return true;
}

// Runs a draw's program on the pixels of r; per pixel: killed, depth written and its value, the tile words
struct Lane {
    bool killed = false, depth_written = false;
    uint32_t depth = 0;
    uint32_t tile[4] = {};
};
bool run_fs(const Mock& m, const DrawFs& d, TexModel& tm, const pp::Rect& r, uint32_t tib, uint32_t off, uint32_t comps,
            std::vector<Lane>& out, std::string& err) {
    out.assign(size_t{r.w} * r.h, Lane{});
    tm.descs = d.usc.textures;
    for (uint32_t base = 0; base < r.w * r.h; base += agxsim::kMaxLanes) {
        agxsim::Machine s;
        s.lanes = r.w * r.h - base < agxsim::kMaxLanes ? r.w * r.h - base : agxsim::kMaxLanes;
        s.garbage(7);
        for (const auto& [va, bytes] : m.mem) s.mem[va] = bytes;
        s.mem[kVramVa] = m.vram;
        for (const Usc::Uniform& b : d.usc.uniforms) {
            const uint8_t* p = m.at(b.buffer, 2 * b.count);
            if (!p) return err = "uniforms", false;
            for (uint32_t h = 0; h < b.count; ++h) s.ureg[b.start + h] = static_cast<uint16_t>(p[2 * h] | p[2 * h + 1] << 8);
        }
        s.cf.assign(64, std::vector<uint32_t>(agxsim::kMaxLanes, agxsim::u(1.0f)));
        for (uint32_t l = 0; l < s.lanes; ++l) s.sr_pos[0][l] = r.x + (base + l) % r.w, s.sr_pos[1][l] = r.y + (base + l) / r.w;
        s.tex = std::ref(tm);
        if (!s.run(d.code) || tm.bad) return err = s.err.empty() ? "texture loads" : s.err, false;
        for (uint32_t l = 0; l < s.lanes; ++l) {
            Lane& o = out[base + l];
            o.killed = s.killed[l], o.depth_written = s.depth_written[l], o.depth = s.depth[l];
            for (uint32_t c = 0; c < comps; ++c) o.tile[c] = agxsim::Machine::tile_load(tib, s.tile_of(l, 0), off, c);
        }
    }
    return true;
}

void run_draws(const Case& k) {
    ++cases;
    Mock m;
    Img src, dst, ref;
    char what[200];
    std::snprintf(what, sizeof(what), "draw %s -> %s %s dst %d,%d-%d,%d src %d,%d-%d,%d", fname(k.sfmt), fname(k.dfmt),
                  k.b.filter == abi::PipeFilter::kLinear ? "linear" : "nearest", k.b.dst[0], k.b.dst[1], k.b.dst[2],
                  k.b.dst[3], k.b.src[0], k.b.src[1], k.b.src[2], k.b.src[3]);
    ++checks;
    if (!make_img(m, 0x10000, k.sfmt, k.sw, k.sh, 1, src) || !make_img(m, 0x100000, k.dfmt, k.dw, k.dh, 1, dst)) {
        std::printf("FAIL %s: layout\n", what);
        return void(++failures);
    }
    ref = dst;
    const bool refd = sw::sw_pipe_blit_region(nullptr, ~uint64_t{0}, ref.ref(), src.ref(), k.b);
    enc::Pass p;
    enc::BlitProgs* progs = nullptr;
    bool empty = false;
    const char* why = nullptr;
    const enc::Gpu g = m.gpu();
    const bool ok = enc::pass_blit_draws(g, progs, dst.agx(), src.agx(), k.b, p, empty, &why);
    std::vector<DrawFs> draws;
    std::string err;
    if (!ok || !refd || (!empty && !draw_programs(m, p, draws))) {
        std::printf("FAIL %s: %s\n", what, !refd ? "reference" : !ok ? (why ? why : "?") : "draw words");
        enc::blit_progs_destroy(g, progs);
        return void(++failures);
    }
    ++checks;
    if (empty) {
        if (ref.lin != dst.lin) std::printf("FAIL %s: empty, reference changed pixels\n", what), ++failures;
        return enc::blit_progs_destroy(g, progs);
    }
    if (draws.size() != 1) std::printf("FAIL %s: %zu draws\n", what, draws.size()), ++failures;
    fmt::Info fi;
    fmt::info(k.dfmt, fi);
    const uint32_t comps = pp::fmt_info(k.dfmt).comps;
    const pp::BlitSpan bx = pp::blit_span(k.b, 0, k.dw, k.sw), by = pp::blit_span(k.b, 1, k.dh, k.sh);
    const pp::Rect r{bx.p0, by.p0, bx.p1 - bx.p0, by.p1 - by.p0};
    TexModel tm{m, 0, {&src, &dst}};
    std::vector<Lane> lanes;
    ++checks;
    if (!draw_frame(m, p, draws[0], r, err) || !run_fs(m, draws[0], tm, r, uint32_t(fi.tib), p.tib.offset[0], comps, lanes, err)) {
        std::printf("FAIL %s: program: %s\n", what, err.c_str());
        enc::blit_progs_destroy(g, progs);
        return void(++failures);
    }
    int bad = 0;
    for (uint32_t y = 0; y < k.dh; ++y)
        for (uint32_t x = 0; x < k.dw; ++x) {
            const bool in = x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
            if (in && edge_pixel(k.b, x, y)) continue;
            const uint8_t* want = ref.px(0, x, y);
            uint8_t got[16] = {};
            if (!in) {
                std::memcpy(got, dst.px(0, x, y), dst.bpp);
            } else if (pp::fmt_is_integer(k.dfmt)) {
                // the channels' low bits as the tile store keeps them
                const Lane& l = lanes[(y - r.y) * r.w + (x - r.x)];
                sw::ChanLayout cl;
                sw::chan_layout(k.dfmt, cl);
                uint64_t v[2] = {};
                for (uint32_t c = 0; c < comps; ++c) {
                    const uint64_t bitsv = cl.bits[c] >= 32 ? l.tile[c] : l.tile[c] & ((1u << cl.bits[c]) - 1u);
                    v[cl.off[c] / 64] |= bitsv << (cl.off[c] % 64);
                }
                std::memcpy(got, v, dst.bpp);
            } else {
                const Lane& l = lanes[(y - r.y) * r.w + (x - r.x)];
                float v[4] = {0, 0, 0, 1};
                for (uint32_t c = 0; c < comps; ++c) v[c] = agxsim::f(l.tile[c]);
                pack(k.dfmt, v, got);
            }
            for (uint32_t c = 0; c < comps; ++c) {
                const uint32_t g0 = raw_channel(k.dfmt, got, c), w0 = raw_channel(k.dfmt, want, c);
                ++checks;
                if ((g0 > w0 ? g0 - w0 : w0 - g0) <= (pp::fmt_is_integer(k.dfmt) ? 0u : 1u)) continue;
                // float targets of bilinear blits: the coordinate in float on the GPU, in double in the reference
                float gv[4], wv[4];
                if (k.b.filter == abi::PipeFilter::kLinear && pp::fmt_info(k.dfmt).kind == pp::kFloat) {
                    unpack(k.dfmt, got, gv), unpack(k.dfmt, want, wv);
                    if (std::fabs(gv[c] - wv[c]) <= 1e-5f * (1.0f + std::fabs(wv[c]))) continue;
                }
                ++failures;
                if (++bad <= 2) std::printf("FAIL %s: pixel %u,%u comp %u: got %#x want %#x\n", what, x, y, c, g0, w0);
            }
        }
    enc::blit_progs_destroy(g, progs);
}

// Scaled colour blits: random formats, sizes, mirrors and clips, nearest and bilinear
void t_scaled(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        Case k;
        const bool ints = rnd(4) == 0;
        k.sfmt = ints ? kInts[rnd(3)] : kFmts[rnd(7)];
        k.dfmt = ints ? k.sfmt : rnd(2) ? k.sfmt : kFmts[rnd(7)];
        k.sn = k.dn = 1;
        k.dw = 5 + rnd(30), k.dh = 3 + rnd(14), k.sw = 5 + rnd(30), k.sh = 3 + rnd(14);
        const int32_t dx = static_cast<int32_t>(rnd(k.dw + 6)) - 4, dy = static_cast<int32_t>(rnd(k.dh + 6)) - 4;
        const int32_t sx = static_cast<int32_t>(rnd(k.sw + 6)) - 4, sy = static_cast<int32_t>(rnd(k.sh + 6)) - 4;
        k.b.dst[0] = dx, k.b.dst[2] = dx + 1 + static_cast<int32_t>(rnd(k.dw + 4));
        k.b.dst[1] = dy, k.b.dst[3] = dy + 1 + static_cast<int32_t>(rnd(k.dh + 4));
        k.b.src[0] = sx, k.b.src[2] = sx + 1 + static_cast<int32_t>(rnd(k.sw + 4));
        k.b.src[1] = sy, k.b.src[3] = sy + 1 + static_cast<int32_t>(rnd(k.sh + 4));
        if (rnd(3) == 0) std::swap(k.b.dst[0], k.b.dst[2]);
        if (rnd(3) == 0) std::swap(k.b.src[1], k.b.src[3]);
        k.b.clip = {rnd(3), rnd(3), k.dw, k.dh};
        if (rnd(2)) k.b.clip.w -= rnd(4), k.b.clip.h -= rnd(3);
        k.b.filter = !ints && rnd(2) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
        run_draws(k);
    }
}

// Depth/stencil surfaces in the driver layout (pipe_zs_size planes) and as packed rows for the reference
struct ZsImg {
    PipeFmt fmt;
    uint32_t w, h, bpp;
    uint64_t vram;
    enc::ZsLayout l;
    std::vector<uint8_t> lin;
    pp::Surface agx() const {
        pp::Surface s;
        s.mem = {vram, l.size};
        s.width = s.tex_width = w, s.height = s.tex_height = h, s.fmt = fmt, s.samples = 1, s.levels = 1, s.driver_zs = true;
        return s;
    }
    pp::Surface ref() {
        pp::Surface s;
        s.mem = {reinterpret_cast<uintptr_t>(lin.data()), lin.size()};
        s.width = w, s.height = h, s.pitch = w * bpp, s.fmt = fmt, s.samples = 1;
        return s;
    }
};

bool make_zs(Mock& m, uint64_t at, PipeFmt fmt, uint32_t w, uint32_t h, ZsImg& z) {
    z.fmt = fmt, z.w = w, z.h = h, z.bpp = pp::fmt_info(fmt).bytes, z.vram = at;
    if (!enc::zs_layout(fmt, w, h, z.l) || at + z.l.size > m.vram.size()) return false;
    z.lin.resize(size_t{w} * h * z.bpp);
    for (uint32_t i = 0; i < w * h; ++i) {
        uint8_t* p = z.lin.data() + size_t{i} * z.bpp;
        if (fmt == PipeFmt::kZ32Float || fmt == PipeFmt::kZ32FloatS8X24Uint) {
            const float d = float(rnd(100001)) / 100000.0f;
            std::memcpy(p, &d, 4);
            if (z.bpp == 8) p[4] = static_cast<uint8_t>(rng()), p[5] = p[6] = p[7] = 0;
        } else {
            for (uint32_t k = 0; k < z.bpp; ++k) p[k] = static_cast<uint8_t>(rng());
        }
    }
    // the planes keep what the packed rows convert to (Z24 as Z32F), so the reference starts from the same values
    return enc::zs_copy(z.l, fmt, m.vram.data() + at, 0, 0, 0, 0, w, h, z.lin.data(), nullptr) &&
           enc::zs_copy(z.l, fmt, m.vram.data() + at, 0, 0, 0, 0, w, h, nullptr, z.lin.data());
}

// texture_load of the source planes: depth as float (Z16 normalised), stencil as uint
struct ZsTex {
    const Mock& m;
    const ZsImg& src;
    uint64_t descs = 0;
    int bad = 0;
    void operator()(const agxsim::TexCall& c, uint32_t out[4]) {
        const uint8_t* d = c.texture == 0 ? m.at(descs, 24) : nullptr;
        if (!d || !c.load || c.dim != 2 || c.coord[0] >= src.w || c.coord[1] >= src.h) return void(++bad);
        const uint64_t addr = bits(d, 66, 36) << 4;
        const uint8_t* img = m.vram.data() + src.vram;
        out[1] = out[2] = 0, out[3] = agxsim::u(1.0f);
        if (src.l.stencil && addr == kVramVa + src.vram + src.l.s_offset) {
            out[0] = img[src.l.s_offset + layout::offset(src.l.s, 0, 0, c.coord[0], c.coord[1])], out[3] = 1;
        } else if (src.l.depth && addr == kVramVa + src.vram) {
            const uint8_t* p = img + layout::offset(src.l.z, 0, 0, c.coord[0], c.coord[1]);
            float v;
            if (src.l.z16) v = float(p[0] | p[1] << 8) / 65535.0f;
            else std::memcpy(&v, p, 4);
            out[0] = agxsim::u(v);
        } else {
            ++bad;
        }
    }
};

struct ZsCase {
    PipeFmt dfmt, sfmt;
    uint32_t dw, dh, sw, sh, mask;
    pp::Blit b;
};

// Draws as the pass records them: depth (ALWAYS, written), then stencil zeroed and one REPLACE per bit where the
// program keeps the lane
void run_zs(const ZsCase& k) {
    ++cases;
    Mock m;
    ZsImg src, dst, ref;
    char what[200];
    std::snprintf(what, sizeof(what), "zs %#x %s -> %s %s dst %d,%d-%d,%d src %d,%d-%d,%d", k.mask, fname(k.sfmt),
                  fname(k.dfmt), k.b.filter == abi::PipeFilter::kLinear ? "linear" : "nearest", k.b.dst[0], k.b.dst[1],
                  k.b.dst[2], k.b.dst[3], k.b.src[0], k.b.src[1], k.b.src[2], k.b.src[3]);
    ++checks;
    if (!make_zs(m, 0x10000, k.sfmt, k.sw, k.sh, src) || !make_zs(m, 0x100000, k.dfmt, k.dw, k.dh, dst)) {
        std::printf("FAIL %s: layout\n", what);
        return void(++failures);
    }
    ref = dst;
    pp::Blit b = k.b;
    b.mask = k.mask;
    const bool refd = sw::sw_pipe_blit_region(nullptr, ~uint64_t{0}, ref.ref(), src.ref(), b);
    enc::Pass p;
    enc::BlitProgs* progs = nullptr;
    bool empty = false;
    const char* why = nullptr;
    const enc::Gpu g = m.gpu();
    const bool ok = enc::pass_blit_draws(g, progs, dst.agx(), src.agx(), b, p, empty, &why);
    std::vector<DrawFs> draws;
    if (!ok || !refd || (!empty && !draw_programs(m, p, draws))) {
        std::printf("FAIL %s: %s\n", what, !refd ? "reference" : !ok ? (why ? why : "?") : "draw words");
        enc::blit_progs_destroy(g, progs);
        return void(++failures);
    }
    const bool depth = k.mask & abi::kPipeBlitDepth, stencil = k.mask & abi::kPipeBlitStencil;
    ++checks;
    if (empty) {
        if (ref.lin != dst.lin) std::printf("FAIL %s: empty, reference changed pixels\n", what), ++failures;
        return enc::blit_progs_destroy(g, progs);
    }
    ++checks;
    if (draws.size() != (depth ? 1u : 0u) + (stencil ? 9u : 0u)) {
        std::printf("FAIL %s: %zu draws\n", what, draws.size());
        enc::blit_progs_destroy(g, progs);
        return void(++failures);
    }
    const pp::BlitSpan bx = pp::blit_span(k.b, 0, k.dw, k.sw), by = pp::blit_span(k.b, 1, k.dh, k.sh);
    const pp::Rect r{bx.p0, by.p0, bx.p1 - bx.p0, by.p1 - by.p0};
    uint8_t* img = m.vram.data() + dst.vram;
    std::vector<Lane> lanes;
    std::string err;
    size_t di = 0;
    auto run = [&](const DrawFs& d) {
        ZsTex zt{m, src};
        zt.descs = d.usc.textures;
        TexModel unused{m, 0, {nullptr, nullptr}};
        (void)unused;
        lanes.assign(size_t{r.w} * r.h, Lane{});
        for (uint32_t base = 0; base < r.w * r.h; base += agxsim::kMaxLanes) {
            agxsim::Machine s;
            s.lanes = r.w * r.h - base < agxsim::kMaxLanes ? r.w * r.h - base : agxsim::kMaxLanes;
            s.garbage(7);
            for (const auto& [va, bytes] : m.mem) s.mem[va] = bytes;
            for (const Usc::Uniform& u : d.usc.uniforms) {
                const uint8_t* q = m.at(u.buffer, 2 * u.count);
                if (!q) return err = "uniforms", false;
                for (uint32_t h = 0; h < u.count; ++h) s.ureg[u.start + h] = static_cast<uint16_t>(q[2 * h] | q[2 * h + 1] << 8);
            }
            s.cf.assign(64, std::vector<uint32_t>(agxsim::kMaxLanes, agxsim::u(1.0f)));
            for (uint32_t l = 0; l < s.lanes; ++l) s.sr_pos[0][l] = r.x + (base + l) % r.w, s.sr_pos[1][l] = r.y + (base + l) / r.w;
            s.tex = std::ref(zt);
            if (!s.run(d.code) || zt.bad) return err = s.err.empty() ? "texture loads" : s.err, false;
            for (uint32_t l = 0; l < s.lanes; ++l)
                lanes[base + l].killed = s.killed[l], lanes[base + l].depth_written = s.depth_written[l],
                lanes[base + l].depth = s.depth[l];
        }
        return true;
    };
    bool good = true;
    for (const DrawFs& d : draws) good = good && draw_frame(m, p, d, r, err);
    // depth ALWAYS and written; stencil REPLACE under ALWAYS: reference 0 into every bit, then 0xff into one bit each
    if (depth && good && ((draws[0].word[2] >> 24 & 7) != 7 || (draws[0].word[2] >> 21 & 1)))
        err = "depth state", good = false;
    for (uint32_t i = 0; good && stencil && i < 9; ++i) {
        const DrawFs& d = draws[(depth ? 1 : 0) + i];
        const uint32_t ref_want = i ? 0xff : 0, mask_want = i ? 1u << (i - 1) : 0xff;
        if ((d.word[2] & 0xff) != ref_want || (d.word[4] & 0xff) != mask_want || (d.word[4] >> 16 & 7) != 2 ||
            (d.word[4] >> 25 & 7) != 7)
            err = "stencil state", good = false;
    }
    if (depth && good) {
        good = run(draws[di++]);
        for (uint32_t i = 0; good && i < lanes.size(); ++i) {
            if (lanes[i].killed || !lanes[i].depth_written) {
                err = "depth not written", good = false;
                break;
            }
            uint8_t* q = img + layout::offset(dst.l.z, 0, 0, r.x + i % r.w, r.y + i / r.w);
            float v = agxsim::f(lanes[i].depth);
            v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
            if (dst.l.z16) {
                const uint32_t z = static_cast<uint32_t>(v * 65535.0f + 0.5f);
                q[0] = static_cast<uint8_t>(z), q[1] = static_cast<uint8_t>(z >> 8);
            } else {
                std::memcpy(q, &v, 4);
            }
        }
    }
    for (uint32_t bit = 0; good && stencil && bit < 9; ++bit) {
        good = run(draws[di++]);
        for (uint32_t i = 0; good && i < lanes.size(); ++i) {
            uint8_t& q = img[dst.l.s_offset + layout::offset(dst.l.s, 0, 0, r.x + i % r.w, r.y + i / r.w)];
            if (!bit) q = lanes[i].killed ? q : 0;
            else if (!lanes[i].killed) q = static_cast<uint8_t>(q | 1u << (bit - 1));
        }
    }
    ++checks;
    if (!good) {
        std::printf("FAIL %s: program: %s\n", what, err.c_str());
        enc::blit_progs_destroy(g, progs);
        return void(++failures);
    }
    std::vector<uint8_t> got(dst.lin.size());
    enc::zs_copy(dst.l, k.dfmt, img, 0, 0, 0, 0, k.dw, k.dh, nullptr, got.data());
    int bad = 0;
    for (uint32_t i = 0; i < k.dw * k.dh; ++i) {
        if (edge_pixel(k.b, i % k.dw, i / k.dw)) continue;
        const uint8_t *g0 = got.data() + size_t{i} * dst.bpp, *w0 = ref.lin.data() + size_t{i} * dst.bpp;
        bool same = true;
        if (k.dfmt == PipeFmt::kZ24UnormS8Uint) {
            uint32_t a, c;
            std::memcpy(&a, g0, 4), std::memcpy(&c, w0, 4);
            const uint32_t za = a & 0xffffff, zc = c & 0xffffff;
            // bilinear: the coordinate (up to 2^6) and so the weights in float on the GPU, in double in the reference
            same = (a >> 24) == (c >> 24) && (za > zc ? za - zc : zc - za) <= (k.b.filter == abi::PipeFilter::kLinear ? 64u : 1u);
        } else if (k.dfmt == PipeFmt::kZ16Unorm) {
            const int za = g0[0] | g0[1] << 8, zc = w0[0] | w0[1] << 8;
            same = std::abs(za - zc) <= 1;
        } else if (k.dfmt == PipeFmt::kS8Uint) {
            same = g0[0] == w0[0];
        } else {
            float a, c;
            std::memcpy(&a, g0, 4), std::memcpy(&c, w0, 4);
            same = std::fabs(a - c) <= (k.b.filter == abi::PipeFilter::kLinear ? 1e-5f : 0.0f) &&
                   (dst.bpp == 4 || g0[4] == w0[4]);
        }
        ++checks;
        if (same) continue;
        ++failures;
        uint32_t a = 0, c = 0;
        std::memcpy(&a, g0, dst.bpp < 4 ? dst.bpp : 4), std::memcpy(&c, w0, dst.bpp < 4 ? dst.bpp : 4);
        if (++bad <= 2) std::printf("FAIL %s: pixel %u,%u: got %#x want %#x\n", what, i % k.dw, i / k.dw, a, c);
    }
    enc::blit_progs_destroy(g, progs);
}

void t_zs(uint32_t n) {
    struct Pair {
        PipeFmt d, s;
        uint32_t mask;
    };
    constexpr uint32_t D = abi::kPipeBlitDepth, S = abi::kPipeBlitStencil;
    static constexpr Pair kPairs[] = {
        {PipeFmt::kZ32Float, PipeFmt::kZ32Float, D},           {PipeFmt::kZ24UnormS8Uint, PipeFmt::kZ24UnormS8Uint, D | S},
        {PipeFmt::kZ24UnormS8Uint, PipeFmt::kZ24UnormS8Uint, D}, {PipeFmt::kZ24UnormS8Uint, PipeFmt::kZ24UnormS8Uint, S},
        {PipeFmt::kZ16Unorm, PipeFmt::kZ32Float, D},           {PipeFmt::kZ32Float, PipeFmt::kZ16Unorm, D},
        {PipeFmt::kZ32FloatS8X24Uint, PipeFmt::kZ24UnormS8Uint, D | S}, {PipeFmt::kS8Uint, PipeFmt::kS8Uint, S},
        {PipeFmt::kZ24UnormS8Uint, PipeFmt::kZ32Float, D},
    };
    for (uint32_t i = 0; i < n; ++i) {
        ZsCase k;
        const Pair& pr = kPairs[i % (sizeof(kPairs) / sizeof(kPairs[0]))];
        k.dfmt = pr.d, k.sfmt = pr.s, k.mask = pr.mask;
        k.dw = 5 + rnd(30), k.dh = 3 + rnd(14), k.sw = 5 + rnd(30), k.sh = 3 + rnd(14);
        const int32_t dx = static_cast<int32_t>(rnd(k.dw + 6)) - 4, dy = static_cast<int32_t>(rnd(k.dh + 6)) - 4;
        const int32_t sx = static_cast<int32_t>(rnd(k.sw + 6)) - 4, sy = static_cast<int32_t>(rnd(k.sh + 6)) - 4;
        k.b.dst[0] = dx, k.b.dst[2] = dx + 1 + static_cast<int32_t>(rnd(k.dw + 4));
        k.b.dst[1] = dy, k.b.dst[3] = dy + 1 + static_cast<int32_t>(rnd(k.dh + 4));
        k.b.src[0] = sx, k.b.src[2] = sx + 1 + static_cast<int32_t>(rnd(k.sw + 4));
        k.b.src[1] = sy, k.b.src[3] = sy + 1 + static_cast<int32_t>(rnd(k.sh + 4));
        if (rnd(3) == 0) std::swap(k.b.dst[0], k.b.dst[2]);
        if (rnd(3) == 0) std::swap(k.b.src[1], k.b.src[3]);
        k.b.clip = {rnd(3), rnd(3), k.dw, k.dh};
        if (rnd(2)) k.b.clip.w -= rnd(4), k.b.clip.h -= rnd(3);
        // bilinear only converts depth alone (sw_pipe_blit.cc)
        k.b.filter = !(k.mask & S) && rnd(2) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
        run_zs(k);
    }
}

} // namespace

int main(int argc, char** argv) {
    t_whole();
    t_scaled(argc > 2 ? static_cast<uint32_t>(std::atoi(argv[2])) : 300);
    t_zs(argc > 3 ? static_cast<uint32_t>(std::atoi(argv[3])) : 180);
    t_random(argc > 1 ? static_cast<uint32_t>(std::atoi(argv[1])) : 300);
    std::printf("blit: %d cases, %d checks, %d failures\n", cases, checks, failures);
    return failures ? 1 : 0;
}
