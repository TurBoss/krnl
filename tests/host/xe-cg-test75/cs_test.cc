// intel-xe compute shaders: workgroups of simulated EU threads against the software pipeline
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/interp.h"
#include "core/shader/spirv.h"
#include "core/util/sw_fmt.h"
#include "core/util/sw_pipe.h"
#include "drivers/intel-common/render.h"
#include "drivers/intel-xe/eu/cg_int.h"
#include "eusim.h"
#include "hazard.h"
#include "texel.h"
#include "mesa/brwcheck.h"
#include "elkcheck.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include "layout75.h"
#include <functional>
#include <memory>
#include <string>

namespace eu = fb::xe::eu;
namespace ir = gpu::shader;
namespace pipe = gpu::pipe;
using ir::AtomOp;
using ir::Module;
using ir::Op;
using ir::Sem;
using ir::TexRet;
using ir::TexTarget;
using pipe::PipeFmt;

static int g_checks, g_fail;
static const eu::Gen* g_gen = &eu::gfx12();
static bool gfx7() { return g_gen->verx10 < 80; } // and Gfx6
static bool gfx6() { return g_gen->verx10 == 60; }
static bool elk() { return g_gen->verx10 <= 80; } // Mesa's elk validates Gfx6-8, brw (21.3) Gfx9+
static uint32_t mid() { return g_gen->verx10 >= 80 && g_gen->verx10 < 120 ? g_gen->verx10 : 0; } // eusim::Machine::ver
static bool validator_init() {
    switch (g_gen->verx10) {
    case 60: return elkcheck_init(0x0116) == 60;
    case 70: return elkcheck_init(0x0162) == 70;  // IVB GT2
    case 80: return elkcheck_init(0x1616) == 80;  // BDW GT2
    case 90: return brwcheck_init(0x1916) == 0;   // SKL GT2
    case 110: return brwcheck_init(0x8a52) == 0;  // ICL GT2
    default: return g_gen->verx10 < 80 ? elkcheck_init(0x0a26) == 75 : brwcheck_init(0x4905) == 0;
    }
}
static bool hsw() { return gfx7() && !gfx6(); } // and Gfx7.0
static bool ivb() { return g_gen->verx10 == 70; }
static fb::xe::Device g_dev;
static uint32_t raw() { return gfx6() ? 16 : g_gen->verx10 <= 80 ? 4 : 0; } // images as buffers of entries of these bytes
static uint32_t cs_limit() {
    eu::CgOptions o;
    o.gen = g_gen;
    return eu::cg::max_cs_threads(o);
}
static uint32_t g_tiled, g_programs, g_simd16, g_spilled, g_threads, g_barriers, g_atomics;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__), std::printf(__VA_ARGS__), std::printf("\n");            \
        }                                                                                                              \
    } while (0)

struct Rng {
    uint64_t s = 0x9e3779b97f4a7c15ull;
    uint32_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return uint32_t(s >> 16);
    }
    uint32_t below(uint32_t n) { return next() % n; }
};
static Rng g_rng;
static eusim::Scratch g_scratch;
#include "scratch75.inc"

struct World {
    std::vector<uint8_t> vram;
    std::unique_ptr<pipe::State> st = std::make_unique<pipe::State>();
    uint32_t groups[3] = {1, 1, 1};
    uint64_t add(uint64_t bytes, bool fill = true) {
        const uint64_t at = (vram.size() + 255) & ~255ull;
        vram.resize(at + ((bytes + 15) & ~15ull)); // buffers are whole pages
        for (uint64_t k = 0; fill && k < bytes; ++k) vram[at + k] = uint8_t(g_rng.next());
        return at;
    }
    void sbuf(uint32_t unit, uint64_t bytes, bool fill = true) { st->sbuf[unit] = {add(bytes, fill), bytes}; }
    void image(uint32_t unit, PipeFmt f, abi::PipeTexTarget t, uint32_t w, uint32_t h, uint32_t d, uint32_t levels = 1, uint32_t level = 0,
               uint32_t first = 0, uint32_t layers = 0, uint32_t pitch = 0) {
        pipe::Image& im = st->img[unit];
        im.tex.fmt = f, im.tex.target = t, im.tex.width = w, im.tex.height = h, im.tex.depth = d, im.tex.levels = levels;
        im.tex.first_layer = first, im.tex.layers = layers, im.tex.pitch = pitch, im.level = level;
        const uint64_t n = pitch ? uint64_t{pitch} * h : pipe::linear_size(f, t, w, h, d, levels);
        im.tex.mem = {add(n, false), n};
        const Conv c = conv(f);
        for (uint64_t k = 0; k + c.bytes <= n && n < 1u << 24; k += c.bytes) { // canonical texels
            uint32_t v[4];
            for (uint32_t& x : v) x = gpu::pipe::fmt_is_integer(f) ? g_rng.next() & 0x7f : eusim::U(float(g_rng.below(4097)) / 4096.0f);
            c.store(v, vram.data() + im.tex.mem.vram + k);
        }
    }
    void cbuf(uint32_t slot, uint32_t vec4s) {
        const uint64_t at = add(vec4s * 16);
        st->cb[2][slot].mem = {at, vec4s * 16ull}, st->cb[2][slot].bytes = vec4s * 16;
    }
};

struct Opts {
    uint32_t slack = 0;    // texel bytes may differ by this
    uint32_t ulps = 16;    // and floats in the buffers by that
    bool fails = false;
    std::function<void(std::vector<uint8_t>&, const World&, uint32_t)> expect; // writes what a width gives where the groups matter
};

// Gfx8-11 track GRF dependencies in hardware unless NoDDClr/NoDDChk turn that off (BDW vol 7 "Use of NoDDClr"); the
// compiler never sets them, so any in the disassembly is an encoder fault the SWSB checker of Gfx12 cannot see
static bool no_dep_ctrl(const void* code, size_t bytes, const char* name) {
    if (g_gen->verx10 < 80 || g_gen->verx10 >= 120) return true;
    std::vector<char> txt(1 << 22);
    if (elk()) elkcheck_disasm(code, bytes, txt.data(), txt.size());
    else brwcheck_disasm(code, bytes, txt.data(), txt.size());
    const bool ok = !std::strstr(txt.data(), "NoDDClr") && !std::strstr(txt.data(), "NoDDChk");
    CHECK(ok, "%s: dependency control set", name);
    return ok;
}

static bool validate(const char* name, const eu::Program& p) {
    static FILE* hf = getenv("XE_CG_HASH") ? std::fopen(getenv("XE_CG_HASH"), "w") : nullptr;
    if (hf) {
        uint64_t h = 0xcbf29ce484222325ull;
        for (const uint32_t x : p.code) h = (h ^ x) * 0x100000001b3ull;
        std::fprintf(hf, "%s %zu %016llx\n", name, p.code.size(), (unsigned long long)h);
    }
    std::vector<char> err(1 << 16);
    const bool ok = (elk() ? elkcheck_validate : brwcheck_validate)(p.code.data(), p.code.size() * 4, err.data(), err.size()) == 1;
    CHECK(ok, "%s: Mesa validation: %s", name, err.data());
    if (ok) (void)no_dep_ctrl(p.code.data(), p.code.size() * 4, name);
    const char* dump = getenv("XE_CG_DUMP");
    if (!ok || (dump && !std::strcmp(dump, name))) {
        std::vector<char> txt(1 << 22);
        if (elk()) elkcheck_disasm(p.code.data(), p.code.size() * 4, txt.data(), txt.size());
        else brwcheck_disasm(p.code.data(), p.code.size() * 4, txt.data(), txt.size());
        std::printf("--- %s simd%u scratch %u barrier %d push %u\n%s", name, p.simd, p.scratch, p.barrier, p.push_regs, txt.data());
    }
    return ok;
}

static uint32_t rd(const std::vector<uint8_t>& v, uint64_t at) {
    uint32_t x = 0;
    if (at + 4 <= v.size()) std::memcpy(&x, v.data() + at, 4);
    return x;
}

// Images of Gfx6 and Gfx7.5 in tiles behind the linear ones
struct Tiling {
    Tiled75 y[32];
    uint64_t at[32] = {};
};
static uint32_t slices(const pipe::Texture& t, uint32_t level) {
    return t.target == abi::PipeTexTarget::k3D ? std::max(t.depth >> level, 1u) : std::max(t.depth, 1u);
}
// Every texel of an image, linear and in tiles: Y with 128 bytes x 32 rows by columns of 16 bytes, X with 512 x 8 by rows
template <class F> static void each_texel(const pipe::Texture& t, const Tiled75& y, F f) {
    for (uint32_t l = 0; l < t.levels; ++l)
        for (uint32_t s = 0; s < slices(t, l); ++s) {
            const Pos75 o = pos75(gfx6(), t, l, s);
            const uint32_t w = std::max(t.width >> l, 1u), h = std::max(t.height >> l, 1u);
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) {
                    const uint32_t bx = (o.x + i) * y.texel, by = o.y + j;
                    f(pipe::linear_offset(t, l, s) + (uint64_t{j} * w + i) * y.texel,
                      y.tiled_x ? (uint64_t{by / 8} * (y.pitch / 512) + bx / 512) * 4096 + by % 8 * 512 + bx % 512
                                : (uint64_t{by / 32} * (y.pitch / 128) + bx / 128) * 4096 + bx % 128 / 16 * 512 + by % 32 * 16 + bx % 16);
                }
        }
}
static bool tile_images(const Module& m, const World& w, std::vector<uint8_t>& vram, Tiling& out) {
    uint32_t n = 0;
    for (const ir::Image& i : m.images) {
        const pipe::Texture& t = w.st->img[i.unit].tex;
        if (!raw() || !w.st->img[i.unit].bound() || t.pitch || t.mem.size >= 1u << 24 || !(out.y[i.unit] = tiled75(gfx6(), t)).tiled) {
            out.y[i.unit] = {};
            continue;
        }
        const uint64_t at = out.at[i.unit] = (vram.size() + 4095) & ~4095ull;
        vram.resize(at + out.y[i.unit].bytes, 0x5a), ++n;
        each_texel(t, out.y[i.unit], [&](uint64_t a, uint64_t b) { std::memcpy(&vram[at + b], &vram[t.mem.vram + a], out.y[i.unit].texel); });
    }
    return n;
}
// The linear images from the tiles. Bytes between the texels may not change.
static void untile_images(const char* name, const Module& m, const World& w, std::vector<uint8_t>& vram, const Tiling& tl) {
    for (const ir::Image& i : m.images) {
        const pipe::Texture& t = w.st->img[i.unit].tex;
        const Tiled75& y = tl.y[i.unit];
        if (!y.tiled) continue;
        uint8_t* p = &vram[tl.at[i.unit]];
        each_texel(t, y, [&](uint64_t a, uint64_t b) { std::memcpy(&vram[t.mem.vram + a], p + b, y.texel), std::memset(p + b, 0x5a, y.texel); });
        uint64_t k = 0;
        while (k < y.bytes && p[k] == 0x5a) ++k;
        CHECK(k == y.bytes, "%s: byte %llu between the texels of image %u changed", name, (unsigned long long)k, i.unit);
    }
}

