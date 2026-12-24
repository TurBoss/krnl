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
    bool ok = false;
};
Usc decode_usc(const Mock& m, uint64_t va) {
    Usc u;
    size_t avail = 0;
    const uint8_t* p = m.at(va, 1, &avail);
    for (size_t o = 0; p && o < avail;) {
        const uint8_t* q = p + o;
        switch (q[0]) {
        case 0x1d: case 0x3d: case 0x9d: o += 8; break;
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

} // namespace

int main(int argc, char** argv) {
    t_whole();
    t_random(argc > 1 ? static_cast<uint32_t>(std::atoi(argv[1])) : 300);
    std::printf("blit: %d cases, %d checks, %d failures\n", cases, checks, failures);
    return failures ? 1 : 0;
}
