// What only the SGX540 does: the order of its bring-up and kicks, copies by transfer renders, and the CPU's view of what
// it rendered on a machine whose caches do not see it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "scenes.h"

namespace rig {
namespace {

constexpr uint32_t kRev = 0x00010300;
const char* kVs = "void main() { gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; gl_FrontColor = gl_Color; }";
const char* kFs = "void main() { gl_FragColor = gl_Color; }";

struct Write { uint32_t off, val; };
std::vector<Write> writes(const std::vector<std::string>& trace, size_t from = 0) {
    std::vector<Write> w;
    for (size_t i = from; i < trace.size(); ++i) {
        Write x;
        if (std::sscanf(trace[i].c_str(), "W %x %x", &x.off, &x.val) == 2) w.push_back(x);
    }
    return w;
}

void expect(const char* what, const std::vector<Write>& got, size_t at, const std::vector<Write>& want) {
    for (size_t i = 0; i < want.size(); ++i) {
        const Write g = at + i < got.size() ? got[at + i] : Write{~0u, ~0u};
        check(g.off == want[i].off && g.val == want[i].val, "%s, write %zu: %04x %08x, not %04x %08x", what, i, g.off, g.val, want[i].off, want[i].val);
    }
}

// The writes that end in a kick
void expect_kick(const char* what, const std::vector<Write>& got, uint32_t kick, const std::vector<Write>& want) {
    for (size_t i = got.size(); i-- > 0;)
        if (got[i].off == kick) return expect(what, got, i + 1 >= want.size() ? i + 1 - want.size() : 0, want);
    check(false, "%s: no kick", what);
}

void order() {
    model::Sgx m(540, kRev);
    pvr::sgx::Device dev;
    check(dev.init(ops_for(m)), "init");
    check(!dev.twod_ready() && dev.core_rev() == kRev && !std::strcmp(dev.core_name(), "SGX540"), "core %s", dev.core_name());
    const auto w = writes(m.trace);
    const uint32_t pd = m.reg(0xc84);
    check(pd >= 0x30000000u, "page directory at %08x, not in high RAM", pd);
    std::vector<Write> cold = {{0x000, 0x00055555}, {0x004, 0x00155555}};
    for (uint32_t i = 0; i < 16; ++i) cold.push_back({0xa0c + i * 4, 1u << 24});
    for (const Write& x : std::vector<Write>{{0x080, 0x3ffff}, {0xc84, pd}, {0x080, 0x3fffe}, {0xab8, 0}, {0xcac, 0x0c000000}, {0x080, 0}}) cold.push_back(x);
    expect("cold init", w, 0, cold);
    // kick-ta.md, init.md: the order of SGXInitialise
    const std::vector<Write> init = {{0x01c, 0}, {0x13c, 0}, {0xa7c, 0}, {0xa80, 0}, {0xa74, 0x09a08200}, {0x4e8, 0x100}, {0xa78, 0}, {0xabc, 0x40},
                                     {0x804, 0xffff}, {0xa00, 0x7c000}, {0xb30, 0x100}, {0x630, 0}, {0xa58, 0}};
    size_t at = 0, slc = 0;
    while (at < w.size() && w[at].off != 0x01c) ++at;
    while (slc < w.size() && w[slc].off != 0xd00) ++slc;
    check(slc < at && w[slc].val == 0x8100, "SLC control after the reset and before the blocks' set-up");
    expect("block init", w, at, init);
    for (const Write& x : w) check(x.off < 0x4000, "register %x", x.off);
    dev.stop();
    for (const auto& e : m.errors) check(false, "order: %s", e.c_str());

    pvr::sgx::Device wrong;
    auto ops = ops_for(m);
    ops.core = &pvr::sgx::kSgx535;
    ops.mmio_size = 0x10000;
    check(!wrong.init(ops), "an SGX540 taken for an SGX535");
}

void kicks() {
    Rig r(540, kRev);
    Image im(r.w, r.h);
    auto st = r.state(im);
    const size_t from = r.m.trace.size(), loads = r.m.dpm_loads.size();
    r.clear(st, abi::kPipeClearColor, 0xff112233u);
    r.draw(st, program(kVs, kFs), quad(-1, -1, 0, 0, 0, 0xff0000ffu));
    check(r.fb->pipe_resolve_host(r.fb.get(), im.s.mem.vram, im.s.mem.size), "resolve");
    const auto w = writes(r.m.trace, from);
    // KickTA and KickRender of kick-ta.md and kick-3d.md
    const std::vector<Write> flush = {{0xd20, 1}, {0xd18, 1}, {0xad4, 1}, {0x140, 4}, {0xae0, 1}, {0x140, 1}, {0x804, 0x1000ffff}, {0x134, 1u << 26}};
    std::vector<Write> ta = {{0xc90, 0x0c000000}, {0xad0, 1}, {0x140, 2}}, ras = flush;
    ta.insert(ta.end(), flush.begin(), flush.end());
    ta.push_back({0xa08, 1}), ta.push_back({0x200, 1});
    ras.push_back({0x43c, 1}), ras.push_back({0xa08, 1}), ras.push_back({0x428, 1});
    expect_kick("TA kick", w, 0x200, ta);
    expect_kick("render kick", w, 0x428, ras);
    size_t k = 0;
    while (k < w.size() && w[k].off != 0x428) ++k;
    const std::vector<Write> done = {{0x134, 1u << 18}, {0x134, 1}, {0x6a4, 1}, {0x134, 1}, {0x080, 0x20}, {0x080, 0}};
    std::vector<Write> after;
    for (size_t i = k + 1; i < w.size() && after.size() < done.size(); ++i) after.push_back(w[i]);
    expect("render done", after, 0, done);
    check(r.m.dpm_loads.size() == loads + 1 && r.m.dpm_loads.back() == 4096, "%zu free lists, the last of %u pages", r.m.dpm_loads.size() - loads, r.m.dpm_loads.back());
    r.finish("kicks");
}

// The back buffer is display memory: the CPU's view of it is stale once it has read it
void in_place() {
    Rig r(540, kRev);
    Image im(r.w, r.h);
    const auto* px = r.fb->pixels + r.w * r.h;
    im.s.mem = {reinterpret_cast<uintptr_t>(px), uint64_t{r.w} * r.h * 4};
    for (uint32_t i = 1; i < 4; ++i) {
        auto st = r.state(im);
        r.clear(st, abi::kPipeClearColor, 0xff000000u + i);
        r.draw(st, program(kVs, kFs), quad(-1, -1, 0, 0, 0, 0xff0000ffu));
        check(r.fb->pipe_resolve_host(r.fb.get(), im.s.mem.vram, im.s.mem.size), "resolve");
        check(px[r.w - 1] == 0xff000000u + i, "in place, frame %u: the CPU reads %08x", i, px[r.w - 1]);
    }
    r.finish("in place");
}

// Rectangles off the tile grid on a display whose height is no multiple of a tile; nothing else changes
void copies() {
    Rig r(540, kRev, 352, 120);
    check(r.dev.ensure_target_buf(r.dev.target_bytes_for(352, 120)), "target");
    auto* src = reinterpret_cast<uint32_t*>(r.dev.target_buf());
    for (uint32_t i = 0; i < 352 * 128; ++i) src[i] = 0xff000000u | i;
    r.dev.clean_cache(src, 352 * 128 * 4);
    const pvr::sgx::CopyConfig rects[] = {{.dx = 0, .dy = 0, .sx = 0, .sy = 0, .w = 352, .h = 120}, {.dx = 37, .dy = 21, .sx = 37, .sy = 21, .w = 100, .h = 99}, {.dx = 5, .dy = 3, .sx = 69, .sy = 7, .w = 1, .h = 1}};
    std::vector<uint32_t> want(352 * 120);
    for (const auto& c : rects) {
        for (uint32_t i = 0; i < 352 * 128; ++i) src[i] += 0x00100000u;
        r.dev.clean_cache(src, 352 * 128 * 4);
        for (uint32_t y = 0; y < c.h; ++y)
            for (uint32_t x = 0; x < c.w; ++x) want[(c.dy + y) * 352 + c.dx + x] = src[(c.sy + y) * 352 + c.sx + x];
        check(r.dev.copy_surface(0, 352 * 4, r.dev.target_surface_off(), 352 * 4, c, true), "copy of %ux%u", c.w, c.h);
        uint32_t bad = 0;
        for (uint32_t i = 0; i < want.size(); ++i) bad += r.scanout()[i] != want[i];
        check(!bad, "copy of %ux%u at %u,%u: %u pixels", c.w, c.h, c.dx, c.dy, bad);
    }
    check(!r.dev.copy_surface(0, 352 * 4, r.dev.target_surface_off(), 352 * 4, {.dx = 5, .dy = 0, .sx = 0, .sy = 0, .w = 8, .h = 8}, true), "a source that does not reach the tile's edge");
    r.finish("copies");
}

// A page flip shows the buffer that was drawn, rendered in place or not (a height that is no multiple of a tile)
void flips(uint32_t gen, uint32_t rev, uint32_t w, uint32_t h, bool clear_only) {
    Rig r(gen, rev, w, h);
    Image im(w, h);
    const auto* back = r.fb->pixels + w * h;
    im.s.mem = {reinterpret_cast<uintptr_t>(back), uint64_t{w} * h * 4};
    for (uint32_t i = 1; i < 3; ++i) {
        auto st = r.state(im);
        r.clear(st, abi::kPipeClearColor, 0xff000000u + i);
        if (!clear_only) r.draw(st, program(kVs, kFs), quad(-1, -1, 0, 0, 0, 0xff0000ffu));
        check(r.pipe->flush_for_flip(w * h * 4), "flip");
        const uint32_t got = r.scanout()[w * h + w - 1];
        check(got == 0xff000000u + i, "SGX%u %ux%u%s: flip %u shows %08x", gen, w, h, clear_only ? " clear" : "", i, got);
    }
    r.finish("flips");
}

void unmapped_scanout() {
    Rig r(540, kRev, 320, 240, false);
    check(!r.fb->pipe_raster_present, "present to a scanout the core does not see");
    Image im(r.w, r.h);
    auto st = r.state(im);
    r.clear(st, abi::kPipeClearColor, 0xff445566u);
    r.draw(st, program(kVs, kFs), quad(-1, -1, 0, 0, 0, 0xff0000ffu));
    check(r.fb->pipe_resolve_host(r.fb.get(), im.s.mem.vram, im.s.mem.size) && im.px[r.w - 1] == 0xff445566u, "resolve: %08x", im.px[r.w - 1]);
    r.finish("unmapped scanout");
}

void regions() {
    Rig r(540, kRev);
    Image im(r.w, r.h);
    auto st = r.state(im);
    for (uint32_t i = 0; i < 2; ++i) {
        r.clear(st, abi::kPipeClearColor, 0xff000000u);
        r.draw(st, program(kVs, kFs), quad(-1, -1, 1, 1, 0, 0xff0000ffu));
        r.m.oom_next = 3;
        check(r.fb->pipe_resolve_host(r.fb.get(), im.s.mem.vram, im.s.mem.size), "resolve");
    }
    check(r.m.region_checks == 6 && r.dev.threed_ooms() == 6, "%u region tables, %u recoveries", r.m.region_checks, r.dev.threed_ooms());
    r.finish("regions");
}

} // namespace

void checks540() {
    order();
    kicks();
    in_place();
    copies();
    unmapped_scanout();
    for (const bool clear : {false, true})
        for (const uint32_t h : {256u, 120u}) flips(540, kRev, 512, h, clear), flips(535, 0x00010201, 512, h, clear);
    regions();
}

} // namespace rig