// One program on the simulator, changing vram
static bool simulate(const char* name, const Module& m, const World& w, std::vector<uint8_t>& vram, const eu::Program& p,
                     const std::vector<eu::Inst>& code, const std::vector<eu::ImageAccess>& access, const Tiling* tl = nullptr) {
    const pipe::State& st = *w.st;
    // Gfx6: a thread runs Program::sets of simd invocations, set k of thread t has invocations from (k * threads + t) * simd on
    const uint32_t n = m.local_size[0] * m.local_size[1] * m.local_size[2], threads = (n + p.simd * p.sets - 1) / (p.simd * p.sets);
    CHECK(p.sets == 1 || gfx6(), "%s: %u sets", name, p.sets);
    CHECK(threads <= cs_limit() && p.many_threads == (threads > 1), "%s: %u threads", name, threads);
    eusim::Compute cs;
    for (uint32_t b = 0; b < 32; ++b)
        if (st.sbuf[b].size) cs.raw[b] = {vram.data() + st.sbuf[b].vram, gfx6() ? std::min<uint64_t>((st.sbuf[b].size + 15) & ~15ull, vram.size() - st.sbuf[b].vram) : st.sbuf[b].size & ~3ull};
    uint32_t dims[eu::kCsSizes + 8][4] = {{w.groups[0], w.groups[1], w.groups[2], 0}};
    for (uint32_t b = 0; b < 32; ++b) dims[eu::kCsSizes + b / 4][b % 4] = uint32_t(st.sbuf[b].size / 4);
    for (const ir::Image& i : m.images) {
        const pipe::Image& im = st.img[i.unit];
        if (tl && tl->y[i.unit].tiled) { // as raw_image() of render_pipe.cc
            const Tiled75& y = tl->y[i.unit];
            const pipe::Texture& t = im.tex;
            const bool volume = t.target == abi::PipeTexTarget::k3D;
            const uint32_t v = im.level;
            const Pos75 o = pos75(gfx6(), t, v, volume ? 0 : t.first_layer);
            const uint32_t size[4] = {std::max(t.width >> v, 1u), std::max(t.height >> v, 1u), volume ? slices(t, v) : pipe::view_layers(t), y.pitch * (y.tiled_x ? 8 : 32)};
            const uint32_t place[4] = {o.x, o.y, volume ? pos75(gfx6(), t, v, 1u << v).y - o.y : y.qpitch, volume ? (v ? pos75(gfx6(), t, v, 1).x : 0) | v << 16 : 0};
            std::memcpy(dims[1 + i.unit], size, 16), std::memcpy(dims[eu::kImagePlace + i.unit], place, 16);
            cs.raw[access[i.unit].bti - eu::kBtBuf] = {vram.data() + tl->at[i.unit], y.bytes};
            continue;
        }
        fb::xe::ImageLevel l;
        if (!fb::xe::image_level(g_dev, im, l)) continue;
        const uint32_t d[4] = {l.width, l.height, l.depth, l.row};
        std::memcpy(dims[1 + i.unit], d, 16);
        const eu::ImageAccess& a = access[i.unit];
        if (a.bytes) {
            const uint64_t at = im.tex.mem.vram + l.offset - a.skew, size = (a.skew + l.texels * a.bytes + raw() - 1) & ~uint64_t{raw() - 1};
            cs.raw[a.bti - eu::kBtBuf] = {vram.data() + at, std::min<uint64_t>(size, vram.size() - at)};
            continue;
        }
        const PipeFmt f = a.pack == eu::ImageAccess::Pack::kNative ? im.tex.fmt : pipe::fmt_info(im.tex.fmt).bytes == 2 ? PipeFmt::kR16Uint : PipeFmt::kR32Uint;
        const Conv c = conv(f);
        for (uint32_t s = 0; s < a.surfaces; ++s) {
            eusim::Compute::Typed& t = cs.typed[a.bti + s];
            const uint64_t first = uint64_t{s} << eu::kImageTexelBits;
            t.p = vram.data() + im.tex.mem.vram + l.offset + first * c.bytes;
            t.texels = std::min<uint64_t>(l.texels - first, 1ull << eu::kImageTexelBits);
            t.bytes = c.bytes, t.channels = a.pack == eu::ImageAccess::Pack::kNative ? a.channels : 1, t.load = c.load, t.store = c.store;
        }
    }
    std::vector<std::vector<uint8_t>> cb(16);
    for (const ir::ConstBuf& c : m.cbufs) {
        const pipe::CBuf& b = st.cb[2][c.binding];
        cb[c.binding].assign(vram.begin() + long(b.mem.vram), vram.begin() + long(b.mem.vram + b.bytes));
        cb[c.binding].resize(c.vec4s * 16);
    }
    const uint32_t part = (m.shared_bytes + 15) & ~15u, slice = gfx6() ? part * 2 : hsw() && !ivb() && part ? (g_rng.below(16 - (part - 1) / 4096)) * 4096 : 0; // the parts before and behind belong to others
    cs.slm.resize(gfx6() ? part * 4 : hsw() && part ? 65536 : m.shared_bytes), cs.slm_bytes = m.shared_bytes;
    std::vector<std::unique_ptr<eusim::Machine>> th(threads);
    for (uint32_t g2 = 0; g2 < w.groups[2]; ++g2)
        for (uint32_t g1 = 0; g1 < w.groups[1]; ++g1)
            for (uint32_t g0 = 0; g0 < w.groups[0]; ++g0) {
                for (size_t b = 0; b < cs.slm.size(); ++b) cs.slm[b] = b - slice < m.shared_bytes ? 0 : 0xa5;
                uint32_t id_bits = 0;
                const uint32_t id0 = g_scratch.next_id() % 280;
                for (uint32_t t = 0; t < threads; ++t) {
                    th[t] = std::make_unique<eusim::Machine>();
                    eusim::Machine& x = *th[t];
                    for (uint8_t& b : x.g) b = uint8_t(g_rng.next()); // registers start with whatever was there
                    for (uint16_t& f : x.flag) f = uint16_t(g_rng.next());
                    x.cs = &cs, x.simd = p.simd, x.rot = g_rng.next(), x.ver = mid();
                    const uint32_t left = n - t * p.simd;
                    x.dispatch = left >= p.simd ? (1u << p.simd) - 1 : (1u << left) - 1;
                    x.set(0, 0, 0), x.set(0, 7, g2), x.set(0, 1, g0), x.set(0, 6, g1);
                    // Thread numbers as the PRM has them for compute: subslice, 10 units of 16, 7 threads of 8; on Gfx6 unit and thread
                    const uint32_t hwt = (id0 + t * 37) % (gfx6() ? 60 : 280);
                    const uint32_t id = gfx6() ? hwt / 5 << 3 | hwt % 5 : hwt / 70 << 7 | hwt % 70 / 7 << 3 | hwt % 7;
                    x.scratch_space(g_scratch, p.scratch, gfx6() ? 128 : 512, id, !gfx6(), gfx6() ? 10 : 11);
                    if (gfx6()) {
                        x.gfx7 = x.gfx6 = true, x.dispatch = 0xffff; // media threads start with 16 channels, also those of 8
                        x.set(0, 2, (g_rng.next() & 15) << 24 | (g_rng.next() & 31) << 4);
                        x.sr0 = (g_rng.next() & ~0xf07u) | id >> 3 << 8 | (id & 7);
                    }
                    if (hsw()) { // PRM, "GPGPU thread payload": index of the shared memory, URB handle, barrier and enable bits, descriptor
                        x.gfx7 = true, x.ivb = ivb();
                        x.set(0, 0, slice / 4096 << 24 | (g_rng.next() & 0xffff));
                        if (!t) id_bits = (g_rng.next() & 15) << 24 | uint32_t(p.barrier) << 29 | uint32_t(m.shared_bytes != 0) << 28 | (g_rng.next() & 63) << 4;
                        x.set(0, 2, id_bits), x.set(0, 4, g_rng.next() & ~16u);
                    }
                    CHECK(p.grf_start == 1 && p.push.size() == 2 * p.push_regs, "%s: payload", name);
                    for (size_t k = 0; k < p.push.size(); ++k)
                        for (uint32_t c = 0; c < 4; ++c) {
                            const eu::PushRef& r = p.push[k];
                            x.wr32(uint32_t(1 + k / 2) * 32 + uint32_t(k % 2) * 16 + c * 4,
                                   r.binding == eu::kDriverCb ? dims[r.vec4][c] : rd(cb[r.binding], r.vec4 * 16 + c * 4));
                        }
                    for (size_t k = 0; k < p.pull.size(); ++k) x.buf[k] = cb[p.pull[k]];
                    uint32_t at = 1 + p.push_regs;
                    if (gfx6()) {
                        const uint32_t v[8] = {g_rng.next(), g0, g1, g2, slice / 4, left >= p.simd || p.sets > 1 ? (1u << p.simd) - 1 : (1u << left) - 1,
                                               eusim::Scratch::kBase, g_scratch.log};
                        std::memcpy(x.g + at++ * 32, v, 32);
                    }
                    for (uint32_t k = 0; k < p.sets; ++k)
                        for (uint32_t d = 0; d < 3; ++d) {
                            if (!(p.local_ids >> d & 1)) continue;
                            for (uint32_t l = 0; l < p.simd; ++l) {
                                const uint32_t i = (k * threads + t) * p.simd + l, *s = m.local_size;
                                uint16_t id = uint16_t(d == 0 ? i % s[0] : d == 1 ? i / s[0] % s[1] : i / (s[0] * s[1]));
                                if (p.sets > 1 && i >= n) id = 0xffff;
                                std::memcpy(x.g + at * 32 + l * 2, &id, 2);
                            }
                            ++at;
                        }
                    x.start(code);
                }
                g_threads += threads;
                for (bool running = true; running;) { // all threads reach a barrier before any passes it
                    running = false;
                    uint32_t done = 0;
                    const uint32_t first = g_rng.below(threads);
                    for (uint32_t k = 0; k < threads; ++k) {
                        eusim::Machine& x = *th[(first + k) % threads];
                        const bool end = x.resume(code);
                        if (!x.error.empty()) {
                            CHECK(false, "%s simd%u: simulator: %s", name, p.simd, x.error.c_str());
                            return false;
                        }
                        done += end, running |= !end;
                    }
                    if (done && running) {
                        CHECK(false, "%s: barrier without every thread", name);
                        return false;
                    }
                    g_barriers += running;
                    if (running)
                        for (const auto& x : th)
                            CHECK(x->fences[0] + x->fences[1] >= x->barriers || gfx6() || (!m.shared_bytes && m.sbufs.empty() && m.images.empty()), "%s: barrier without fence", name);
                }
            }
    for (size_t b = 0; b < cs.slm.size(); ++b)
        if (b - slice >= m.shared_bytes) CHECK(cs.slm[b] == 0xa5, "%s: shared memory of another group written", name);
    g_atomics += cs.atomics;
    return true;
}

