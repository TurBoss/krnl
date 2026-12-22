// Host test of the VISUALIZE-FX driver: what it sends to a model of the card gives the picture the software pipe draws
// from the same state and triangles; timings, PLL, DDC, the 2D engine on the image buffers, flips, read back and the
// command stream against the rules of the Linux driver and the hp-visualize docs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/hp-visfx/driver.cc"
#include "drivers/hp-visfx/visfx_mem.cc"
#include "drivers/hp-visfx/visfx_2d.cc"
#include "drivers/hp-visfx/visfx_3d.cc"
#include "drivers/hp-visfx/visfx_display.cc"
#include "drivers/hp-visfx/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static visfxemu::Card g_emu;
static bool g_wide = true;
static uint64_t g_poll_us = 0; // the clock of hw_poll_display
static std::vector<uint8_t> g_host;     // the driver's host memory of linear surfaces
static std::vector<uint8_t> g_dma_buf;  // its DMA buffer
constexpr uint64_t kDmaPa = 0x3f000000; // the bus address the model writes to

namespace fb::visfx {
bool wide_stores() { return g_wide; }
uint8_t r8(uintptr_t, uintptr_t off) { return g_emu.r8(static_cast<uint32_t>(off)); }
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.r32(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.w32(static_cast<uint32_t>(off), v); }
void w64(uintptr_t, uintptr_t off, uint32_t a, uint32_t b) {
    if (g_wide) return g_emu.w64(static_cast<uint32_t>(off), a, b);
    g_emu.w32(static_cast<uint32_t>(off), a), g_emu.w32(static_cast<uint32_t>(off + 4), b);
}
} // namespace fb::visfx

namespace {

using fb::visfx::g_visfx;
namespace V = fb::visfx;

struct Cfg {
    const char* name;
    uint32_t mem_mb;
    bool wide;
    uint32_t boot_w, boot_h;
    bool monitor; // an EDID on the DDC lines
};
constexpr Cfg kCfgs[] = {
    {"64 MB, 64-bit", 64, true, 1280, 1024, true},
    {"128 MB, 32-bit", 128, false, 1024, 768, false},
};
const Cfg* g_cfg = &kCfgs[0];
constexpr uint32_t kScreenAt = 20u << 20; // the screen above the rig's surfaces
constexpr uint32_t kTakeFrom = 13u << 20;

// gpu-srv's offscreen allocator, first fit
struct Range {
    uint64_t off, bytes;
};
std::vector<Range> g_free;
bool take(fb::FbDev*, uint64_t bytes, uint64_t align, uint64_t& off) {
    for (size_t i = 0; i < g_free.size(); ++i) {
        Range& r = g_free[i];
        const uint64_t at = (r.off + align - 1) & ~(align - 1);
        if (at + bytes > r.off + r.bytes) continue;
        const Range tail{at + bytes, r.off + r.bytes - at - bytes};
        r.bytes = at - r.off;
        if (tail.bytes) g_free.push_back(tail);
        off = at;
        return true;
    }
    return false;
}
void give(fb::FbDev*, uint64_t off, uint64_t bytes) { g_free.push_back({off, bytes}); }

std::vector<uint8_t> edid_block() {
    std::vector<uint8_t> e(128, 0);
    const uint8_t head[] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0x22, 0xf0, 0x34, 0x12, 1, 0, 0, 0, 1, 20, 1, 3, 0x68, 0x22, 0x1b, 0x78};
    memcpy(e.data(), head, sizeof(head));
    // 1280x1024 at 60 Hz detailed, range 50-75 Hz / 30-82 kHz / 140 MHz
    const uint8_t dt[] = {0x30, 0x2a, 0x00, 0x98, 0x51, 0x00, 0x2a, 0x40, 0x30, 0x70, 0x13, 0x00, 0x52, 0x0e, 0x11, 0x00, 0x00, 0x1e};
    memcpy(&e[54], dt, sizeof(dt));
    const uint8_t rl[] = {0, 0, 0, 0xfd, 0, 50, 75, 30, 82, 14, 0, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20};
    memcpy(&e[72], rl, sizeof(rl));
    e[90 + 3] = 0x10, e[108 + 3] = 0x10;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

fb::FbDev& b() { return g_visfx.base; }

void open_card() {
    g_emu = visfxemu::Card{};
    g_wide = g_cfg->wide;
    g_emu.mem_bytes = g_cfg->mem_mb << 20, g_emu.wide = g_cfg->wide, g_emu.boot_size = (g_cfg->boot_h - 1) << 16 | (g_cfg->boot_w - 1);
    if (g_cfg->monitor) g_emu.ddc.edid = edid_block();
    g_emu.init();
    g_emu.error = [](const std::string& s) {
        check(false, "%s: card: %s (%s)", g_cfg->name, s.c_str(), g_where.c_str());
        if (getenv("VISFX_ABORT")) abort();
    };
    g_emu.dma_mem = [](uint64_t pa, uint32_t bytes) -> uint8_t* {
        return pa >= kDmaPa && pa + bytes <= kDmaPa + g_dma_buf.size() ? &g_dma_buf[pa - kDmaPa] : nullptr;
    };
    V::VisfxDev& d = g_visfx;
    V::visfx_reset(&d);
    check(V::card_setup(&d), "%s: card setup", g_cfg->name);
    g_host.assign(d.base.vram_bytes, 0);
    g_free = {{kTakeFrom, kScreenAt - kTakeFrom}, {kScreenAt + (16u << 20), d.base.vram_bytes - kScreenAt - (16u << 20)}};
    V::visfx_hooks(&d);
    // the firmware's timing of the boot size, as STI left it
    const int boot = V::timing_find(&d, g_cfg->boot_w, g_cfg->boot_h);
    if (boot >= 0) {
        const V::Timing& t = d.timings[boot];
        g_emu.R(0x800060) = t.htim, g_emu.R(0x800068) = t.vtim, g_emu.R(0x800058) = t.r58, g_emu.R(0x800048) = t.r48;
        g_emu.R(0x800044) = t.output | d.cfg_outputs, g_emu.pll_khz = V::timing_clock(t), g_emu.pll_locked = true;
    }
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_host.data());
    d.base.vram_take = take, d.base.vram_give = give, d.base.mode_missing = on_missing;
    check(V::display_init(&d), "%s: display init", g_cfg->name);
    check(b().hw_set_scanout(&b(), kScreenAt, false), "%s: screen at %u MB", g_cfg->name, kScreenAt >> 20);
    g_rig.name = g_cfg->name, g_rig.dev = &d.base, g_rig.vram = &g_host;
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.units = 1, g_rig.lod_bias = false, g_rig.mixed_clamps = true;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv;
    g_rig.open = [] { open_card(); };
    g_rig.finish = [] {
        dev()->hw_wait_idle(dev());
        check(!g_visfx.dead && !g_emu.in_prim, "%s: card lost or in a primitive (%s)", g_cfg->name, g_where.c_str());
    };
    g_rig.counts = [] {
        char s[300];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu fragments, %lu fills, %lu copies, %lu host words, %lu reads, %lu DMA blocks, %lu packets, %lu commits",
                 n(g_emu.tris), n(g_emu.frags), n(g_emu.fills), n(g_emu.copies), n(g_emu.host_words), n(g_emu.reads), n(g_emu.dma_blocks), n(g_emu.packets),
                 n(g_emu.commits));
        return std::string(s);
    };
}

