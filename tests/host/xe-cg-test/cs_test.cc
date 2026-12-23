// intel-xe compute shaders: workgroups of simulated EU threads against the software pipeline
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/spirv.h"
#include "core/util/sw_fmt.h"
#include "core/util/sw_pipe.h"
#include "drivers/intel-common/render.h"
#include "drivers/intel-xe/eu/cg_int.h"
#include "eusim.h"
#include "hazard.h"
#include "texel.h"
#include "mesa/brwcheck.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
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
static uint32_t g_programs, g_simd16, g_spilled, g_threads, g_barriers, g_atomics;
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

struct World {
    std::vector<uint8_t> vram;
    std::unique_ptr<pipe::State> st = std::make_unique<pipe::State>();
    uint32_t groups[3] = {1, 1, 1};
    uint64_t add(uint64_t bytes, bool fill = true) {
        const uint64_t at = (vram.size() + 255) & ~255ull;
        vram.resize(at + bytes);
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
};

static bool validate(const char* name, const eu::Program& p) {
    std::vector<char> err(1 << 16);
    const bool ok = brwcheck_validate(p.code.data(), p.code.size() * 4, err.data(), err.size()) == 1;
    CHECK(ok, "%s: Mesa validation: %s", name, err.data());
    const char* dump = getenv("XE_CG_DUMP");
    if (!ok || (dump && !std::strcmp(dump, name))) {
        std::vector<char> txt(1 << 22);
        brwcheck_disasm(p.code.data(), p.code.size() * 4, txt.data(), txt.size());
        std::printf("--- %s simd%u\n%s", name, p.simd, txt.data());
    }
    return ok;
}

static uint32_t rd(const std::vector<uint8_t>& v, uint64_t at) {
    uint32_t x = 0;
    if (at + 4 <= v.size()) std::memcpy(&x, v.data() + at, 4);
    return x;
}

static fb::xe::Device g_dev;

// One program on the simulator, changing vram
static bool simulate(const char* name, const Module& m, const World& w, std::vector<uint8_t>& vram, const eu::Program& p,
                     const std::vector<eu::Inst>& code, const std::vector<eu::ImageAccess>& access) {
    const pipe::State& st = *w.st;
    const uint32_t n = m.local_size[0] * m.local_size[1] * m.local_size[2], threads = (n + p.simd - 1) / p.simd;
    CHECK(threads <= eu::kMaxCsThreads && p.many_threads == (threads > 1), "%s: %u threads", name, threads);
    eusim::Compute cs;
    for (uint32_t b = 0; b < 32; ++b)
        if (st.sbuf[b].size) cs.raw[b] = {vram.data() + st.sbuf[b].vram, st.sbuf[b].size & ~3ull};
    uint32_t dims[33][4] = {{w.groups[0], w.groups[1], w.groups[2], 0}};
    for (const ir::Image& i : m.images) {
        const pipe::Image& im = st.img[i.unit];
        fb::xe::ImageLevel l;
        if (!fb::xe::image_level(g_dev, im, l)) continue;
        const eu::ImageAccess& a = access[i.unit];
        const uint32_t d[4] = {l.width, l.height, l.depth, a.tiled ? 0 : l.row};
        std::memcpy(dims[1 + i.unit], d, 16);
        const PipeFmt f = a.pack == eu::ImageAccess::Pack::kNative ? im.tex.fmt : pipe::fmt_info(im.tex.fmt).bytes == 2 ? PipeFmt::kR16Uint : PipeFmt::kR32Uint;
        const Conv c = conv(f);
        for (uint32_t s = 0; s < a.surfaces; ++s) {
            eusim::Compute::Typed& t = cs.typed[a.bti + s];
            const uint64_t first = uint64_t{s} << eu::kImageTexelBits;
            t.p = vram.data() + im.tex.mem.vram + l.offset + first * c.bytes;
            t.texels = std::min<uint64_t>(l.texels - first, 1ull << eu::kImageTexelBits);
            if (a.tiled) t.coords = i.target == TexTarget::k2D ? 2 : 3, t.w = l.width, t.h = l.height, t.d = l.depth, t.row = l.row, t.texels = l.texels;
            t.bytes = c.bytes, t.channels = a.pack == eu::ImageAccess::Pack::kNative ? a.channels : 1, t.load = c.load, t.store = c.store;
        }
    }
    std::vector<std::vector<uint8_t>> cb(16);
    for (const ir::ConstBuf& c : m.cbufs) {
        const pipe::CBuf& b = st.cb[2][c.binding];
        cb[c.binding].assign(vram.begin() + long(b.mem.vram), vram.begin() + long(b.mem.vram + b.bytes));
        cb[c.binding].resize(c.vec4s * 16);
    }
    cs.slm.resize(m.shared_bytes);
    std::vector<std::unique_ptr<eusim::Machine>> th(threads);
    for (uint32_t g2 = 0; g2 < w.groups[2]; ++g2)
        for (uint32_t g1 = 0; g1 < w.groups[1]; ++g1)
            for (uint32_t g0 = 0; g0 < w.groups[0]; ++g0) {
                for (uint8_t& b : cs.slm) b = 0;
                for (uint32_t t = 0; t < threads; ++t) {
                    th[t] = std::make_unique<eusim::Machine>();
                    eusim::Machine& x = *th[t];
                    for (uint8_t& b : x.g) b = uint8_t(g_rng.next()); // registers start with whatever was there
                    for (uint16_t& f : x.flag) f = uint16_t(g_rng.next());
                    x.cs = &cs, x.simd = p.simd, x.rot = g_rng.next();
                    const uint32_t left = n - t * p.simd;
                    x.dispatch = left >= p.simd ? (1u << p.simd) - 1 : (1u << left) - 1;
                    x.set(0, 0, 0), x.set(0, 7, g2), x.set(0, 1, g0), x.set(0, 6, g1);
                    x.set(0, 3, 0xabcd0005u), x.set(0, 5, eusim::Machine::kScratchAt | 0x2au);
                    x.scratch.assign(p.scratch, 0xcc);
                    CHECK(p.grf_start == 1 && p.push.size() == 2 * p.push_regs, "%s: payload", name);
                    for (size_t k = 0; k < p.push.size(); ++k)
                        for (uint32_t c = 0; c < 4; ++c) {
                            const eu::PushRef& r = p.push[k];
                            x.wr32(uint32_t(1 + k / 2) * 32 + uint32_t(k % 2) * 16 + c * 4,
                                   r.binding == eu::kDriverCb ? dims[r.vec4][c] : rd(cb[r.binding], r.vec4 * 16 + c * 4));
                        }
                    for (size_t k = 0; k < p.pull.size(); ++k) x.buf[k] = cb[p.pull[k]];
                    uint32_t at = 1 + p.push_regs;
                    for (uint32_t d = 0; d < 3; ++d) {
                        if (!(p.local_ids >> d & 1)) continue;
                        for (uint32_t l = 0; l < p.simd; ++l) {
                            const uint32_t i = t * p.simd + l, *s = m.local_size;
                            const uint16_t id = uint16_t(d == 0 ? i % s[0] : d == 1 ? i / s[0] % s[1] : i / (s[0] * s[1]));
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
                            CHECK(x->fences[0] + x->fences[1] >= x->barriers || (!m.shared_bytes && m.sbufs.empty() && m.images.empty()), "%s: barrier without fence", name);
                }
            }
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
        uint32_t x = 0, y = 0;
        std::memcpy(&x, a.data() + texel, c.bytes), std::memcpy(&y, b.data() + texel, c.bytes);
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t max = (1u << l.bits[k]) - 1;
            if (std::abs(int(x >> l.off[k] & max) - int(y >> l.off[k] & max)) > 1) return false;
        }
        return true;
    }
    return false;
}

static bool run_layout(const char* name, const Module& m, World& w, const Opts& o, bool tiled) {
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

    std::vector<eu::ImageAccess> access(32);
    uint32_t bti = eu::kBtImage;
    for (const ir::Image& i : m.images) {
        fb::xe::ImageLevel l;
        uint32_t surf = 0;
        const pipe::Image& im = w.st->img[i.unit];
        if (!im.bound()) continue;
        CHECK(fb::xe::fmt_image(im.tex.fmt, false, access[i.unit], surf) && fb::xe::image_level(g_dev, im, l), "%s: image %u", name, i.unit);
        access[i.unit].bti = uint8_t(bti), access[i.unit].surfaces = uint8_t((l.texels + (1ull << eu::kImageTexelBits) - 1) >> eu::kImageTexelBits);
        if (tiled && !ir::is_1d(i.target) && i.target != TexTarget::k1DArray) access[i.unit].tiled = true, access[i.unit].surfaces = 1;
        bti += access[i.unit].surfaces;
    }
    const uint32_t n = m.local_size[0] * m.local_size[1] * m.local_size[2];
    bool ok = true;
    struct Mode {
        uint32_t simd, grfs;
        bool opt;
    };
    const Mode modes[] = {{0, 0, true}, {8, 0, true}, {16, 0, true}, {8, 0, false}, {16, 0, false}, {8, 12, true}, {16, 24, true}, {8, 6, true}, {16, 12, true}};
    for (const Mode& md : modes) {
        if (md.simd && (n > md.simd * eu::kMaxCsThreads)) continue;
        eu::CgOptions cg;
        cg.images = access.data(), cg.optimize = md.opt, cg.max_grfs = md.grfs;
        eu::Program p;
        gpu::Vec<eu::Inst> list;
        err = nullptr;
        uint32_t simd = md.simd;
        if (!simd) { // the width the driver gets
            if (!eu::compile(m, cg, p, &err)) simd = 8;
            else simd = p.simd, g_simd16 += simd == 16;
        }
        if (!err) err = eu::cg::compile_width(m, cg, simd, p, &list);
        if (o.fails) {
            CHECK(err, "%s: compiled", name);
            return false;
        }
        CHECK(!err, "%s simd%u grfs %u: compile: %s", name, simd, md.grfs, err);
        if (err) return false;
        ++g_programs, g_spilled += p.spilled != 0;
        ok &= validate(name, p);
        bool loops = false;
        for (const eu::Inst& i : list) loops |= i.op == eu::Op::kWhile;
        std::string why;
        if (!loops) CHECK(hazard_check(list, why), "%s: SWSB hazard: %s", name, why.c_str());
        std::vector<uint8_t> got = w.vram;
        if (!simulate(name, m, w, got, p, std::vector<eu::Inst>(list.begin(), list.end()), access)) return false;
        for (size_t k = 0; k < got.size(); ++k)
            if (got[k] != want[k] && !(o.slack && near(m, w, got, want, k)) &&
                !(o.slack && k < w.st->img[m.images[0].unit].tex.mem.vram && std::abs(int(rd(want, k & ~size_t{3})) - int(rd(got, k & ~size_t{3}))) <= int(o.ulps))) {
                const size_t a = k & ~size_t{3};
                CHECK(false, "%s simd%u grfs %u opt %d: byte %zu: want %08x got %08x", name, simd, md.grfs, md.opt, k, rd(want, a), rd(got, a));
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

// Images of two dimensions or more also as tiled surfaces
static bool run(const char* name, const Module& m, World& w, const Opts& o = {}) {
    bool surfaces = false;
    for (const ir::Image& i : m.images) surfaces |= !ir::is_1d(i.target) && i.target != TexTarget::k1DArray && w.st->img[i.unit].bound();
    return run_layout(name, m, w, o, false) && (!surfaces || run_layout(name, m, w, o, true));
}

// --- programs ---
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
        CHECK(n <= 8 || g_barriers > before, "%s: no barrier ran", nm);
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
        if (!fb::xe::fmt_image(f, false, ia, surf)) {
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
            op.slack = ia.pack == eu::ImageAccess::Pack::kUnorm ? 255 : 0;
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
                            PipeFmt::kR8G8B8A8Srgb, PipeFmt::kB8G8R8A8Srgb, PipeFmt::kR11G11B10Float, PipeFmt::kR10G10B10A2Uint};
    for (const PipeFmt f : fmts) {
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
                if (f == PipeFmt::kR11G11B10Float) v = (g_rng.next() & 0x7fffffu) | (100u + g_rng.below(45)) << 23 | (g_rng.below(16) ? 0 : 1u << 31);
                else v = eusim::U(float(int(g_rng.below(1 << 20)) - 4096) / float((1 << 20) - 8192));
            }
            std::memcpy(w.vram.data() + w.st->sbuf[0].vram + 4 * k, &v, 4);
        }
        w.image(0, f, abi::PipeTexTarget::kBuffer, count - 3, 1, 1);
        w.image(1, f, abi::PipeTexTarget::kBuffer, count, 1, 1);
        Opts o;
        o.slack = ret == TexRet::kFloat && f != PipeFmt::kR11G11B10Float ? 1 : 0;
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
        size_of(m, kind & 1 ? 900 : 60, 1, 1);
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

// Many values live over a barrier: 16 channels have to spill in workgroups that need them
static void pressure() {
    for (const uint32_t live : {10u, 30u, 60u}) {
        Module m;
        size_of(m, 1000, 1, 1);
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
        m.sbuf(0, true), m.sbuf(1, true), m.image(0, TexTarget::kBuffer, TexRet::kUint, true);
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
            switch (g_rng.below(9)) {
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
        const uint32_t size[3] = {7, 5, 3};
        const ir::SpecEntry spec[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
        o.spec = spec, o.spec_count = 3, o.spec_data = size, o.spec_size = sizeof(size);
        CHECK(ir::spirv_to_ir(words.data(), words.size(), o, m, &r, &e), "%s: %s", argv[k], e.msg);
        if (m.code.empty()) continue;
        if (!m.samplers.empty()) {
            eu::Program p;
            const char* err = nullptr;
            CHECK(eu::compile(m, eu::CgOptions{}, p, &err), "%s: %s", argv[k], err);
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
        if (m.local_size[0] == 7) w.sbuf(0, 105 * 2 * 4);
        run(argv[k], m, w);
    }
}

int main(int argc, char** argv) {
    if (brwcheck_init(0x4905)) return std::printf("brwcheck_init failed\n"), 1;
    ids(), buffers(), atomics(), shared_barrier(), images(), texel_packing(), image_atomics(), flow(), pressure();
    random_memory(150);
    big_image();
    spirv_files(argc, argv);
    std::printf("%u programs, %u picked as simd16, %u spilled, %u threads, %u barriers, %u atomic messages\n", g_programs, g_simd16, g_spilled, g_threads, g_barriers, g_atomics);
    CHECK(g_simd16 && g_spilled && g_barriers && g_atomics, "paths not exercised");
    std::printf("intel-xe compute test: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