// Texels of packed formats may round either way at the middle between two values
static bool near(const Module& m, const World& w, const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, size_t at) {
    for (const ir::Image& i : m.images) {
        const pipe::Texture& t = w.st->img[i.unit].tex;
        if (at < t.mem.vram || at >= t.mem.vram + t.mem.size) continue;
        const Conv c = conv(t.fmt);
        gpu::sw::ChanLayout l;
        gpu::sw::chan_layout(t.fmt, l);
        const size_t texel = at - (at - t.mem.vram) % c.bytes;
        if (c.bytes > 8) return false;
        uint64_t x = 0, y = 0;
        std::memcpy(&x, a.data() + texel, c.bytes), std::memcpy(&y, b.data() + texel, c.bytes);
        for (uint32_t k = 0; k < 4; ++k) {
            const uint64_t max = (1ull << l.bits[k]) - 1;
            if (std::abs(int(x >> l.off[k] & max) - int(y >> l.off[k] & max)) > 1) return false;
        }
        return true;
    }
    return false;
}

static bool run(const char* name, const Module& m, World& w, const Opts& o = {}) {
    const char* err = nullptr;
    if (!ir::validate(m, &err)) {
        CHECK(false, "%s: invalid module: %s", name, err);
        return false;
    }
    std::vector<uint8_t> want = w.vram;
    w.st->cs_ir = &m;
    pipe::Dispatch d;
    for (uint32_t k = 0; k < 3; ++k) d.groups[k] = w.groups[k];
    CHECK(gpu::sw::sw_pipe_dispatch(want.data(), want.size(), *w.st, d), "%s: software dispatch", name);
    if (o.expect) {
        const std::vector<uint8_t> soft = want;
        o.expect(want, w, ir::interp::kLanes);
        CHECK(soft == want, "%s: the software pipe differs from the expected values", name);
    }

    std::vector<eu::ImageAccess> access(32);
    uint32_t bti = eu::kBtImage;
    for (const ir::Image& i : m.images) {
        fb::xe::ImageLevel l;
        uint32_t surf = 0;
        const pipe::Image& im = w.st->img[i.unit];
        if (!im.bound()) continue;
        CHECK(fb::xe::fmt_image(im.tex.fmt, raw(), access[i.unit], surf) && fb::xe::image_level(g_dev, im, l), "%s: image %u", name, i.unit);
        access[i.unit].bti = uint8_t(bti), access[i.unit].surfaces = uint8_t(raw() ? 1 : (l.texels + (1ull << eu::kImageTexelBits) - 1) >> eu::kImageTexelBits);
        if (raw()) access[i.unit].skew = uint8_t((im.tex.mem.vram + l.offset) & (raw() - 1));
        bti += access[i.unit].surfaces;
    }
    const uint32_t n = m.local_size[0] * m.local_size[1] * m.local_size[2];
    bool ok = true;
    struct Mode {
        uint32_t simd, grfs;
        bool opt;
    };
    const Mode modes[] = {{0, 0, true}, {8, 0, true}, {16, 0, true}, {8, 0, false}, {16, 0, false}, {8, 12, true}, {16, 24, true}, {8, 6, true}, {16, 12, true}};
    Tiling tl;
    std::vector<uint8_t> tiles = w.vram;
    const bool tiled = tile_images(m, w, tiles, tl);
    std::vector<eu::ImageAccess> in_tiles = access;
    for (const ir::Image& i : m.images)
        if (tl.y[i.unit].tiled) in_tiles[i.unit].tiled = true, in_tiles[i.unit].skew = 0;
    for (uint32_t k = 0; k < std::size(modes) * (1 + tiled); ++k) {
        const Mode& md = modes[k % std::size(modes)];
        const bool y = k >= std::size(modes);
        if (md.simd && n > md.simd * cs_limit() && !gfx6()) continue; // Gfx6 runs sets of invocations instead
        eu::CgOptions cg;
        cg.gen = g_gen, cg.images = (y ? in_tiles : access).data(), cg.optimize = md.opt, cg.max_grfs = md.grfs;
        eu::Program p;
        gpu::Vec<eu::Inst> list;
        err = nullptr;
        uint32_t simd = md.simd;
        if (!simd) { // the width the driver gets
            if (!eu::compile(m, cg, p, &err)) simd = 8;
            else simd = p.simd, g_simd16 += simd == 16;
        }
        if (!err) err = eu::cg::compile_width(m, cg, simd, p, &list);
        if (o.fails || (n > 16 * cs_limit() && !gfx6())) {
            CHECK(err, "%s: compiled", name);
            return false;
        }
        CHECK(!err, "%s simd%u grfs %u: compile: %s", name, simd, md.grfs, err);
        if (err) return false;
        ++g_programs, g_spilled += p.spilled != 0;
        scratch_entry(name, m, p);
        ok &= validate(name, p);
        if (getenv("XE_CG_HASH_ONLY")) continue; // compile, validate and hash only
        bool loops = false;
        for (const eu::Inst& i : list) loops |= i.op == eu::Op::kWhile;
        std::string why;
        if (!loops && g_gen->verx10 >= 120) CHECK(hazard_check(list, why), "%s: SWSB hazard: %s", name, why.c_str());
        std::vector<uint8_t> got = y ? tiles : w.vram;
        g_tiled += y;
        if (o.expect) want = w.vram, o.expect(want, w, simd);
        if (!simulate(name, m, w, got, p, std::vector<eu::Inst>(list.begin(), list.end()), y ? in_tiles : access, y ? &tl : nullptr)) return false;
        if (y) untile_images(name, m, w, got, tl), got.resize(w.vram.size());
        for (size_t k = 0; k < got.size(); ++k)
            if (got[k] != want[k] && !(o.slack && near(m, w, got, want, k)) &&
                !(o.slack && k < w.st->img[m.images[0].unit].tex.mem.vram && std::abs(int(rd(want, k & ~size_t{3})) - int(rd(got, k & ~size_t{3}))) <= int(o.ulps))) {
                const size_t a = k & ~size_t{3};
                CHECK(false, "%s simd%u grfs %u opt %d: byte %zu: want %02x got %02x before %02x, %08x", name, simd, md.grfs, md.opt, k, want[k], got[k], w.vram[k], rd(want, a));
                for (uint32_t b = 0; b < 32; ++b)
                    if (w.st->sbuf[b].size && k >= w.st->sbuf[b].vram && k < w.st->sbuf[b].vram + w.st->sbuf[b].size)
                        std::printf("  buffer %u dword %zu, %08x before\n", b, size_t(k - w.st->sbuf[b].vram) / 4, rd(w.vram, a));
                ok = false;
                break;
            }
        ++g_checks;
    }
    return ok;
}

// --- programs ---
static ir::Src immu(Module& m, uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return ir::msrc(m.imm_u(x, y, z, w)); }
static ir::Src rep(ir::Src s, uint32_t c) { return ir::swizzled(s, ir::swz_rep(c)); }
static ir::Src iu(Module& m, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return ir::msrc(m.imm_u(a, b, c, d)); }
static ir::Src iu(Module& m, uint32_t a) { return iu(m, a, a, a, a); }
static ir::Src fi(Module& m, float a) { return ir::msrc(m.imm_f(a, a, a, a)); }
static ir::Dst none(uint8_t mask = ir::kMaskAll) { return {ir::File::kNone, mask, false, 0, 0, ir::kNoRel}; }
static void size_of(Module& m, uint32_t x, uint32_t y, uint32_t z) {
    m.stage = ir::Stage::kCompute, m.local_size[0] = x, m.local_size[1] = y, m.local_size[2] = z;
}
// r.x = invocation number over the whole dispatch
static uint32_t global_index(Module& m) {
    const uint32_t g = m.input(Sem::kGlobalId), n = m.input(Sem::kNumGroups), r = m.temp(2);
    m.emit(Op::kIMul, ir::rdst(r), ir::isrc(n), iu(m, m.local_size[0], m.local_size[1], m.local_size[2], 0));
    m.emit(Op::kIMul, ir::rdst(r + 1, 1), rep(ir::isrc(g), 2), rep(ir::rsrc(r), 1));
    m.emit(Op::kIAdd, ir::rdst(r + 1, 1), rep(ir::rsrc(r + 1), 0), rep(ir::isrc(g), 1));
    m.emit(Op::kIMul, ir::rdst(r + 1, 1), rep(ir::rsrc(r + 1), 0), rep(ir::rsrc(r), 0));
    m.emit(Op::kIAdd, ir::rdst(r, 1), rep(ir::rsrc(r + 1), 0), rep(ir::isrc(g), 0));
    return r;
}
static uint32_t scaled(Module& m, uint32_t idx, uint32_t bytes) {
    const uint32_t a = m.temp();
    m.emit(Op::kIMul, ir::rdst(a), rep(ir::rsrc(idx), 0), iu(m, bytes));
    return a;
}