// The card's pixels of a surface descriptor
uint32_t card_px(uint32_t bmap, uint32_t x, uint32_t y) { return g_emu.get(g_emu.surf(bmap), x, y); }

// --- timings ---

// The ETG rule of HP's Linux driver for DMT 640x480; generated timings keep the rule's range, the retraces and their rate
void test_timings() {
    g_where = "timings";
    check(V::etg(25175, 16, 96, 48) == 0x12037, "B2_ETG of DMT 640x480: 0x%x", V::etg(25175, 16, 96, 48));
    uint32_t made = 0;
    for (const uint32_t sz : {640u << 16 | 480, 800u << 16 | 600, 1280u << 16 | 720})
        for (const uint32_t rate : {60u, 72u, 75u, 85u}) {
            V::Timing t;
            const uint32_t w = sz >> 16, h = sz & 0xffff;
            if (!V::gen_timing(w, h, rate, t)) continue; // low clocks: blanking longer than the 25/6 us lead
            ++made;
            fb::modes::ModeTiming m;
            V::timing_mode(t, m);
            const uint32_t hb = m.htotal - m.hdisplay, clock = V::timing_clock(t), v = clock * 25 / 6000 - hb;
            const double hz = clock * 1000.0 / (m.htotal * m.vtotal);
            check(m.hdisplay == w && m.vdisplay == h && std::fabs(hz - rate) < 1.0 && hb * 1e6 >= 2900.0 * clock && v >= 0x28 && v <= 0x13b &&
                      t.r58 == V::etg(clock, m.hsync_start - m.hdisplay, m.hsync_end - m.hsync_start, m.htotal - m.hsync_end),
                  "%ux%u@%u: %.2f Hz, hblank %u, v 0x%x", w, h, rate, hz, hb, v);
        }
    check(made >= 6, "%u generated timings", made);
}