static void ids() {
    const uint32_t sizes[][3] = {{1, 1, 1}, {4, 1, 1}, {8, 1, 1}, {3, 5, 2}, {16, 16, 1}, {64, 1, 1}, {512, 1, 1}, {1024, 1, 1}, {7, 1, 9}, {1, 32, 32}, {1, 1, 11}, {1, 9, 1}, {2, 2, 2}};
    for (const auto& s : sizes) {
        Module m;
        size_of(m, s[0], s[1], s[2]);
        m.sbuf(3, true);
        const uint32_t idx = global_index(m), at = scaled(m, idx, 64);
        const Sem sem[] = {Sem::kLocalId, Sem::kGroupId, Sem::kNumGroups, Sem::kLocalIndex};
        const uint32_t t = m.temp();
        for (uint32_t k = 0; k < 4; ++k) {
            m.emit(Op::kMov, ir::rdst(t), k == 3 ? rep(ir::isrc(m.input(sem[k])), 0) : ir::swizzled(ir::isrc(m.input(sem[k])), ir::swz(0, 1, 2, 0)));
            m.emit(Op::kStG, none(), rep(ir::rsrc(at), 0), ir::rsrc(t)).unit = 3;
            m.emit(Op::kIAdd, ir::rdst(at), ir::rsrc(at), iu(m, 16));
        }
        World w;
        w.groups[0] = 2, w.groups[1] = 3, w.groups[2] = 2;
        w.sbuf(3, uint64_t{s[0]} * s[1] * s[2] * 12 * 64);
        char n[48];
        std::snprintf(n, sizeof(n), "ids_%ux%ux%u", s[0], s[1], s[2]);
        run(n, m, w);
    }
}

// Loads and stores of all masks at addresses inside, across the end and far outside
static void buffers() {
    for (uint32_t mask = 1; mask < 16; ++mask)
        for (uint32_t kind = 0; kind < 3; ++kind) {
            Module m;
            size_of(m, 24, 1, 1);
            m.sbuf(0, false), m.sbuf(1, true), m.sbuf(2, false);
            const uint32_t idx = global_index(m), a = scaled(m, idx, 12), o = scaled(m, idx, 32), v = m.temp(2);
            m.emit(Op::kMov, ir::rdst(v), iu(m, 0x11, 0x22, 0x33, 0x44));
            const ir::Src at = kind == 2 ? iu(m, 8) : rep(ir::rsrc(a), 0);
            if (kind == 1) m.emit(Op::kIAdd, ir::rdst(a), ir::rsrc(a), iu(m, 0x7fffff00u));
            m.emit(Op::kLdG, ir::rdst(v, uint8_t(mask)), at).unit = 0;
            m.emit(Op::kLdG, ir::rdst(v + 1), at).unit = 2; // unbound
            m.emit(Op::kIAdd, ir::rdst(v), ir::rsrc(v), ir::rsrc(v + 1));
            m.emit(Op::kStG, none(), rep(ir::rsrc(o), 0), ir::rsrc(v)).unit = 1;
            m.emit(Op::kIAdd, ir::rdst(o), ir::rsrc(o), iu(m, 16));
            m.emit(Op::kStG, none(uint8_t(mask)), rep(ir::rsrc(o), 0), ir::swizzled(ir::rsrc(v), ir::swz(3, 2, 1, 0))).unit = 1;
            World w;
            w.groups[0] = 3;
            w.sbuf(0, 72 * 12 - 30), w.sbuf(1, 72 * 32 - 24);
            char n[48];
            std::snprintf(n, sizeof(n), "buffer_m%x_%u", mask, kind);
            run(n, m, w);
        }
}

static void atomics() {
    for (uint32_t op = 0; op <= uint32_t(AtomOp::kCmpXchg); ++op)
        for (uint32_t kind = 0; kind < 4; ++kind) { // bit 0 shared memory, bit 1 result unused
            Module m;
            size_of(m, 20, 1, 1);
            m.sbuf(0, true), m.sbuf(1, true), m.sbuf(2, false);
            const uint32_t idx = global_index(m), a = scaled(m, idx, 4), v = m.temp(3), li = m.input(Sem::kLocalIndex);
            m.emit(Op::kLdG, ir::rdst(v), rep(ir::rsrc(a), 0)).unit = 2;
            const bool sh = kind & 1;
            if (sh) {
                m.shared_bytes = 76; // the last one is outside
                m.emit(Op::kIMul, ir::rdst(v + 2), rep(ir::isrc(li), 0), iu(m, 4));
                m.emit(Op::kStS, none(1), ir::rsrc(v + 2), rep(ir::rsrc(v), 1));
            }
            for (uint32_t round = 0; round < 2; ++round) {
                const ir::Dst d = ir::rdst(v + 1, round ? 3 : 1);
                ir::Inst& i = sh ? m.emit(Op::kAtomS, d, ir::rsrc(v + 2), rep(ir::rsrc(v), round ? 0 : 2), rep(ir::rsrc(v), 1))
                                 : m.emit(Op::kAtomG, d, rep(ir::rsrc(a), 0), rep(ir::rsrc(v), round ? 0 : 2), rep(ir::rsrc(v), 1));
                i.atom = AtomOp(op);
                if (!(kind & 2)) m.emit(Op::kStG, none(1), rep(ir::rsrc(a), 0), rep(ir::rsrc(v + 1), 0)).unit = 1;
                if (sh) m.emit(Op::kBarrier);
            }
            if (sh) m.emit(Op::kLdS, ir::rdst(v + 1, 1), ir::rsrc(v + 2)), m.emit(Op::kStG, none(1), rep(ir::rsrc(a), 0), rep(ir::rsrc(v + 1), 0));
            World w;
            w.groups[1] = 2;
            w.sbuf(0, 160), w.sbuf(1, 160), w.sbuf(2, 176);
            if (op == uint32_t(AtomOp::kCmpXchg)) // half of the compares hit
                for (uint32_t k = 0; k < 40; k += 2) std::memcpy(w.vram.data() + w.st->sbuf[0].vram + 4 * k, w.vram.data() + w.st->sbuf[2].vram + 4 * k + 4, 4);
            char n[48];
            std::snprintf(n, sizeof(n), "atomic%u_%u", op, kind);
            run(n, m, w);
        }
}

// Every invocation publishes a value, reads that of another one after a barrier and adds to a common counter
static void shared_barrier() {
    const uint32_t sizes[][3] = {{8, 1, 1}, {16, 1, 1}, {5, 5, 3}, {128, 1, 1}, {32, 32, 1}};
    for (const auto& s : sizes) {
        Module m;
        size_of(m, s[0], s[1], s[2]);
        const uint32_t n = s[0] * s[1] * s[2];
        m.sbuf(0, true);
        m.shared_bytes = n * 16 + 16;
        const uint32_t idx = global_index(m), li = m.input(Sem::kLocalIndex), o = scaled(m, idx, 16), t = m.temp(5);
        m.emit(Op::kIMul, ir::rdst(t, 1), rep(ir::isrc(li), 0), iu(m, 16));
        m.emit(Op::kIMul, ir::rdst(t + 1), rep(ir::rsrc(idx), 0), iu(m, 3, 5, 7, 11));
        m.emit(Op::kStS, none(), rep(ir::rsrc(t), 0), ir::rsrc(t + 1));
        m.emit(Op::kAtomS, ir::rdst(t + 4, 1), iu(m, n * 16), rep(ir::rsrc(idx), 0), iu(m, 0)).atom = AtomOp::kAdd;
        m.emit(Op::kBarrier);
        m.emit(Op::kIAdd, ir::rdst(t + 2, 1), rep(ir::isrc(li), 0), iu(m, 13));
        m.emit(Op::kUMod, ir::rdst(t + 2, 1), rep(ir::rsrc(t + 2), 0), iu(m, n));
        m.emit(Op::kIMul, ir::rdst(t + 2, 1), rep(ir::rsrc(t + 2), 0), iu(m, 16));
        m.emit(Op::kLdS, ir::rdst(t + 3), rep(ir::rsrc(t + 2), 0));
        m.emit(Op::kLdS, ir::rdst(t + 4, 1), iu(m, n * 16));
        m.emit(Op::kIAdd, ir::rdst(t + 3, 8), ir::rsrc(t + 3), rep(ir::rsrc(t + 4), 0));
        m.emit(Op::kBarrier);
        m.emit(Op::kStS, none(), rep(ir::rsrc(t), 0), ir::rsrc(t + 3));
        m.emit(Op::kBarrier);
        m.emit(Op::kLdS, ir::rdst(t + 4), rep(ir::rsrc(t + 2), 0));
        m.emit(Op::kIAdd, ir::rdst(t + 3), ir::rsrc(t + 3), ir::rsrc(t + 4));
        m.emit(Op::kStG, none(), rep(ir::rsrc(o), 0), ir::rsrc(t + 3));
        m.emit(Op::kMemBar);
        World w;
        w.groups[0] = 2;
        w.sbuf(0, n * 32);
        char nm[48];
        std::snprintf(nm, sizeof(nm), "shared_%u", n);
        const uint32_t before = g_barriers;
        run(nm, m, w);
        CHECK(n <= 8 || g_barriers > before || (gfx6() && n > 768), "%s: no barrier ran", nm);
    }
}