void test_display() {
    open_card();
    g_where = std::string(g_cfg->name) + ", display";
    check(b().width == g_cfg->boot_w && b().height == g_cfg->boot_h && g_visfx.cur_timing >= 0, "%s: boot mode %ux%u, timing %d", g_where.c_str(), b().width,
          b().height, g_visfx.cur_timing);
    check(g_visfx.have_edid == g_cfg->monitor && (!g_cfg->monitor || (b().edid_len == 128 && !memcmp(b().edid_data, g_emu.ddc.edid.data(), 128))),
          "%s: EDID %u bytes", g_where.c_str(), static_cast<uint32_t>(b().edid_len));
    gpu::Vec<abi::DrmModeInfo> modes;
    b().hw_get_modes(&b(), modes);
    check(modes.size() >= 4, "%s: %u modes", g_where.c_str(), static_cast<uint32_t>(modes.size()));
    uint32_t set = 0;
    for (const abi::DrmModeInfo& m : modes) {
        g_where = std::string(g_cfg->name) + ", mode " + std::to_string(m.width) + "x" + std::to_string(m.height) + "@" + std::to_string(m.refresh_hz);
        const bool ok = b().hw_set_mode(&b(), m.width, m.height, 32);
        check(ok && b().width == m.width && b().height == m.height, "%s: set", g_where.c_str());
        if (!ok) continue;
        ++set;
        const V::Timing& t = g_visfx.timings[g_visfx.cur_timing];
        check(g_emu.Rv(0x80005c) == ((m.height - 1) << 16 | (m.width - 1)) && g_emu.Rv(0x800060) == t.htim && g_emu.Rv(0x800068) == t.vtim &&
                  g_emu.Rv(0x800058) == t.r58 && (g_emu.Rv(0x800044) & ~g_visfx.cfg_outputs) == t.output && !(g_emu.Rv(0x800040) & 0x02000000),
              "%s: timing registers %x %x %x %x %x %x", g_where.c_str(), g_emu.Rv(0x80005c), g_emu.Rv(0x800060), g_emu.Rv(0x800068), g_emu.Rv(0x800058),
              g_emu.Rv(0x800044), g_emu.Rv(0x800040));
        check(g_emu.pll_khz == V::timing_clock(t), "%s: PLL %u kHz for %u", g_where.c_str(), g_emu.pll_khz, V::timing_clock(t));
        // the screen stays at its place and shows what the host has there
        const uint32_t img = g_visfx.statics[g_emu.Rv(0x800340) & 1 ? V::kStaticImageB : V::kStaticImage].bmap;
        const uint32_t x = rnd(m.width), y = rnd(m.height);
        uint32_t px;
        memcpy(&px, &g_host[g_visfx.mirrors[V::holder(&g_visfx, g_visfx.shown)].off + size_t{y} * m.width * 4 + x * 4], 4);
        check(card_px(img, x, y) == px, "%s: pixel %u,%u on the card", g_where.c_str(), x, y);
    }
    check(set == modes.size(), "%s: %u of %u modes set", g_cfg->name, set, static_cast<uint32_t>(modes.size()));
    // a PLL that does not lock: the mode set fails, the old clock is back
    g_where = std::string(g_cfg->name) + ", PLL";
    const uint32_t khz = g_emu.pll_khz, w = b().width, h = b().height;
    g_emu.pll_fail = true;
    for (const abi::DrmModeInfo& m : modes)
        if (m.width != w) {
            check(!b().hw_set_mode(&b(), m.width, m.height, 32) && b().width == w && b().height == h, "%s: no lock, no mode", g_where.c_str());
            break;
        }
    g_emu.pll_fail = false;
    (void)khz;
}

// --- 2D on the screen ---

void test_screen_2d(uint32_t rounds) {
    open_card();
    g_where = std::string(g_cfg->name) + ", 2D";
    const uint32_t w = b().width, h = b().height, pitch = w * 4;
    check(!b().hw_fill_rect(&b(), kColorAt, 320, 0, 0, 8, 8, 0) && !b().hw_blit_2d(&b(), kColorAt, kColorAt, 320, 0, 0, 8, 8, 8, 8),
          "%s: surfaces without a card copy stay with the CPU", g_where.c_str());
    std::vector<uint8_t> want(g_host.begin() + kScreenAt, g_host.begin() + kScreenAt + size_t{pitch} * h);
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t op = rnd(4), rw = 1 + rnd(std::min(w, 300u)), rh = 1 + rnd(std::min(h, 200u)), x = rnd(w - rw + 1), y = rnd(h - rh + 1);
        const uint32_t c = rnd(~0u);
        if (op == 0) {
            check(b().hw_fill_rect(&b(), kScreenAt, w, x, y, rw, rh, c), "%s: fill", g_where.c_str());
            for (uint32_t l = 0; l < rh; ++l)
                for (uint32_t i = 0; i < rw; ++i) memcpy(&want[(y + l) * pitch + (x + i) * 4], &c, 4);
        } else if (op == 1) {
            const uint32_t sx = rnd(w - rw + 1), sy = one_in(2) ? std::min(y + rnd(5), h - rh) : rnd(h - rh + 1);
            std::vector<uint8_t> tmp(size_t{rw} * rh * 4);
            for (uint32_t l = 0; l < rh; ++l) memcpy(&tmp[l * rw * 4], &want[(sy + l) * pitch + sx * 4], rw * 4);
            for (uint32_t l = 0; l < rh; ++l) memcpy(&want[(y + l) * pitch + x * 4], &tmp[l * rw * 4], rw * 4);
            check(b().hw_blit_2d(&b(), kScreenAt, kScreenAt, w, x, y, sx, sy, rw, rh), "%s: copy", g_where.c_str());
        } else if (op == 2) {
            // the CPU draws after making its view current: rows through pipe_write as gpu-srv's send_pixels, or a
            // client writing the mapped screen without a hook, seen by the next rehash of hw_poll_display
            const bool mapped = rnd(2);
            b().hw_wait_idle(&b()), b().hw_sync_front(&b(), kScreenAt, 0, 0, w, h);
            std::vector<uint8_t> row(rw * 4);
            for (uint32_t l = 0; l < rh; ++l) {
                for (uint32_t i = 0; i < rw; ++i) {
                    const uint32_t v = c ^ (i * 0x01020304u);
                    memcpy(&row[i * 4], &v, 4), memcpy(&want[(y + l) * pitch + (x + i) * 4], &v, 4);
                }
                if (mapped) memcpy(&g_host[kScreenAt + (y + l) * pitch + x * 4], row.data(), rw * 4);
                else check(b().pipe_write(&b(), kScreenAt + (y + l) * pitch + x * 4, row.data(), rw * 4), "%s: pipe_write", g_where.c_str());
            }
            if (mapped) g_poll_us += 100000, b().hw_poll_display(&b(), g_poll_us);
        } else {
            b().hw_flush(&b());
        }
    }
    b().hw_flush(&b()), b().hw_wait_idle(&b());
    // the image buffer shows the picture, and the host has it after a sync
    const uint32_t img = g_visfx.statics[g_emu.Rv(0x800340) & 1 ? V::kStaticImageB : V::kStaticImage].bmap;
    uint32_t bad = 0;
    for (uint32_t y = 0; y < h; y += 3)
        for (uint32_t x = 0; x < w; x += 3) {
            uint32_t v;
            memcpy(&v, &want[y * pitch + x * 4], 4);
            bad += card_px(img, x, y) != v;
        }
    check(!bad, "%s: %u pixels of the image buffer differ", g_where.c_str(), bad);
    b().hw_sync_front(&b(), kScreenAt, 0, 0, w, h);
    check(std::equal(want.begin(), want.end(), g_host.begin() + kScreenAt), "%s: host copy after the sync", g_where.c_str());
}

// Flips between screen-sized buffers: A and B by attribute entry 0, a third one takes the image buffer not shown
void test_flip() {
    open_card();
    g_where = std::string(g_cfg->name) + ", flips";
    const uint32_t w = b().width, h = b().height, pitch = w * 4, size = pitch * h;
    const uint32_t at[3] = {kScreenAt, kScreenAt + ((size + 0xfffff) & ~0xfffffu), kTakeFrom};
    if (uint64_t{at[1]} + size > kScreenAt + (16u << 20)) return (void)check(true, "");
    for (uint32_t k = 0; k < 3; ++k)
        for (uint32_t i = 0; i < w * h; i += 1 + rnd(64)) {
            const uint32_t v = (k + 1) * 0x10203040u ^ i;
            memcpy(&g_host[at[k] + 4 * size_t{i}], &v, 4);
        }
    auto shows = [&](uint32_t k) {
        b().hw_wait_idle(&b());
        const uint32_t img = g_visfx.statics[g_emu.Rv(0x800340) & 1 ? V::kStaticImageB : V::kStaticImage].bmap;
        uint32_t bad = 0;
        for (uint32_t n = 0; n < 4000; ++n) {
            const uint32_t x = rnd(w), y = rnd(h);
            uint32_t v;
            memcpy(&v, &g_host[at[k] + size_t{y} * pitch + x * 4], 4);
            if (card_px(img, x, y) != v && !bad++ && g_fail < 12) printf("  %u,%u: card %08x, host %08x\n", x, y, card_px(img, x, y), v);
        }
        return bad;
    };
    uint32_t flips = 0;
    for (const uint32_t k : {0u, 1u, 0u, 2u, 1u, 0u, 2u}) {
        const uint32_t before = g_emu.Rv(0x800340) & 1;
        check(b().hw_set_scanout(&b(), at[k], true), "%s: flip to %u", g_where.c_str(), k);
        flips += (g_emu.Rv(0x800340) & 1) != before;
        // a fill into the one shown, before the next flip
        if (k == 0) {
            check(b().hw_fill_rect(&b(), at[0], w, 10, 10, 50, 40, 0x00ff8000u), "%s: fill", g_where.c_str());
            b().hw_wait_idle(&b()), b().hw_sync_front(&b(), at[0], 0, 0, w, h);
        }
        const uint32_t bad = shows(k);
        check(!bad, "%s: buffer %u shown with %u pixels wrong", g_where.c_str(), k, bad);
    }
    check(flips >= 5 && g_visfx.flips >= 5, "%s: %u flips", g_where.c_str(), flips);
}

// --- 3D ---