static void images() {
    struct Shape {
        TexTarget t;
        abi::PipeTexTarget pt;
        uint32_t w, h, d, levels, level, first, layers, pitch_texels;
    };
    using P = abi::PipeTexTarget;
    const Shape shapes[] = {
        {TexTarget::k2D, P::k2D, 13, 7, 1, 1, 0, 0, 0, 0},       {TexTarget::k2D, P::k2D, 13, 7, 1, 1, 0, 0, 0, 32},
        {TexTarget::k2D, P::k2D, 26, 14, 1, 4, 1, 0, 0, 0},      {TexTarget::k1D, P::k1D, 50, 1, 1, 1, 0, 0, 0, 0},
        {TexTarget::kBuffer, P::kBuffer, 77, 1, 1, 1, 0, 0, 0, 0}, {TexTarget::k3D, P::k3D, 12, 10, 8, 3, 1, 0, 0, 0},
        {TexTarget::k2DArray, P::k2DArray, 6, 5, 7, 2, 0, 2, 3, 0}, {TexTarget::k1DArray, P::k1DArray, 9, 1, 6, 1, 0, 1, 4, 0},
        {TexTarget::k2DArray, P::kCube, 5, 5, 6, 1, 0, 0, 0, 0},    {TexTarget::k2DArray, P::kCubeArray, 4, 4, 18, 1, 0, 6, 12, 0},
    };
    const PipeFmt fmts[] = {
#define X(n) PipeFmt::n,
        SW_COLOR_FORMATS(X)
#undef X
    };
    uint32_t nf = 0;
    for (const PipeFmt f : fmts) {
        eu::ImageAccess ia;
        uint32_t surf;
        if (!fb::xe::fmt_image(f, raw(), ia, surf)) {
            // the screen formats have no SURFACE_FORMAT, so no texture cap either (fmt_image, fmt_caps)
            CHECK(f == PipeFmt::kR9G9B9E5Float || pipe::fmt_texture_by_caps(f), "format %u has no access", unsigned(f));
            continue;
        }
        ++nf;
        uint32_t si = 0;
        for (const Shape& s : shapes) {
            ++si;
            if (si > 2 && nf % 5 != si % 5) continue; // every format in two shapes or three
            const bool integer = pipe::fmt_is_integer(f);
            const TexRet ret = integer ? TexRet::kUint : TexRet::kFloat;
            Module m;
            size_of(m, 10, 3, 1);
            m.image(4, s.t, ret, false), m.image(9, s.t, ret, true), m.sbuf(0, true);
            const uint32_t idx = global_index(m), o = scaled(m, idx, 16), g = m.input(Sem::kGlobalId), t = m.temp(4);
            // coordinates reach beyond every edge
            m.emit(Op::kISub, ir::rdst(t), ir::isrc(g), iu(m, 2, 1, 1, 0));
            if (s.t == TexTarget::k1DArray) m.emit(Op::kMov, ir::rdst(t, 2), rep(ir::isrc(g), 2));
            ir::Inst& l = m.emit(Op::kLdImg, ir::rdst(t + 1), ir::rsrc(t));
            l.unit = 4, l.target = s.t;
            m.emit(Op::kStG, none(), rep(ir::rsrc(o), 0), ir::rsrc(t + 1)).unit = 0;
            const uint8_t mk = uint8_t(1 + idx % 3 + si);
            ir::Inst& l2 = m.emit(Op::kLdImg, ir::rdst(t + 3, uint8_t(mk & 15 ? mk & 15 : 8)), ir::swizzled(ir::rsrc(t), ir::swz(0, 1, 2, 2)));
            l2.unit = 4, l2.target = s.t;
            if (integer) m.emit(Op::kIAdd, ir::rdst(t + 2), ir::rsrc(t + 1), iu(m, 1, 2, 3, 0));
            else m.emit(Op::kMad, ir::rdst(t + 2), ir::rsrc(t + 1), fi(m, 0.87f), fi(m, 0.06f));
            ir::Inst& st = m.emit(Op::kStImg, none(), ir::rsrc(t), ir::rsrc(t + 2));
            st.unit = 9, st.target = s.t;
            World w;
            w.groups[0] = s.w / 10 + 2, w.groups[1] = s.h / 3 + 2, w.groups[2] = s.d < 8 ? s.d + 2 : 9;
            w.sbuf(0, 30ull * w.groups[0] * w.groups[1] * w.groups[2] * 16);
            const uint32_t pitch = s.pitch_texels * pipe::fmt_info(f).bytes;
            w.image(4, f, s.pt, s.w, s.h, s.d, s.levels, s.level, s.first, s.layers, pitch);
            w.image(9, f, s.pt, s.w, s.h, s.d, s.levels, s.level, s.first, s.layers, pitch);
            char n[48];
            std::snprintf(n, sizeof(n), "image_f%u_%u", unsigned(f), si);
            Opts op;
            op.slack = ia.pack == eu::ImageAccess::Pack::kUnorm || ia.pack == eu::ImageAccess::Pack::kSnorm ? 255 : 0;
            if (op.slack) { // values in the buffer differ in the last bits: compare as floats below
                op.slack = 1;
            }
            run(n, m, w, op);
        }
    }
    CHECK(nf == 45, "%u image formats", nf);
}

// Store edge values into packed formats and read them back as integers
static void texel_packing() {
    const PipeFmt fmts[] = {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm, PipeFmt::kB4G4R4A4Unorm, PipeFmt::kB5G5R5A1Unorm, PipeFmt::kR10G10B10A2Unorm,
                            PipeFmt::kR8G8B8A8Srgb, PipeFmt::kB8G8R8A8Srgb, PipeFmt::kR11G11B10Float, PipeFmt::kR10G10B10A2Uint,
                            PipeFmt::kR16Float, PipeFmt::kR16G16B16A16Float, PipeFmt::kR8G8Snorm, PipeFmt::kR16G16Snorm};
    for (const PipeFmt f : fmts) {
        const bool half = f == PipeFmt::kR16Float || f == PipeFmt::kR16G16B16A16Float, only6 = half || f == PipeFmt::kR8G8Snorm || f == PipeFmt::kR16G16Snorm;
        if (only6 && !raw()) continue; // the others have typed messages or instructions for them
        const TexRet ret = pipe::fmt_is_integer(f) ? TexRet::kUint : TexRet::kFloat;
        Module m;
        size_of(m, 64, 1, 1);
        m.image(0, TexTarget::kBuffer, ret, true), m.image(1, TexTarget::kBuffer, ret, false), m.sbuf(0, false), m.sbuf(1, true);
        const uint32_t idx = global_index(m), a = scaled(m, idx, 16), t = m.temp(2);
        m.emit(Op::kLdG, ir::rdst(t), rep(ir::rsrc(a), 0)).unit = 0;
        ir::Inst& s = m.emit(Op::kStImg, none(), rep(ir::rsrc(idx), 0), ir::rsrc(t));
        s.unit = 0, s.target = TexTarget::kBuffer;
        ir::Inst& l = m.emit(Op::kLdImg, ir::rdst(t + 1), rep(ir::rsrc(idx), 0));
        l.unit = 1, l.target = TexTarget::kBuffer;
        m.emit(Op::kStG, none(), rep(ir::rsrc(a), 0), ir::rsrc(t + 1)).unit = 1;
        World w;
        const uint32_t count = 4096;
        w.groups[0] = count / 64;
        w.sbuf(0, count * 16), w.sbuf(1, count * 16);
        const uint32_t edge[] = {0, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00000u, 0x7f7fffffu, 0x38800000u, 0x387fffffu,
                                 0x38000000u, 0x35800000u, 0x35000000u, 0x35000001u, 0x34ffffffu, 0x477e0000u, 0x477f0000u, 0x477effffu, 0x47800000u, 0x00000001u, 0x3b4d2e1cu};
        for (uint32_t k = 0; k < count * 4; ++k) {
            uint32_t v = k < 22 * 4 ? edge[k / 4] : ret == TexRet::kUint ? g_rng.next() : 0;
            if (k >= 22 * 4 && ret == TexRet::kFloat) {
                if (f == PipeFmt::kR11G11B10Float || half) v = (g_rng.next() & 0x7fffffu) | (100u + g_rng.below(45)) << 23 | (g_rng.below(16) ? 0 : 1u << 31);
                else v = eusim::U(float(int(g_rng.below(1 << 20)) - 4096) / float((1 << 20) - 8192));
            }
            if (!half && only6 && (v & 0x7fffffffu) > 0x7f800000u) v = 0; // the clamp makes a NaN -1, the software 0
            std::memcpy(w.vram.data() + w.st->sbuf[0].vram + 4 * k, &v, 4);
        }
        w.image(0, f, abi::PipeTexTarget::kBuffer, count - 3, 1, 1);
        w.image(1, f, abi::PipeTexTarget::kBuffer, count, 1, 1);
        if (only6) { // all values, also negative ones, denormals and infinities
            const pipe::Mem& mem = w.st->img[1].tex.mem;
            for (uint64_t k = 0; k + 2 <= mem.size; k += 2) {
                uint16_t v = uint16_t(g_rng.next());
                if (half && (v & 0x7c00) == 0x7c00) v &= 0xfc00;
                std::memcpy(w.vram.data() + mem.vram + k, &v, 2);
            }
        }
        Opts o;
        o.slack = ret == TexRet::kFloat && f != PipeFmt::kR11G11B10Float && !half ? 1 : 0;
        char n[48];
        std::snprintf(n, sizeof(n), "pack_f%u", unsigned(f));
        run(n, m, w, o);
    }
    // the largest value of every width reads as exactly 1
    for (uint32_t b = 1; b <= 10; ++b) {
        const float max = float((1u << b) - 1);
        CHECK(max * (1.0f / max) == 1.0f, "reciprocal of %u bits", b);
    }
}

static void image_atomics() {
    for (const PipeFmt f : {PipeFmt::kR32Uint, PipeFmt::kR32Sint, PipeFmt::kR32Float})
        for (uint32_t op = 0; op <= uint32_t(AtomOp::kCmpXchg); ++op) {
            Module m;
            size_of(m, 12, 4, 1);
            const TexRet ret = f == PipeFmt::kR32Uint ? TexRet::kUint : f == PipeFmt::kR32Sint ? TexRet::kInt : TexRet::kFloat;
            if (ret == TexRet::kFloat && AtomOp(op) != AtomOp::kXchg) continue;
            m.image(2, TexTarget::k2DArray, ret, true), m.sbuf(0, true);
            const uint32_t idx = global_index(m), a = scaled(m, idx, 4), g = m.input(Sem::kGlobalId), t = m.temp();
            ir::Inst& i = m.emit(Op::kAtomImg, ir::rdst(t, 1), ir::isrc(g), rep(ir::rsrc(a), 0), rep(ir::rsrc(idx), 0));
            i.unit = 2, i.target = TexTarget::k2DArray, i.atom = AtomOp(op);
            m.emit(Op::kStG, none(1), rep(ir::rsrc(a), 0), rep(ir::rsrc(t), 0));
            World w;
            w.groups[0] = w.groups[1] = 2, w.groups[2] = 4;
            w.sbuf(0, 12 * 4 * 16 * 4);
            w.image(2, f, abi::PipeTexTarget::k2DArray, 22, 7, 3);
            if (op == uint32_t(AtomOp::kCmpXchg))
                for (uint32_t k = 0; k < 22; ++k) std::memcpy(w.vram.data() + w.st->img[2].tex.mem.vram + 4 * k, &k, 4);
            char n[48];
            std::snprintf(n, sizeof(n), "image_atomic%u_f%u", op, unsigned(f));
            run(n, m, w);
        }
}