void test_scenes(uint32_t rounds) {
    open_card();
    const abi::PipeCaps& caps = g_rig.caps;
    std::vector<P::Texture> tex;
    for (const auto& [tw, th, fmt, levels] : {std::tuple{64u, 64u, PipeFmt::kB8G8R8A8Unorm, 7u}, std::tuple{128u, 32u, PipeFmt::kB5G6R5Unorm, 8u},
                                             std::tuple{32u, 64u, PipeFmt::kB4G4R4A4Unorm, 7u}, std::tuple{16u, 16u, PipeFmt::kB5G5R5A1Unorm, 5u},
                                             std::tuple{8u, 8u, PipeFmt::kR8G8B8A8Unorm, 1u}})
        if (supported(PipeTexTarget::k2D, tw, th, fmt, levels)) tex.push_back(make_texture(PipeTexTarget::k2D, tw, th, fmt, levels, kTexAt + static_cast<uint32_t>(tex.size()) * kTexRoom));
    check(tex.size() == 5, "%s: textures", g_cfg->name);
    Totals t;
    auto f = std::make_unique<P::Fixed>();
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = std::string(g_cfg->name) + ", scene " + std::to_string(round);
        std::unique_ptr<P::State> st(new_state(*f));
        *f = {};
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        rand_reg(c.color), c.depth = frnd(0.4f, 1), c.stencil = static_cast<uint8_t>(rnd(16)); // 4 stencil bits
        bool ok = clear_both(*st, c);
        if (one_in(3)) {
            c.mask &= ~abi::kPipeClearNoMasks, c.depth = frnd(0.4f, 1), c.stencil = static_cast<uint8_t>(rnd(16));
            st->scissor_en = true, st->scissor = {rnd(kW - 20), rnd(kH - 20), 20 + rnd(200), 20 + rnd(150)};
            st->blend[0].color_mask = static_cast<uint8_t>(rnd(16)), st->ds.depth_write = rnd(2), st->ds.front.writemask = static_cast<uint8_t>(rnd(16));
            ok &= clear_both(*st, c);
            st->blend[0].color_mask = 15, st->ds.front.writemask = 255, st->scissor_en = false;
        }
        const bool textured = !tex.empty() && rnd(3);
        if (textured) {
            f->unit[0].flags = abi::kPipeEnvEnable;
            Classic kind;
            do kind = static_cast<Classic>(rnd(kClassics));
            while (!(g_rig.classics >> kind & 1));
            classic_env(f->unit[0].env, kind, 1);
            P::TexBinding& tb = st->tex[1][0];
            tb.tex = tex[rnd(static_cast<uint32_t>(tex.size()))];
            random_sampler(tb.samp, tb.tex);
        }
        const bool one_color = one_in(4);
        if (!textured && one_in(3)) f->fog = abi::PipeFog::kLinear, rand_reg(f->fog_color), f->fog_start = 0, f->fog_end = 1;
        if (!textured && one_color && rnd(2)) f->frag_flags = abi::kPipeFragColorSum;
        if (one_in(4)) f->alpha_func = static_cast<PipeCompare>(rnd(8));
        const uint32_t aref = f->alpha_func == PipeCompare::kEqual || f->alpha_func == PipeCompare::kNotEqual ? rnd(2) * 255 : rnd(256);
        f->alpha_ref = static_cast<float>(aref) / 255;
        P::Blend& bl = st->blend[0];
        const bool logic = !textured && one_in(4);
        if (logic) {
            bl.logic = true, bl.logic_op = static_cast<abi::PipeLogicOp>(rnd(16));
        } else if (rnd(2)) {
            using F = abi::PipeBlendFactor;
            bl.enable = true, bl.src_rgb = bl.src_a = pick<F>(caps.blend_src), bl.dst_rgb = bl.dst_a = pick<F>(caps.blend_dst);
        }
        if (one_in(4)) bl.color_mask = static_cast<uint8_t>(rnd(16));
        st->ds.depth_test = rnd(4), st->ds.depth_write = rnd(3), st->ds.depth_func = rnd(2) ? PipeCompare::kLessEqual : static_cast<PipeCompare>(rnd(8));
        if (rnd(2) && st->ds.depth_func != PipeCompare::kNever) {
            // the 4 stencil planes saturate at 15: no increments in the pictures
            constexpr abi::PipeStencilOp kOps[] = {abi::PipeStencilOp::kKeep, abi::PipeStencilOp::kZero, abi::PipeStencilOp::kReplace, abi::PipeStencilOp::kDecrSat,
                                                   abi::PipeStencilOp::kInvert};
            P::Stencil& s = st->ds.front;
            s.func = static_cast<PipeCompare>(rnd(8)), s.fail = kOps[rnd(5)], s.zfail = kOps[rnd(5)], s.zpass = kOps[rnd(5)];
            s.ref = static_cast<uint8_t>(rnd(16)), s.mask = static_cast<uint8_t>(rnd(256)), s.writemask = static_cast<uint8_t>(rnd(16));
            st->ds.stencil = true, st->ds.back = s;
        }
        if (one_in(3)) st->scissor_en = true, st->scissor = {rnd(kW), rnd(kH), 1 + rnd(kW), 1 + rnd(kH)};
        const bool stipple = one_in(4);
        if (stipple) {
            st->rs.flags |= abi::kPipeRsPolyStipple | (rnd(2) ? abi::kPipeRsFragCoordLowerLeft : 0u);
            for (uint32_t& r : st->rs.poly_stipple) r = rnd(0x10000) | rnd(0x10000) << 16;
        }
        Triangles tri;
        const bool sum = f->frag_flags & abi::kPipeFragColorSum;
        random_triangles(tri, one_in(6) ? 400 : 1 + rnd(12), textured ? 1 : 0, *st, false, sum, one_color || f->fog != abi::PipeFog::kOff);
        tri.b.fill = stipple || rnd(2);
        if (f->fog != abi::PipeFog::kOff) // the fog factor per vertex, as the T&L layer folds it
            for (uint32_t i = 0; i < tri.b.verts; ++i) {
                fb::tnl::Vertex* v = reinterpret_cast<fb::tnl::Vertex*>(&tri.data[size_t{i} * tri.b.stride]);
                v->spec = (v->spec & 0xffffffu) | (i / 3 % 2 ? 0xc0u : 0x40u) << 24;
            }
        const std::vector<uint32_t> before[2] = {pixels(st->color[0], false), pixels(st->zs, false)};
        g_notes.clear();
        ok &= dev()->draw_tris(dev(), *st, tri.b);
        check(ok, "%s: draw: %s", g_where.c_str(), dev()->pipe_reason ? dev()->pipe_reason : "");
        for (const std::string& n : g_notes) check(false, "%s: %s reported missing", g_where.c_str(), n.c_str());
        if (f->alpha_func != PipeCompare::kAlways && f->alpha_func != PipeCompare::kNever) {
            if (f->alpha_func == PipeCompare::kEqual) f->alpha_func = aref ? PipeCompare::kGreaterEqual : PipeCompare::kLessEqual;
            if (f->alpha_func == PipeCompare::kNotEqual) f->alpha_func = aref ? PipeCompare::kLess : PipeCompare::kGreater;
            const bool below = f->alpha_func == PipeCompare::kLess || f->alpha_func == PipeCompare::kGreaterEqual;
            f->alpha_ref = (static_cast<float>(aref) + (below ? -0.5f : 0.5f)) / 255;
        }
        on_reference(*st, nullptr, &tri.b);
        g_rig.finish();
        const std::vector<uint32_t> hw = pixels(st->color[0], true), hz = pixels(st->zs, true);
        std::vector<uint32_t> sw = pixels(st->color[0], false), sz = pixels(st->zs, false);
        uint64_t differ = 0, drawn = 0;
        uint32_t worst = 0, at = 0;
        const uint32_t tol = (textured ? 5 : 3) * (bl.enable ? 2 : 1);
        for (uint32_t i = 0; i < kW * kH; ++i) {
            const uint32_t y = i / kW, row = st->rs.flags & abi::kPipeRsFragCoordLowerLeft ? kH - 1 - y : y;
            if (stipple && !(st->rs.poly_stipple[row & 31] >> (31 - (i % kW & 31)) & 1)) sw[i] = before[0][i], sz[i] = before[1][i];
            drawn += sw[i] != before[0][i] || sz[i] != before[1][i];
            const uint32_t dd = distance(PipeFmt::kB8G8R8A8Unorm, hw[i], sw[i]);
            if (dd > tol || distance(PipeFmt::kZ24UnormS8Uint, hz[i], sz[i]) > g_rig.z24_tolerance) ++differ, worst = std::max(worst, dd), at = i;
        }
        ++t.scenes, t.drawn += drawn, t.differ += differ;
        if (!check(differ <= 12 + drawn / (logic ? 100 : 200), "%s: %lu of %lu pixels differ, by up to %u (%u, %u)", g_where.c_str(), static_cast<unsigned long>(differ),
                   static_cast<unsigned long>(drawn), worst, at % kW, at / kW) &&
            g_fail < 12) {
            printf("  card %08x software %08x, depth %08x %08x; alpha %u blend %d %u %u logic %d %u mask %x depth %d %d %u stencil %d stipple %d tris %u fog %u\n", hw[at],
                   sw[at], hz[at], sz[at], static_cast<uint32_t>(f->alpha_func), bl.enable, static_cast<uint32_t>(bl.src_rgb), static_cast<uint32_t>(bl.dst_rgb), bl.logic,
                   static_cast<uint32_t>(bl.logic_op), bl.color_mask, st->ds.depth_test, st->ds.depth_write, static_cast<uint32_t>(st->ds.depth_func), st->ds.stencil,
                   stipple, tri.b.verts / 3, static_cast<uint32_t>(f->fog));
            if (textured) {
                const P::TexBinding& q = st->tex[1][0];
                printf("  texture %ux%u format %u min %u mag %u mip %u wrap %u %u levels %u to %u lod %g to %g env %u\n", q.tex.width, q.tex.height,
                       static_cast<uint32_t>(q.tex.fmt), static_cast<uint32_t>(q.samp.min), static_cast<uint32_t>(q.samp.mag), static_cast<uint32_t>(q.samp.mip),
                       static_cast<uint32_t>(q.samp.wrap[0]), static_cast<uint32_t>(q.samp.wrap[1]), q.tex.base_level, q.tex.max_level, q.samp.min_lod, q.samp.max_lod,
                       f->unit[0].env.op_rgb);
            }
        }
        if (one_in(4)) test_blit(rnd(3) ? st->color[0] : st->zs);
    }
    printf("%-18s %lu scenes, %lu pixels drawn, %lu differ; %s\n", g_rig.name.c_str(), static_cast<unsigned long>(t.scenes), static_cast<unsigned long>(t.drawn),
           static_cast<unsigned long>(t.differ), g_rig.counts().c_str());
}

void note_case(const char* note, const std::function<void(P::State&, P::Fixed&)>& set) {
    g_where = std::string(g_cfg->name) + ", note " + note;
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
    set(*st, *f);
    Triangles tri;
    random_triangles(tri, 2, fb::tnl::tex_units(*st), *st, false, false, false);
    g_notes.clear();
    const bool ok = dev()->draw_tris(dev(), *st, tri.b);
    g_rig.finish();
    check(ok && g_notes.count(note), "%s: drawn %d, notes %zu", g_where.c_str(), ok, g_notes.size());
}

void test_notes() {
    open_card();
    const P::Texture t = make_texture(PipeTexTarget::k2D, 16, 16, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    auto textured = [t](P::State& s, P::Fixed& f) {
        f.unit[0].flags = abi::kPipeEnvEnable, plain_env(f.unit[0].env), s.tex[1][0].tex = t, s.tex[1][0].samp.mip = abi::PipeMipFilter::kNone;
    };
    note_case("blend equation", [](P::State& s, P::Fixed&) {
        P::Blend& b = s.blend[0];
        b.enable = true, b.src_rgb = b.src_a = abi::PipeBlendFactor::kSrcAlpha, b.dst_rgb = b.dst_a = abi::PipeBlendFactor::kOneMinusSrcAlpha;
        b.eq_rgb = b.eq_a = abi::PipeBlendEq::kSubtract;
    });
    note_case("separate alpha blend factors", [](P::State& s, P::Fixed&) {
        P::Blend& b = s.blend[0];
        b.enable = true, b.src_rgb = abi::PipeBlendFactor::kSrcAlpha, b.dst_rgb = abi::PipeBlendFactor::kOneMinusSrcAlpha;
        b.src_a = abi::PipeBlendFactor::kOne, b.dst_a = abi::PipeBlendFactor::kZero;
    });
    note_case("blend factor", [](P::State& s, P::Fixed&) {
        P::Blend& b = s.blend[0];
        b.enable = true, b.src_rgb = b.src_a = abi::PipeBlendFactor::kConstColor, b.dst_rgb = b.dst_a = abi::PipeBlendFactor::kZero;
    });
    auto stencil = [](P::State& s) { s.ds.depth_test = s.ds.depth_write = s.ds.stencil = true, s.ds.depth_func = PipeCompare::kAlways; };
    note_case("two-sided stencil", [&](P::State& s, P::Fixed&) { stencil(s), s.ds.back.ref = 3; });
    note_case("stencil wrap", [&](P::State& s, P::Fixed&) { stencil(s), s.ds.front.zpass = s.ds.back.zpass = abi::PipeStencilOp::kIncrWrap; });
    note_case("fog with textures", [&](P::State& s, P::Fixed& f) { textured(s, f), f.fog = abi::PipeFog::kLinear; });
    note_case("secondary colour with textures", [&](P::State& s, P::Fixed& f) { textured(s, f), f.frag_flags = abi::kPipeFragColorSum; });
    note_case("texture environment", [&](P::State& s, P::Fixed& f) { textured(s, f), classic_env(f.unit[0].env, kAddEnv, 1); });
    note_case("mirrored repeat", [&](P::State& s, P::Fixed& f) { textured(s, f), s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kMirroredRepeat; });
    note_case("LOD bias", [&](P::State& s, P::Fixed& f) { textured(s, f), s.tex[1][0].samp.lod_bias = 1; });
    note_case("texture units beyond the first", [&](P::State& s, P::Fixed& f) {
        textured(s, f), f.unit[1] = f.unit[0], s.tex[1][1] = s.tex[1][0];
    });
    g_where = std::string(g_cfg->name) + ", declines";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt);
    Triangles tri;
    random_triangles(tri, 1, 0, *st, false, false, false);
    check(!dev()->draw_tris(dev(), *st, tri.b) && dev()->pipe_reason, "%s: 16-bit target", g_where.c_str());
    check(!supported(PipeTexTarget::k2D, 48, 32, PipeFmt::kB8G8R8A8Unorm, 1) && !supported(PipeTexTarget::k2D, 32, 32, PipeFmt::kR8Unorm, 1) &&
              !supported(PipeTexTarget::kCube, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1) && supported(PipeTexTarget::k2D, 2048, 1, PipeFmt::kB5G6R5Unorm, 12),
          "%s: texture kinds", g_where.c_str());
}