// Nothing but shared memory, which needs the fence before a barrier as well
static void only_shared() {
    Module m;
    size_of(m, 24, 1, 1);
    m.shared_bytes = 24 * 4;
    const uint32_t li = m.input(Sem::kLocalIndex), a = scaled(m, li, 4), t = m.temp();
    m.emit(Op::kStS, none(1), rep(ir::rsrc(a), 0), rep(ir::rsrc(a), 0));
    m.emit(Op::kBarrier);
    m.emit(Op::kLdS, ir::rdst(t, 1), rep(ir::rsrc(a), 0));
    m.emit(Op::kStS, none(1), rep(ir::rsrc(a), 0), rep(ir::rsrc(t), 0));
    World w;
    run("only_shared", m, w);
}

// Without storage buffers the fence reads an image
static void only_images() {
    Module m;
    size_of(m, 24, 1, 1);
    m.image(5, TexTarget::kBuffer, TexRet::kUint, true), m.image(7, TexTarget::kBuffer, TexRet::kUint, false);
    const uint32_t idx = global_index(m), t = m.temp();
    ir::Inst& l = m.emit(Op::kLdImg, ir::rdst(t), rep(ir::rsrc(idx), 0));
    l.unit = 7, l.target = TexTarget::kBuffer;
    ir::Inst& s = m.emit(Op::kStImg, none(), rep(ir::rsrc(idx), 0), ir::rsrc(t));
    s.unit = 5, s.target = TexTarget::kBuffer;
    m.emit(Op::kBarrier);
    World w;
    w.groups[0] = 3;
    w.image(5, PipeFmt::kR32G32Uint, abi::PipeTexTarget::kBuffer, 70, 1, 1), w.image(7, PipeFmt::kR16G16Uint, abi::PipeTexTarget::kBuffer, 75, 1, 1);
    run("only_images", m, w);
}

// More texels than a typed buffer surface holds
static void big_image() {
    Module m;
    size_of(m, 40, 1, 1);
    m.image(0, TexTarget::k2D, TexRet::kUint, true), m.sbuf(0, true);
    const uint32_t idx = global_index(m), a = scaled(m, idx, 16), t = m.temp(2);
    m.emit(Op::kIMul, ir::rdst(t, 3), rep(ir::rsrc(idx), 0), iu(m, 397, 293, 0, 0));
    m.emit(Op::kAnd, ir::rdst(t, 3), ir::rsrc(t), iu(m, 16383, 16383, 0, 0));
    ir::Inst& l = m.emit(Op::kLdImg, ir::rdst(t + 1), ir::rsrc(t));
    l.target = TexTarget::k2D;
    m.emit(Op::kStG, none(), rep(ir::rsrc(a), 0), ir::rsrc(t + 1));
    m.emit(Op::kIAdd, ir::rdst(t, 1), ir::rsrc(t), iu(m, 1));
    ir::Inst& s = m.emit(Op::kStImg, none(), ir::rsrc(t), rep(ir::rsrc(idx), 0));
    s.target = TexTarget::k2D;
    World w;
    w.groups[0] = 5;
    w.sbuf(0, 200 * 16);
    w.image(0, PipeFmt::kR8Uint, abi::PipeTexTarget::k2D, 16384, 16380, 1);
    for (uint32_t k = 0; k < 200; ++k) w.vram[w.st->img[0].tex.mem.vram + uint64_t{k * 293 & 16383} % 16380 * 16384 + (k * 397 & 16383)] = uint8_t(k + 1);
    run("big_image", m, w);
}

// Loops and early returns around memory accesses, arrays in scratch memory, pulled and pushed constants
static void flow() {
    for (uint32_t kind = 0; kind < 4; ++kind) {
        Module m;
        size_of(m, !(kind & 1) ? 60 : gfx6() ? 700 : 900, 1, 1);
        m.sbuf(0, true), m.sbuf(1, false), m.cbuf(0, 20);
        const uint32_t idx = global_index(m), a = scaled(m, idx, 16), li = m.input(Sem::kLocalIndex);
        const uint32_t len = kind & 2 ? 64 : 5, arr = m.temp(len), t = m.temp(5);
        m.array(arr, len);
        for (uint32_t k = 0; k < 9; ++k) m.emit(Op::kMov, ir::rdst(arr + k % len), iu(m, 100 + k % len));
        m.emit(Op::kAnd, ir::rdst(t + 1, 1), rep(ir::isrc(li), 0), iu(m, 7));
        m.emit(Op::kMov, ir::rdst(t, 1), iu(m, 0));
        m.emit(Op::kMov, ir::rdst(t + 2), iu(m, 0));
        m.emit(Op::kLoop);
        m.emit(Op::kUGe, ir::rdst(t + 3, 1), rep(ir::rsrc(t), 0), rep(ir::rsrc(t + 1), 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 3), 0));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kIMul, ir::rdst(t + 3, 1), rep(ir::rsrc(t), 0), iu(m, 28));
        m.emit(Op::kIAdd, ir::rdst(t + 3, 1), rep(ir::rsrc(t + 3), 0), rep(ir::rsrc(a), 0));
        m.emit(Op::kLdG, ir::rdst(t + 4), rep(ir::rsrc(t + 3), 0)).unit = 1;
        m.emit(Op::kIAdd, ir::rdst(t + 2), ir::rsrc(t + 2), ir::rsrc(t + 4));
        ir::Dst d = ir::rdst(arr, 5);
        d.rel = t, d.rel_comp = 0;
        m.emit(Op::kIAdd, d, ir::rsrc(t + 4), ir::csrc(0, 3));
        m.emit(Op::kIAdd, ir::rdst(t, 1), rep(ir::rsrc(t), 0), iu(m, 1));
        m.emit(Op::kEndLoop);
        ir::Src c = ir::csrc(0, 1);
        c.rel = t + 1, c.rel_comp = 0;
        m.emit(Op::kIAdd, ir::rdst(t + 2), ir::rsrc(t + 2), c);
        m.emit(Op::kStG, none(5), rep(ir::rsrc(a), 0), ir::rsrc(t + 2)).unit = 0;
        m.emit(Op::kIEq, ir::rdst(t + 3, 1), rep(ir::rsrc(t + 1), 0), iu(m, 3));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 3), 0));
        m.emit(Op::kRet);
        m.emit(Op::kEndIf);
        ir::Src e = ir::rsrc(arr, ir::swz_rep(2));
        e.rel = t + 1, e.rel_comp = 0;
        m.emit(Op::kStG, none(8), rep(ir::rsrc(a), 0), e).unit = 0;
        ir::Src e1 = ir::rsrc(arr + 1, ir::swz_rep(0));
        m.emit(Op::kStG, none(2), rep(ir::rsrc(a), 0), e1).unit = 0;
        World w;
        w.groups[2] = 2;
        w.sbuf(0, m.local_size[0] * 32), w.sbuf(1, m.local_size[0] * 32), w.cbuf(0, 20);
        char n[48];
        std::snprintf(n, sizeof(n), "flow%u", kind);
        run(n, m, w);
    }
}