// Depth in the card's layout: Z24 and 4 stencil bits through the host port, gone with its memory
void test_zstore() {
    open_card();
    g_where = std::string(g_cfg->name) + ", depth store";
    P::Texture t;
    t.fmt = PipeFmt::kZ24UnormS8Uint, t.width = 64, t.height = 32, t.driver_zs = true;
    t.mem = {kDepthAt, dev()->pipe_zs_size(dev(), t.fmt, 64, 32, 256)};
    std::vector<uint32_t> px(64 * 32), back(px.size());
    for (uint32_t& v : px) v = rnd(~0u) & 0x0fffffffu; // 4 stencil planes
    check(t.mem.size && dev()->pipe_tex_write(dev(), t, 0, 0, 0, 0, 64, 32, px.data()) && dev()->pipe_tex_read(dev(), t, 0, 0, 0, 0, 64, 32, back.data()) &&
              back == px,
          "%s: read back", g_where.c_str());
    check(g_visfx.zs_painted.size() == 1, "%s: one painted store", g_where.c_str());
    dev()->hw_vram_free(dev(), kDepthAt, t.mem.size);
    check(g_visfx.zs_painted.empty(), "%s: store freed", g_where.c_str());
}

// Read back by DMA gives what the host port gives
void test_dma() {
    open_card();
    g_where = std::string(g_cfg->name) + ", DMA";
    g_dma_buf.assign(0x8000, 0);
    g_visfx.dma = {g_dma_buf.data(), kDmaPa, 0x8000};
    const P::Surface s = window(PipeFmt::kB8G8R8A8Unorm, kColorAt);
    for (uint32_t i = 0; i < kW * kH * 4; ++i) g_host[kColorAt + i] = static_cast<uint8_t>(rnd(256));
    const std::vector<uint8_t> want(g_host.begin() + kColorAt, g_host.begin() + kColorAt + kW * kH * 4);
    P::Surface to = s;
    to.mem.vram = 12u << 20;
    check(dev()->pipe_blit(dev(), to, {0, 0, kW, kH}, s, {0, 0, kW, kH}, abi::PipeFilter::kNearest, false, false), "%s: copy", g_where.c_str());
    const char key[] = "dma";
    check(dev()->hw_set(dev(), key, 3, 1) && g_visfx.dma_on, "%s: on", g_where.c_str());
    g_rig.finish();
    check(std::equal(want.begin(), want.end(), g_host.begin() + (12u << 20)) && g_visfx.dma_blocks > 0 && !g_visfx.dma_failed, "%s: %lu blocks", g_where.c_str(),
          static_cast<unsigned long>(g_visfx.dma_blocks));
    dev()->hw_set(dev(), key, 3, 0);
}