// Votes of whole and partial threads, in both branches, in a loop that channels leave one by one, and after some returned
static void votes() {
    const uint32_t sizes[][3] = {{60, 1, 1}, {5, 1, 1}, {5, 5, 3}, {16, 1, 1}, {1, 1, 1}};
    for (uint32_t k = 0; k < 10; ++k) {
        const uint32_t* s = sizes[k / 2], n = s[0] * s[1] * s[2];
        const bool barrier = k & 1;
        Module m;
        size_of(m, s[0], s[1], s[2]);
        m.sbuf(0, true), m.sbuf(1, false);
        const uint32_t idx = global_index(m), at = scaled(m, idx, 4), out = scaled(m, idx, 16), b = m.temp(), r = m.temp(), x = m.temp(), v = m.temp(), i = m.temp();
        const auto bit = [&](uint32_t c) { m.emit(Op::kAnd, ir::rdst(x, 1), rep(ir::rsrc(b), 0), iu(m, 1u << c)); }; // any value but 0 is true
        const auto vote = [&](uint32_t c, uint32_t yes, uint32_t no) { // r.c |= the vote on x ? yes : no
            m.emit(Op::kVoteAny, ir::rdst(v, 1), rep(ir::rsrc(x), 0));
            m.emit(Op::kSel, ir::rdst(v, 1), rep(ir::rsrc(v), 0), iu(m, yes), iu(m, no));
            m.emit(Op::kOr, ir::rdst(r, uint8_t(1u << c)), ir::rsrc(r), rep(ir::rsrc(v), 0));
        };
        m.emit(Op::kLdG, ir::rdst(b, 1), rep(ir::rsrc(at), 0)).unit = 1;
        m.emit(Op::kMov, ir::rdst(r), iu(m, 0));
        bit(0), vote(0, 1, 0);
        m.emit(Op::kIEq, ir::rdst(x, 1), rep(ir::rsrc(x), 0), iu(m, 0)), vote(0, 2, 0);
        m.emit(Op::kMov, ir::rdst(x, 1), iu(m, 1)), vote(0, 4, 0);
        m.emit(Op::kMov, ir::rdst(x, 1), iu(m, 0)), vote(0, 8, 0);
        bit(1), m.emit(Op::kIf, {}, rep(ir::rsrc(x), 0));
        bit(2), vote(1, 1, 2);
        m.emit(Op::kElse);
        vote(1, 16, 0), bit(2), vote(1, 4, 8);
        m.emit(Op::kEndIf);
        m.emit(Op::kUShr, ir::rdst(i, 6), rep(ir::rsrc(b), 0), iu(m, 0, 8, 12, 0));
        m.emit(Op::kAnd, ir::rdst(i, 6), ir::rsrc(i), iu(m, 7));
        m.emit(Op::kLoop);
        m.emit(Op::kIAdd, ir::rdst(r, 4), ir::rsrc(r), iu(m, 1));
        m.emit(Op::kULt, ir::rdst(x, 1), rep(ir::rsrc(i), 1), rep(ir::rsrc(r), 2)), m.emit(Op::kIf, {}, rep(ir::rsrc(x), 0));
        m.emit(Op::kBreak), m.emit(Op::kEndIf);
        m.emit(Op::kUGe, ir::rdst(x, 1), rep(ir::rsrc(r), 2), rep(ir::rsrc(i), 2)), m.emit(Op::kVoteAny, ir::rdst(v, 1), rep(ir::rsrc(x), 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(v), 0)), m.emit(Op::kBreak), m.emit(Op::kEndIf);
        m.emit(Op::kEndLoop);
        if (barrier) m.emit(Op::kBarrier), bit(5), vote(2, 16, 32);
        m.emit(Op::kStG, none(7), rep(ir::rsrc(out), 0), ir::rsrc(r)).unit = 0;
        bit(3), m.emit(Op::kIf, {}, rep(ir::rsrc(x), 0)), m.emit(Op::kRet), m.emit(Op::kEndIf);
        vote(3, 4, 0), bit(4), vote(3, 1, 2);
        m.emit(Op::kStG, none(8), rep(ir::rsrc(out), 0), ir::rsrc(r)).unit = 0;
        World w;
        w.groups[2] = 40;
        w.sbuf(0, n * 40 * 16), w.sbuf(1, n * 40 * 4);
        for (uint32_t e = 0; e < n * 40; ++e) { // few bits are set, so that votes differ between threads
            const uint32_t word = (g_rng.next() & g_rng.next() & g_rng.next() & 0x3f) | (g_rng.next() & 0x7700);
            std::memcpy(w.vram.data() + w.st->sbuf[1].vram + e * 4, &word, 4);
        }
        Opts o;
        o.expect = [n, barrier](std::vector<uint8_t>& mem, const World& at_start, uint32_t width) {
            const uint64_t to = at_start.st->sbuf[0].vram, from = at_start.st->sbuf[1].vram;
            for (uint32_t g = 0; g < 40; ++g)
                for (uint32_t first = 0; first < n; first += width) {
                    const uint32_t count = std::min(width, n - first);
                    std::vector<uint32_t> in(count), z(count);
                    for (uint32_t l = 0; l < count; ++l) in[l] = rd(at_start.vram, from + (g * n + first + l) * 4);
                    const auto any = [&](uint32_t c, uint32_t mask, uint32_t is) { // among the channels whose bits in mask are those of is
                        for (const uint32_t e : in)
                            if ((e & mask) == is && (e >> c & 1)) return true;
                        return false;
                    };
                    bool none_set = false, stop = false;
                    for (const uint32_t e : in) none_set |= !(e & 1);
                    std::vector<bool> left(count);
                    for (uint32_t round = 1; !stop && round < 9; ++round) {
                        for (uint32_t l = 0; l < count; ++l)
                            if (!left[l]) z[l] = round, left[l] = (in[l] >> 8 & 7) < round;
                        for (uint32_t l = 0; l < count; ++l) stop |= !left[l] && round >= (in[l] >> 12 & 7);
                    }
                    for (uint32_t l = 0; l < count; ++l) {
                        const uint32_t own = in[l] & 2;
                        uint32_t v[4] = {any(0, 0, 0) | none_set * 2u | 4u, any(2, 2, own) ? (own ? 1u : 4u) : own ? 2u : 8u, z[l], any(4, 8, 0) ? 1u : 2u};
                        if (barrier) v[2] |= any(5, 0, 0) ? 16 : 32;
                        std::memcpy(mem.data() + to + (g * n + first + l) * 16, v, in[l] & 8 ? 12 : 16);
                    }
                }
        };
        char name[48];
        std::snprintf(name, sizeof(name), "vote_%u%s", n, barrier ? "_barrier" : "");
        run(name, m, w, o);
    }
}

// Many values live over a barrier: 16 channels have to spill in workgroups that need them
static void pressure() {
    for (const uint32_t live : {10u, 30u, 60u}) {
        Module m;
        size_of(m, gfx6() ? 760 : 1000, 1, 1);
        m.sbuf(0, true), m.sbuf(1, false);
        const uint32_t idx = global_index(m), a = scaled(m, idx, 16), t = m.temp(live), s = m.temp();
        for (uint32_t k = 0; k < live; ++k) {
            m.emit(Op::kLdG, ir::rdst(t + k), rep(ir::rsrc(a), 0)).unit = 1;
            m.emit(Op::kIMul, ir::rdst(t + k), ir::rsrc(t + k), iu(m, 2 * k + 1, 70001 * k + 3, k, 5));
        }
        m.emit(Op::kBarrier);
        m.emit(Op::kMov, ir::rdst(s), iu(m, 0));
        for (uint32_t k = 0; k < live; ++k) m.emit(Op::kXor, ir::rdst(s), ir::rsrc(s), ir::rsrc(t + (k * 7) % live));
        m.emit(Op::kStG, none(), rep(ir::rsrc(a), 0), ir::rsrc(s)).unit = 0;
        World w;
        w.sbuf(0, 16000), w.sbuf(1, 16000);
        char n[48];
        std::snprintf(n, sizeof(n), "pressure%u", live);
        run(n, m, w);
    }
}

// Random sequences of buffer, shared memory and image accesses whose order matters
static void random_memory(uint32_t count) {
    for (uint32_t c = 0; c < count; ++c) {
        Module m;
        const uint32_t sz = 1 + g_rng.below(70);
        size_of(m, sz, 1 + g_rng.below(2), 1);
        const uint32_t n = sz * m.local_size[1];
        m.sbuf(0, true), m.sbuf(1, true);
        m.image(0, TexTarget::kBuffer, TexRet::kUint, true);
        m.shared_bytes = n * 32;
        const uint32_t li = m.input(Sem::kLocalIndex), a = m.temp(), t = m.temp(6), at = m.temp();
        m.emit(Op::kIMul, ir::rdst(a), rep(ir::isrc(li), 0), iu(m, 32, 32, 2, 0)); // every invocation has its own 32 bytes
        for (uint32_t k = 0; k < 6; ++k) m.emit(Op::kIMul, ir::rdst(t + k), rep(ir::rsrc(a), 2), iu(m, g_rng.next() & 0xffff, g_rng.next(), 77, k));
        uint32_t depth = 0;
        for (uint32_t k = 0; k < 40; ++k) {
            const uint32_t x = g_rng.below(6), y = g_rng.below(6), off = 4 * g_rng.below(5);
            const uint8_t mask = uint8_t(1 + g_rng.below(15));
            const bool sh = g_rng.next() & 1;
            m.emit(Op::kIAdd, ir::rdst(at), ir::rsrc(a), iu(m, off, off, off / 16, 0));
            const ir::Src ad = rep(ir::rsrc(at), 0);
            uint32_t what = g_rng.below(9);
            switch (what) {
            case 0: case 1: m.emit(sh ? Op::kLdS : Op::kLdG, ir::rdst(t + x, mask), ad).unit = sh ? 0 : uint8_t(g_rng.below(2)); break;
            case 2: case 3: m.emit(sh ? Op::kStS : Op::kStG, none(mask), ad, ir::rsrc(t + x)).unit = sh ? 0 : uint8_t(g_rng.below(2)); break;
            case 4: m.emit(sh ? Op::kAtomS : Op::kAtomG, ir::rdst(t + x, 1), ad, rep(ir::rsrc(t + y), 1), rep(ir::rsrc(t + y), 2)).atom = AtomOp(g_rng.below(10)); break;
            case 5: {
                ir::Inst& i = m.emit(Op::kLdImg, ir::rdst(t + x, mask), rep(ir::rsrc(at), 2));
                i.target = TexTarget::kBuffer;
                break;
            }
            case 6: {
                ir::Inst& i = m.emit(Op::kStImg, none(), rep(ir::rsrc(at), 2), ir::rsrc(t + x));
                i.target = TexTarget::kBuffer;
                break;
            }
            case 7: m.emit(Op::kIAdd, ir::rdst(t + x, mask), ir::rsrc(t + y), ir::rsrc(t + (x + 1) % 6)); break;
            default:
                if (depth) {
                    m.emit(Op::kEndIf), --depth;
                } else {
                    m.emit(Op::kAnd, ir::rdst(at), rep(ir::rsrc(t + y), 1), iu(m, 4));
                    m.emit(Op::kIf, {}, rep(ir::rsrc(at), 0)), ++depth;
                }
            }
            if (!depth && !g_rng.below(8)) m.emit(g_rng.next() & 1 ? Op::kBarrier : Op::kMemBar);
        }
        while (depth--) m.emit(Op::kEndIf);
        for (uint32_t k = 0; k < 6; ++k) {
            m.emit(Op::kIMul, ir::rdst(at), rep(ir::isrc(li), 0), iu(m, 96));
            m.emit(Op::kIAdd, ir::rdst(at), ir::rsrc(at), iu(m, n * 32 + k * 16));
            m.emit(Op::kStG, none(), rep(ir::rsrc(at), 0), ir::rsrc(t + k)).unit = 0;
        }
        World w;
        w.sbuf(0, n * 128), w.sbuf(1, n * 32);
        w.image(0, g_rng.next() & 1 ? PipeFmt::kR32G32B32A32Uint : PipeFmt::kR10G10B10A2Uint, abi::PipeTexTarget::kBuffer, n * 2, 1, 1);
        char nm[48];
        std::snprintf(nm, sizeof(nm), "random%u", c);
        if (!run(nm, m, w)) return;
    }
}

// The limit of the device decides about the width and whether a workgroup is possible at all
static void thread_limit() {
    static constexpr struct { uint32_t items, threads, simd; } kTry[] = {{192, 24, 8}, {193, 24, 16}, {384, 24, 16}, {385, 24, 0}, {480, 60, 8}, {481, 60, 16}, {960, 60, 16}, {961, 60, 0},
                                                                         {1024, 24, 0}, {1024, 60, 0}};
    for (const auto& t0 : kTry) {
        auto t = t0;
        if (!t.simd && gfx6()) t.simd = 16; // sets of 16 invocations one after the other
        const uint32_t sets = t.simd ? (t.items + 16 * t.threads - 1) / (16 * t.threads) : 0;
        Module m;
        size_of(m, t.items, 1, 1), m.sbuf(0, true);
        m.emit(Op::kStG, none(1), iu(m, 0), iu(m, 1));
        eu::CgOptions o;
        eu::Program p;
        o.gen = g_gen, o.cs_threads = t.threads, o.simd16 = t.simd != 8;
        const char* err = nullptr;
        const bool ok = eu::compile(m, o, p, &err);
        CHECK(ok == (t.simd != 0) && (!ok || (p.simd == t.simd && p.sets == (t.simd == 8 ? 1 : sets))), "%u items on %u threads: simd%u sets %u", t.items, t.threads,
              ok ? p.simd : 0, ok ? p.sets : 0);
        o.simd16 = false;
        if (t.items > 8 * t.threads) CHECK(eu::compile(m, o, p, &err) == ok && (!ok || (p.simd == 16 && p.sets == sets)), "%u items on %u threads, 8 channels preferred", t.items, t.threads);
    }
}

// A load right behind a store or atomic whose value takes long, at the same address: the load must not go first. Constant
// addresses of shared memory matter most, the others have the flag of their range check to keep the order.
static void access_order() {
    for (uint32_t kind = 0; kind < 6; ++kind) { // bit 0 atomic; buffers, shared memory, the same at a constant address
        Module m;
        size_of(m, 24, 1, 1), m.sbuf(0, true), m.sbuf(1, true), m.shared_bytes = 96;
        const uint32_t li = m.input(Sem::kLocalIndex), a = m.temp(), v = m.temp(), r = m.temp();
        const bool sh = kind > 1, fixed = kind > 3;
        const ir::Src at = fixed ? iu(m, 8) : rep(ir::rsrc(a), 0);
        m.emit(Op::kIMul, ir::rdst(a), rep(ir::isrc(li), 0), iu(m, 4));
        m.emit(Op::kIAdd, ir::rdst(v), fixed ? iu(m, 5) : rep(ir::rsrc(a), 0), rep(ir::isrc(m.input(Sem::kGroupId)), 0));
        for (uint32_t k = 0; k < 6; ++k) m.emit(Op::kIMul, ir::rdst(v), ir::rsrc(v), ir::rsrc(v)), m.emit(Op::kIAdd, ir::rdst(v), ir::rsrc(v), iu(m, 12347 + k));
        if (kind & 1) m.emit(sh ? Op::kAtomS : Op::kAtomG, ir::rdst(r, 1), at, ir::rsrc(v), ir::rsrc(v)).atom = AtomOp::kUMax;
        else m.emit(sh ? Op::kStS : Op::kStG, none(1), at, ir::rsrc(v));
        m.emit(sh ? Op::kLdS : Op::kLdG, ir::rdst(r, 1), at);
        m.emit(Op::kStG, none(1), rep(ir::rsrc(a), 0), ir::rsrc(r)).unit = 1;
        World w;
        w.sbuf(0, 96), w.sbuf(1, 96);
        char n[48];
        std::snprintf(n, sizeof(n), "order%u", kind);
        run(n, m, w);
    }
}

// The compute shaders of vksuite with random resources
static void spirv_files(int argc, char** argv) {
    for (int k = 1; k < argc; ++k) {
        std::ifstream f(argv[k], std::ios::binary);
        std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
        std::vector<uint32_t> words(b.size() / 4);
        std::memcpy(words.data(), b.data(), words.size() * 4);
        Module m;
        ir::SpirvOptions o;
        o.stage = ir::Stage::kCompute;
        ir::SpirvReflection r;
        ir::SpirvError e;
        uint32_t size[3] = {7, 5, 3};
        if (const char* v = getenv("CS_SIZE")) std::sscanf(v, "%u,%u,%u", size, size + 1, size + 2);
        const ir::SpecEntry spec[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
        o.spec = spec, o.spec_count = 3, o.spec_data = size, o.spec_size = sizeof(size);
        CHECK(ir::spirv_to_ir(words.data(), words.size(), o, m, &r, &e), "%s: %s", argv[k], e.msg);
        if (m.code.empty()) continue;
        if (!m.samplers.empty()) {
            eu::Program p;
            const char* err = nullptr;
            eu::CgOptions cg;
            cg.gen = g_gen;
            if (gfx6() && std::strstr(argv[k], "gather")) continue; // which the driver lowers first
            CHECK(eu::compile(m, cg, p, &err), "%s: %s", argv[k], err);
            validate(argv[k], p);
            continue;
        }
        World w;
        for (const ir::StorageBuf& s : m.sbufs) w.sbuf(s.binding, 4096);
        for (const ir::ConstBuf& c : m.cbufs) w.cbuf(c.binding, c.vec4s);
        for (const ir::Image& i : m.images) {
            const bool layers = i.target == TexTarget::k2DArray;
            w.image(i.unit, i.ret == TexRet::kFloat ? PipeFmt::kR16G16B16A16Float : PipeFmt::kR32Uint,
                    i.target == TexTarget::kBuffer ? abi::PipeTexTarget::kBuffer : layers ? abi::PipeTexTarget::k2DArray : abi::PipeTexTarget::k2D, 16, 16, layers ? 3 : 1);
        }
        for (uint32_t d = 0; d < 3; ++d) w.groups[d] = 1 + d % 2;
        if (m.local_size[0] == size[0]) w.sbuf(0, size[0] * size[1] * size[2] * 2 * 4);
        run(argv[k], m, w);
    }
}

#ifndef NO_FP64
#include "dblgen.inc"

// Doubles from a buffer through random operations, and through shared memory to another invocation
static void doubles(uint32_t count) {
    const uint32_t sizes[] = {8, 16, 40, 128};
    const uint32_t before = g_programs, spilled = g_spilled;
    for (uint32_t i = 0; i < count; ++i)
        for (const bool all : {false, true}) {
            Module m;
            const uint32_t n = sizes[i % 4];
            size_of(m, n, 1, 1);
            m.sbuf(0, false), m.sbuf(1, true);
            m.shared_bytes = n * 16;
            const uint32_t idx = global_index(m), li = m.input(Sem::kLocalIndex), at = scaled(m, idx, 16), v = m.temp(), q = m.temp(3);
            m.emit(Op::kLdG, ir::rdst(v), rep(ir::rsrc(at), 0)).unit = 0;
            RandDbl g{m, {0x1234567ull + i * 0x9e3779b97f4a7c15ull}, ir::rsrc(v), ir::rsrc(v, ir::swz(3, 2, 1, 0)), all};
            const uint32_t s = g.build(all ? 12 : 16);
            m.emit(Op::kIMul, ir::rdst(q, 1), rep(ir::isrc(li), 0), iu(m, 16));
            m.emit(Op::kStS, none(), rep(ir::rsrc(q), 0), ir::rsrc(s));
            m.emit(Op::kBarrier);
            m.emit(Op::kIAdd, ir::rdst(q, 1), rep(ir::isrc(li), 0), iu(m, n / 2 + 1));
            m.emit(Op::kUMod, ir::rdst(q, 1), rep(ir::rsrc(q), 0), iu(m, n));
            m.emit(Op::kIMul, ir::rdst(q, 1), rep(ir::rsrc(q), 0), iu(m, 16));
            m.emit(Op::kLdS, ir::rdst(q + 1), rep(ir::rsrc(q), 0));
            m.emit(Op::kDMad, ir::rdst(q + 2, 3), ir::rsrc(q + 1, ir::swz(0, 1, 0, 0)), immd(m, 0.5, -3), ir::rsrc(s, ir::swz(1, 0, 0, 0)));
            m.emit(Op::kDEq, ir::rdst(q + 1, 3), ir::rsrc(q + 2, ir::swz(0, 1, 0, 0)), ir::rsrc(q + 2, ir::swz(0, 1, 0, 0)));
            m.emit(Op::kAnd, ir::rdst(q + 2), ir::rsrc(q + 2), ir::rsrc(q + 1, ir::swz(0, 0, 1, 1))); // NaN have no defined words
            m.emit(Op::kStG, none(), rep(ir::rsrc(at), 0), ir::rsrc(q + 2)).unit = 1;
            World w;
            w.groups[0] = 2;
            w.sbuf(0, n * 32), w.sbuf(1, n * 32), w.cbuf(5, 4);
            for (uint32_t k = 0; k < n * 8; ++k) {
                const float f = float(int(g_rng.below(8001)) - 4000) / 1000;
                std::memcpy(w.vram.data() + w.st->sbuf[0].vram + k * 4, &f, 4);
            }
            const double k[8] = {1.0 / 3, -2.5, 1e-3, 1234.5678, -0.0, 7, -1e20, 0.1};
            std::memcpy(w.vram.data() + w.st->cb[2][5].mem.vram, k, 64);
            char nm[48];
            std::snprintf(nm, sizeof(nm), "dbl%u_%u%s", i, n, all ? "_all" : "");
            const uint32_t b = g_barriers;
            run(nm, lowered(m), w);
            CHECK(n <= 16 || g_barriers > b, "%s: no barrier ran", nm);
        }
    std::printf("doubles: %u programs, %u spilled\n", g_programs - before, g_spilled - spilled);
}

#else
static void doubles(uint32_t) {}
#endif

int main(int argc, char** argv) {
    if (argc > 1 && std::atoi(argv[1])) g_gen = eu::gen_for(uint16_t(std::atoi(argv[1]))), --argc, ++argv;
    if (!validator_init()) return std::printf("validator init failed\n"), 1;
    scratch_setup(&g_scratch, 1), scratch_model();
    ids(), buffers(), atomics(), shared_barrier();
    images(), texel_packing(), image_atomics();
    flow(), votes(), pressure();
    random_memory(150);
    if (raw()) only_images();
    if (hsw()) doubles(std::getenv("XE_CG_FP64") ? uint32_t(std::atoi(std::getenv("XE_CG_FP64"))) : 40);
    big_image();
    only_shared();
    spirv_files(argc, argv);
    access_order();
    thread_limit();
    if (raw()) std::printf("%u programs with images in tiles\n", g_tiled);
    CHECK(g_tiled || !raw(), "no tiles");
    scratch_end();
    std::printf("%u programs, %u picked as simd16, %u spilled, %u threads, %u barriers, %u atomic messages\n", g_programs, g_simd16, g_spilled, g_threads, g_barriers, g_atomics);
    CHECK(g_simd16 && g_spilled && g_barriers && g_atomics, "paths not exercised");
    std::printf("intel-xe compute test: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