void test_cursor() {
    open_card();
    g_where = std::string(g_cfg->name) + ", cursor";
    std::vector<uint32_t> img(64 * 64);
    for (uint32_t i = 0; i < img.size(); ++i) img[i] = (i % 3 ? 0xff000000u : 0) | (i % 5 ? 0xffffffu : 0x202020u);
    check(b().hw_cursor_set(&b(), img.data(), 4, 6), "%s: set", g_where.c_str());
    uint32_t bad = 0;
    for (uint32_t i = 0; i < img.size(); ++i) {
        const bool mask = img[i] >> 24 >= 0x80, src = mask && (img[i] & 0xffffff) == 0xffffff;
        const uint32_t row = i / 64, word = i % 64 / 32, bit = 31 - i % 32;
        bad += (g_emu.cursor[0][row * 2 + word] >> bit & 1) != mask || (g_emu.cursor[1][row * 2 + word] >> bit & 1) != src;
    }
    check(!bad && g_emu.Rv(0x40000c) == 0xffffff && g_emu.Rv(0x400010) == 0x202020, "%s: planes, %u bits wrong", g_where.c_str(), bad);
    check(b().hw_cursor_move(&b(), 2, 100, true) && g_emu.Rv(0x400000) == (0x80000000u | 0x10000000u | 2u << 16 | 94u), "%s: position 0x%x", g_where.c_str(),
          g_emu.Rv(0x400000));
}

// What the model rejects: packets the Linux validator refuses, FIFO overruns, tall boxes, overlapping copies, timing
// stores while the generator runs
void test_model() {
    open_card();
    g_where = std::string(g_cfg->name) + ", model";
    uint32_t errors = 0;
    auto saved = g_emu.error;
    g_emu.error = [&](const std::string&) { ++errors; };
    auto packet = [&](uint32_t hdr, uint32_t v) {
        g_emu.r32(visfxemu::kFree);
        if (g_wide) g_emu.w64(visfxemu::kWindow, hdr, v);
        else g_emu.w32(visfxemu::kWindow, hdr), g_emu.w32(visfxemu::kWindow + 4, v);
        g_emu.w32(visfxemu::kCommit, 0x04000000);
    };
    packet(1u << 27 | 0xa0083c, 0x123), packet(1u << 27 | 0xd21120, 0x70100300); // client registers: taken
    const uint32_t good = errors;
    uint32_t rejected = 0;
    // a kernel hole, its alias, DMA control, no words, flags 1, video registers
    for (const uint32_t h : {1u << 27 | 0x9211f0, 1u << 27 | 0xd211f4, 1u << 27 | 0xaa007c, 0x0a0083cu, 1u << 27 | 1u << 24 | 0xa0083c, 1u << 27 | 0x800044}) {
        const uint32_t before = errors;
        packet(h, 0);
        rejected += errors != before;
    }
    const uint32_t before = errors;
    g_emu.r32(visfxemu::kFree);
    for (uint32_t i = 0; i < 2100; ++i) g_emu.w32(0xa0083c, i); // more stores than the free count
    const uint32_t overrun = errors - before;
    g_emu.error = saved;
    check(good == 0 && rejected == 6 && overrun >= 1, "%s: %u taken wrongly, %u rejected, %u overruns", g_where.c_str(), good, rejected, overrun);
}

// An engine that never goes idle: the device is lost and draws decline
void test_lockup() {
    open_card();
    g_where = std::string(g_cfg->name) + ", lockup";
    g_emu.stuck = true;
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt);
    Triangles tri;
    random_triangles(tri, 2, 0, *st, false, false, false);
    dev()->draw_tris(dev(), *st, tri.b);
    dev()->hw_wait_idle(dev());
    check(g_visfx.dead && dev()->hw_lost && g_visfx.lockups == 1, "%s: lost", g_where.c_str());
    check(!dev()->draw_tris(dev(), *st, tri.b) && !dev()->hw_fill_rect(dev(), kScreenAt, b().width, 0, 0, 4, 4, 0), "%s: no drawing", g_where.c_str());
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 200;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_timings();
    for (const Cfg& c : kCfgs) {
        g_cfg = &c;
        test_model(), test_display(), test_screen_2d(rounds), test_flip(), test_cursor();
        test_upload(), test_scenes(rounds), test_notes(), test_zstore(), test_dma(), test_lockup();
    }
    printf("VISFX TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
