// Host test of the Sun FFB/AFB driver (ffb_test [scenes [seed [board]]]): probe, window ID and DAC setup, 2D hooks, flips, cursor and the Elite3D microcode
// on an emulated board, and the pictures of its fixed-function hooks against the software pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/sun-ffb/afb.cc"
#include "drivers/sun-ffb/driver.cc"
#include "drivers/sun-ffb/ffb_2d.cc"
#include "drivers/sun-ffb/ffb_3d.cc"
#include "drivers/sun-ffb/ffb_display.cc"
#include "drivers/sun-ffb/ffb_fog.cc"
#include "drivers/sun-ffb/test/emu.h"
#include <set>
#include <sys/mman.h>

using namespace soft;
namespace i2c {
void udelay(uint32_t) {}
} // namespace i2c

static emu::Ffb g_emu;
static uint8_t* g_ap; // the board's aperture
static std::string g_where;
static abi::IoRing g_board_ring{};

namespace fb::ffb {
static uint32_t off_of(uintptr_t a) {
    const uintptr_t o = a - reinterpret_cast<uintptr_t>(g_ap);
    if (o >= kApertureBytes) printf("access outside the aperture: %#lx\n", static_cast<unsigned long>(a)), abort();
    return static_cast<uint32_t>(o);
}
uint32_t rd(uintptr_t a) { return g_emu.read(off_of(a)); }
void wr(uintptr_t a, uint32_t v) { g_emu.write(off_of(a), v); }
uint8_t rd8(uintptr_t a) { return g_emu.read8(off_of(a)); }
uint64_t rd64(uintptr_t a) { return g_emu.read64(off_of(a)); }
void wr64(uintptr_t a, uint64_t v) { g_emu.write64(off_of(a), v); }
} // namespace fb::ffb

namespace {

using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeStencilOp;
using fb::ffb::Board;
using fb::ffb::g_ffb;
namespace ffb = fb::ffb;

std::set<std::string> g_notes;
void on_missing(const fb::FbDev*, const char* mode) { g_notes.insert(mode); }

struct Model {
    const char* name;
    emu::Ffb::Kind kind;
    uint8_t strap;
    uint32_t fbcfg0, floats;
    bool ucode;
    Board board;
};
const Model kModels[] = {
    {"Creator FFB1", emu::Ffb::kFfb1, 0x08, ffb::kFbcfg0ResStd, 0, true, Board::kFfb1},
    {"Creator3D FFB1", emu::Ffb::kFfb1, 0x0b, ffb::kFbcfg0ResStd, 0, true, Board::kFfb1},
    {"Creator3D FFB2", emu::Ffb::kFfb2, 0x23, ffb::kFbcfg0ResStd, 0, true, Board::kFfb2},
    {"Creator3D FFB2+", emu::Ffb::kFfb2Plus, 0x33, ffb::kFbcfg0ResStd, 0, true, Board::kFfb2Plus},
    {"Creator3D FFB2+ high", emu::Ffb::kFfb2Plus, 0x33, ffb::kFbcfg0ResHigh, 0, true, Board::kFfb2Plus},
    {"Elite3D M3", emu::Ffb::kAfb, 0, ffb::kFbcfg0ResStd, 0x07, true, Board::kAfb},
    {"Elite3D M6", emu::Ffb::kAfb, 0, ffb::kFbcfg0ResStd, 0x3f, true, Board::kAfb},
    {"Elite3D boot microcode", emu::Ffb::kAfb, 0, ffb::kFbcfg0ResStd, 0x07, false, Board::kAfb},
};
constexpr uint32_t kScrW = 800, kScrH = 600, kTW = 320, kTH = 200;
constexpr uint32_t kRefColor = 1u << 20, kRefZ = 4u << 20; // in g_vram, which the software pipe draws to
uint32_t g_prom_wid = 0;

fb::FbDev* open_card(const Model& m, uint32_t w = kScrW, uint32_t h = kScrH) {
    g_emu = emu::Ffb{};
    g_emu.kind = m.kind, g_emu.strap = m.strap, g_emu.fbcfg0 = m.fbcfg0, g_emu.floats = m.floats, g_emu.width = w, g_emu.height = h;
    g_emu.mem = reinterpret_cast<uint32_t*>(g_ap), g_emu.fifo = 41 + rnd(200);
    g_emu.error = [](const std::string& s) { check(false, "board: %s (%s)", s.c_str(), g_where.c_str()); };
    g_emu.open();
    if (m.kind == emu::Ffb::kAfb && m.ucode) { // afbinit loaded the microcode at boot
        g_emu.fem = m.floats, g_emu.reg[ffb::kRegAfbFem / 4] = m.floats, g_emu.ucode_running = true;
        for (uint32_t f = 0; f < 6; ++f)
            if (m.floats >> f & 1) g_emu.sram[f].assign(16, 0);
    }
    g_prom_wid = 1 + rnd(30);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) g_emu.px_set(0, y * 2048 + x, g_prom_wid << 24 | rnd(1u << 24));
    g_board_ring.capacity = abi::kRingCapacity, g_board_ring.mask = abi::kRingCapacity - 1;
    fb::FbDev* d = ffb::attach(g_board_ring, reinterpret_cast<uintptr_t>(g_ap), m.kind == emu::Ffb::kAfb, w, h, 0);
    d->mode_missing = on_missing;
    return d;
}

uint32_t x_of(uint32_t plane, uint32_t x, uint32_t y) { return g_emu.px(plane, y * 2048 + x) >> 24; }

// Board, capabilities, window ID, DAC
void test_probe(const Model& m) {
    g_where = std::string(m.name) + ", probe";
    fb::FbDev* d = open_card(m);
    const ffb::FfbDev& f = g_ffb;
    const bool afb = m.kind == emu::Ffb::kAfb, accel = !afb || m.ucode, std_res = m.fbcfg0 == ffb::kFbcfg0ResStd;
    check(f.kind == m.board, "%s: board %u", m.name, static_cast<uint32_t>(f.kind));
    check(!(f.caps & ffb::kCapDouble) == !g_emu.dbl() && !(f.caps & ffb::kCapZ) == !g_emu.zbuf() && !(f.caps & ffb::kCapStencil) == !afb &&
              !(f.caps & ffb::kCapFastFill) == !std_res && !(f.caps & ffb::kCapAccel) == !accel && !(f.caps & ffb::kCapFloats) == !(afb && m.ucode),
          "%s: capabilities %#x", m.name, f.caps);
    check(f.wid == g_prom_wid && f.pac2 == g_emu.pac2() && f.inv_cursor == (m.kind == emu::Ffb::kFfb1), "%s: window ID %u, PAC2 %d", m.name, f.wid, f.pac2);
    const uint32_t lut = (f.pac2 ? ffb::kDacPac2Apwlut : ffb::kDacPac1Apwlut) + f.wid;
    check(g_emu.dac[lut] == (f.pac2 ? ffb::kDacPac2WlutDepth : ffb::kDacPac1Wlut24Nt) && g_emu.shown(f.wid) == 0, "%s: window lookup %#x", m.name, g_emu.dac[lut]);
    check(!(g_emu.dac[ffb::kDacUctrl] & (ffb::kDacUctrlWmode | ffb::kDacUctrlOvEnab)) && (g_emu.dac[ffb::kDacTgen] & ffb::kDacTgenVide), "%s: combined mode, video on", m.name);
    check(g_emu.dac[0x10000u + ffb::kDacCurCtrl] == (f.inv_cursor ? 0u : 3u), "%s: cursor off", m.name);
    bool wid_ok = true;
    for (uint32_t y = 0; y < kScrH; y += 7)
        for (uint32_t x = 0; x < kScrW; x += 3) wid_ok &= x_of(0, x, y) == g_prom_wid && (!accel || !(f.caps & ffb::kCapDouble) || x_of(1, x, y) == g_prom_wid);
    check(wid_ok, "%s: the window ID in the X planes", m.name);
    check(!d->draw_tris == !accel && !d->hw_fill_rect == !accel && d->hw_set_scanout && d->hw_cursor_set, "%s: hooks", m.name);
    if (accel) {
        abi::PipeCaps caps{};
        d->pipe_caps(d, caps);
        const uint32_t fc = d->pipe_fmt_caps(d, PipeFmt::kX8B8G8R8Unorm);
        check(caps.stencil_bits == (afb ? 4u : 0u) && !caps.stencil_ops == !afb && (fc & abi::kFmtCapRender) && (fc & abi::kFmtCapBlend),
              "%s: stencil bits %u, render format caps %#x", m.name, caps.stencil_bits, fc);
    }
    check(d->fmt == abi::Fmt2d::kRgbx8888 && d->pitch == ffb::kPitch && d->fb_bytes == size_t{ffb::kPitch} * kScrH, "%s: screen format", m.name);
    if (afb && m.ucode) {
        check(f.afb_clut_ok, "%s: texture colour table", m.name);
        bool ramp = true;
        for (uint32_t i = 0; i < 256; ++i) ramp &= g_emu.clut[i] == i * 0x01010101u;
        check(ramp, "%s: colour table identity", m.name);
        std::vector<uint32_t> ops;
        for (const uint32_t o : g_emu.float_ops) ops.push_back(o >> 16);
        check(ops == std::vector<uint32_t>{0x6c, 0x6f, 0x05}, "%s: %zu float init commands", m.name, ops.size());
    }
    uint64_t sum = 0;
    for (uint32_t y = 0; y < kScrH; y += 7) sum += g_emu.px(0, y * 2048 + y) & 0xffffff;
    if (!accel) check(sum && !g_emu.rects && !g_emu.triangles, "%s: no raster operations", m.name);
}

// Sun's sequence with microcode of a real size: every float gets every word
void test_ucode(const Model& m) {
    g_where = std::string(m.name) + ", microcode";
    open_card(m);
    std::vector<uint32_t> w(272);
    for (uint32_t& v : w) v = rnd(~0u) ^ rnd(~0u) << 7;
    g_emu.fem = ffb::kFemBootOnly, g_emu.reg[ffb::kRegAfbFem / 4] = ffb::kFemBootOnly, g_emu.ucode_running = false, g_emu.float_ops.clear();
    g_ffb.caps |= ffb::kCapFloats;
    const bool ok = ffb::afb_upload_ucode(g_ffb, w.data(), static_cast<uint32_t>(w.size()));
    bool same = true;
    for (uint32_t f = 0; f < 6; ++f)
        if (m.floats >> f & 1) same &= g_emu.sram[f] == w;
    check(ok && same && g_emu.ucode_running && g_emu.fem == m.floats && !g_emu.stopped, "%s: microcode upload, FEM %#x", m.name, g_emu.fem);
    check(g_emu.float_ops.size() == 1 && g_emu.float_ops[0] == (0x05u << 16 | 1), "%s: the first float command", m.name);
}

// The engine word of a screen pixel value (kRgbx8888, the little-endian word 0xRRGGBBXX)
uint32_t rgb_of(uint32_t v) { return __builtin_bswap32(v) & 0xffffffu; }

// Every 2D hook against a model of the planes, the X planes untouched
void test_2d(const Model& m, uint32_t rounds) {
    g_where = std::string(m.name) + ", 2D";
    fb::FbDev* d = open_card(m);
    if (!d->hw_fill_rect) return;
    const bool dbl = g_ffb.caps & ffb::kCapDouble;
    std::vector<uint32_t> want[2];
    auto snap = [&] {
        for (uint32_t p = 0; p < 2; ++p) {
            want[p].resize(size_t{2048} * kScrH);
            for (size_t i = 0; i < want[p].size(); ++i) want[p][i] = g_emu.px(p, i);
        }
    };
    snap();
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t op = rnd(6), p = dbl ? rnd(2) : 0, sp = dbl && op == 1 ? rnd(2) : p;
        const uint64_t base = p ? ffb::kVramB : 0, sbase = sp ? ffb::kVramB : 0;
        const uint32_t w = op == 2 ? 8 * (1 + rnd(40)) : 1 + rnd(one_in(3) ? kScrW : 120), h = 1 + rnd(one_in(3) ? kScrH : 90);
        const uint32_t x = rnd(kScrW - w + 1), y = rnd(kScrH - h + 1), c = rnd(~0u), c2 = rnd(~0u);
        uint32_t sx = rnd(kScrW - w + 1), sy = rnd(kScrH - h + 1);
        if (op == 1 && one_in(2)) sx = x; // VSCROLL
        if (op == 1 && one_in(3)) sy = std::min(kScrH - h, y + rnd(5)), sx = std::min(kScrW - w, x + rnd(3));
        bool ok = false;
        std::vector<uint32_t> before = want[sp];
        auto put = [&](uint32_t px, uint32_t py, uint32_t v) { uint32_t& t = want[p][py * 2048 + px]; t = (t & 0xff000000u) | (v & 0xffffffu); };
        if (op == 0) {
            ok = d->hw_fill_rect(d, base, 2048, x, y, w, h, c);
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) put(x + i, y + j, rgb_of(c));
        } else if (op == 1) {
            ok = one_in(2) ? d->hw_blit_2d(d, base, sbase, 2048, x, y, sx, sy, w, h)
                           : d->hw_copy_area(d, fb::Area{base, ffb::kPitch, x, y}, fb::Area{sbase, ffb::kPitch, sx, sy}, w, h, 4);
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) put(x + i, y + j, before[(sy + j) * 2048 + sx + i]);
        } else if (op == 2) {
            std::vector<uint8_t> bits(w / 8 * h);
            for (uint8_t& b : bits) b = static_cast<uint8_t>(rnd(256));
            ok = d->hw_blit_mono1bpp(d, base, 2048, x, y, w, h, c, c2, bits.data(), bits.size());
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) put(x + i, y + j, rgb_of(bits[j * (w / 8) + i / 8] >> (7 - i % 8) & 1 ? c : c2));
        } else if (op == 3) {
            ok = d->hw_fill_area(d, fb::Area{base + uint64_t{y} * ffb::kPitch, ffb::kPitch, x, 0}, w, h, 4, c);
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) put(x + i, y + j, rgb_of(c));
        } else if (op == 4) {
            ok = d->hw_vram_clear(d, base + uint64_t{y} * ffb::kPitch, uint64_t{h} * ffb::kPitch);
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < kScrW; ++i) put(i, y + j, 0);
        } else { // surfaces the hooks have to decline
            ok = !d->hw_fill_rect(d, base, 1024, x, y, w, h, c) && !d->hw_fill_rect(d, base + 2, 2048, 0, 0, 4, 4, c) &&
                 !d->hw_fill_rect(d, base, 2048, kScrW - w + 1, y, w, h, c) && (dbl || !d->hw_fill_rect(d, ffb::kVramB, 2048, 0, 0, 4, 4, c));
        }
        d->hw_wait_idle(d);
        bool same = true;
        uint32_t bad = 0;
        for (uint32_t q = 0; q < 2 && same; ++q)
            for (uint32_t j = 0; j < kScrH && same; ++j)
                for (uint32_t i = 0; i < kScrW; ++i)
                    if (g_emu.px(q, j * 2048 + i) != want[q][j * 2048 + i]) {
                        same = false, bad = q << 31 | j << 12 | i;
                        break;
                    }
        check(ok && same, "%s: 2D hook %u, %ux%u at %u,%u (from %u,%u), plane %u from %u: differs at plane %u %u,%u", m.name, op, w, h, x, y, sx, sy, p, sp,
              bad >> 31, bad >> 12 & 0xfff, bad & 0xfff);
        if (!same) snap();
    }
    printf("%-24s 2D: %lu rectangles, %lu block fills, %lu page fills, %lu scrolls, %lu font rows\n", m.name, static_cast<unsigned long>(g_emu.rects),
           static_cast<unsigned long>(g_emu.block_fills), static_cast<unsigned long>(g_emu.page_fills), static_cast<unsigned long>(g_emu.scrolls),
           static_cast<unsigned long>(g_emu.font_rows));
}

void test_display(const Model& m) {
    g_where = std::string(m.name) + ", display";
    fb::FbDev* d = open_card(m);
    const bool dbl = g_ffb.caps & ffb::kCapDouble;
    check(d->hw_set_scanout(d, static_cast<uint32_t>(ffb::kVramB), false) == dbl && g_emu.shown(g_ffb.wid) == (dbl ? 1u : 0u), "%s: flip to B", m.name);
    check(d->hw_set_scanout(d, 0, false) && g_emu.shown(g_ffb.wid) == 0, "%s: flip to A", m.name);
    check(!d->hw_set_scanout(d, ffb::kPitch * 3, false), "%s: scanout of another offset", m.name);
    gpu::Vec<abi::DrmModeInfo> modes;
    d->hw_get_modes(d, modes);
    check(modes.size() == 1 && modes[0].width == kScrW && modes[0].height == kScrH && d->hw_set_mode(d, kScrW, kScrH, 32) && !d->hw_set_mode(d, 640, 480, 32),
          "%s: the boot mode", m.name);
    // cursor: colour 2 white, colour 1 black, transparent elsewhere
    std::vector<uint32_t> argb(64 * 64);
    for (uint32_t& v : argb) v = one_in(3) ? 0xffffffffu : one_in(2) ? 0xff000000u : 0;
    check(d->hw_cursor_set(d, argb.data(), 5, 7), "%s: cursor image", m.name);
    for (const int32_t at : {100, 3, -20}) {
        check(d->hw_cursor_move(d, at + 5, at + 7, true), "%s: cursor move", m.name);
        const uint32_t s = at < 0 ? static_cast<uint32_t>(-at) : 0u;
        bool same = true;
        for (uint32_t r = 0; r < 64; ++r)
            for (uint32_t k = 0; k < 64; ++k) {
                const uint32_t sr = r + s, sk = k + s;
                const uint32_t v = sr < 64 && sk < 64 ? argb[sr * 64 + sk] : 0u;
                const uint32_t p0 = g_emu.dac[0x10000u + r * 2 + k / 32] >> (31 - k % 32) & 1, p1 = g_emu.dac[0x10080u + r * 2 + k / 32] >> (31 - k % 32) & 1;
                same &= p0 == (v == 0xffffffffu) && p1 == (v != 0);
            }
        const uint32_t pos = g_emu.dac[0x10000u + ffb::kDacCurPos], want = at < 0 ? 0u : static_cast<uint32_t>(at) << 16 | static_cast<uint32_t>(at);
        check(same && pos == want && g_emu.dac[0x10000u + ffb::kDacCurCtrl] == (g_ffb.inv_cursor ? 3u : 0u), "%s: cursor at %d", m.name, at);
    }
    check(d->hw_cursor_move(d, 0, 0, false) && g_emu.dac[0x10000u + ffb::kDacCurCtrl] == (g_ffb.inv_cursor ? 0u : 3u), "%s: cursor hidden", m.name);
}

struct Triangles {
    std::vector<float> data;
    fb::tnl::Batch b;
};
float grid(float lo, float hi) { return std::floor(frnd(lo, hi) * 16) / 16 + 1.0f / 32; } // off the pixel centres

struct FogParam {
    bool on = false;
    float start = 0, end = 1;
};
// Fog factor of glOrtho(-1, 1, -1, 1, -1, 1) at window depth z: eye distance 2z - 1
uint32_t fog_factor(const FogParam& f, float z) {
    const float c = 2 * z - 1, v = std::clamp((f.end - c) / (f.end - f.start), 0.0f, 1.0f);
    return static_cast<uint32_t>(v * 255 + 0.5f);
}

void random_triangles(Triangles& t, uint32_t n, bool flat, const FogParam& fog) {
    t.b = {}, t.b.stride = 6, t.b.verts = n * 3;
    t.data.assign(size_t{t.b.verts} * t.b.stride, 0);
    for (uint32_t i = 0; i < n; ++i) {
        const float cx = frnd(0, kTW), cy = frnd(0, kTH), size = n > 100 ? frnd(3, 30) : one_in(8) ? 600 : frnd(5, 120);
        const float zc = fog.on ? frnd(0.6f, 0.9f) : frnd(0.1f, 0.9f);
        const uint32_t provoking = rnd(~0u) ^ rnd(~0u) << 9;
        for (uint32_t k = 0; k < 3; ++k) {
            fb::tnl::Vertex v;
            v.x = grid(cx - size, cx + size), v.y = grid(cy - size, cy + size);
            v.z = std::clamp(zc + frnd(-0.05f, 0.05f), fog.on ? 0.55f : 0.0f, fog.on ? 0.95f : 1.0f), v.rhw = 1.0f;
            v.argb = flat ? provoking : rnd(~0u) ^ rnd(~0u) << 9; // the T&L layer gives flat triangles the provoking colour
            v.spec = fog.on ? fog_factor(fog, v.z) << 24 : 0u;
            memcpy(&t.data[size_t{i * 3 + k} * t.b.stride], &v, sizeof(v));
        }
    }
    t.b.data = t.data.data();
}

// Red, green and blue of a target pixel: the board's engine word, the software's colour format
uint32_t board_rgb(const ffb::Spot& at, uint32_t x, uint32_t y) {
    const uint32_t v = g_emu.px(at.plane, (at.y + y) * 2048 + at.x + x);
    return (v & 0xff) << 16 | (v & 0xff00) | (v >> 16 & 0xff);
}
uint32_t ref_rgb(PipeFmt f, uint32_t x, uint32_t y) {
    uint32_t v;
    memcpy(&v, reinterpret_cast<const uint8_t*>(g_vram.data()) + kRefColor + (size_t{y} * kTW + x) * 4, 4);
    (void)f;
    return v & 0xffffffu; // the software draws B8G8R8A8
}
uint32_t ref_zs(uint32_t x, uint32_t y) {
    uint32_t v;
    memcpy(&v, reinterpret_cast<const uint8_t*>(g_vram.data()) + kRefZ + (size_t{y} * kTW + x) * 4, 4);
    return v;
}
uint32_t distance(uint32_t a, uint32_t b) {
    uint32_t d = 0;
    for (uint32_t s = 0; s < 24; s += 8) d = std::max(d, static_cast<uint32_t>(std::abs(static_cast<int>(a >> s & 255) - static_cast<int>(b >> s & 255))));
    return d;
}

P::State* new_state(P::Fixed& f) {
    auto* s = new P::State;
    s->ff = &f;
    return s;
}

// The colour step the board and the software round alike
float step(uint32_t n = 256) { return static_cast<float>(rnd(n)) / 255.0f; }

struct Totals {
    uint64_t scenes = 0, drawn = 0, differ = 0;
};

void test_pictures(const Model& m, uint32_t rounds) {
    fb::FbDev* d = open_card(m);
    if (!d->draw_tris) return;
    const bool afb = m.kind == emu::Ffb::kAfb, zbuf = g_ffb.caps & ffb::kCapZ, dbl = g_ffb.caps & ffb::kCapDouble;
    abi::PipeCaps caps{};
    d->pipe_caps(d, caps);
    Totals t;
    auto f = std::make_unique<P::Fixed>();
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = std::string(m.name) + ", scene " + std::to_string(round);
        *f = {};
        std::unique_ptr<P::State> st(new_state(*f));
        const PipeFmt cf = PipeFmt::kX8B8G8R8Unorm;
        const ffb::Spot at{dbl ? rnd(2) : 0u, rnd(kScrW - kTW + 1), rnd(kScrH - kTH + 1)};
        P::Surface& col = st->color[0];
        st->ncolor = 1, col.fmt = cf, col.width = col.tex_width = kTW, col.height = col.tex_height = kTH, col.pitch = ffb::kPitch;
        col.mem = {(at.plane ? ffb::kVramB : 0u) + uint64_t{at.y} * ffb::kPitch + at.x * 4u, uint64_t{ffb::kPitch} * kTH};
        const bool depth = zbuf && rnd(4);
        if (depth) {
            st->zs = col, st->zs.fmt = PipeFmt::kZ24UnormS8Uint, st->zs.mem = {ffb::kVramB * 2, 4096};
        }
        st->vp = {0, 0, static_cast<float>(kTW), static_cast<float>(kTH), 0, 1};
        // the software's own buffers in g_vram
        auto ref_state = [&] {
            auto r = std::make_unique<P::State>(*st);
            r->color[0].fmt = PipeFmt::kB8G8R8A8Unorm, r->color[0].pitch = kTW * 4, r->color[0].mem = {kRefColor, uint64_t{kTW} * 4 * kTH};
            if (depth) r->zs.pitch = kTW * 4, r->zs.mem = {kRefZ, uint64_t{kTW} * 4 * kTH};
            return r;
        };

        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        for (int i = 0; i < 4; ++i) c.color[i] = step();
        c.depth = frnd(0.4f, 1), c.stencil = static_cast<uint8_t>(rnd(8));
        bool ok = d->pipe_clear(d, *st, c);
        card_clear(nullptr, *ref_state(), c);
        if (one_in(3)) {
            c.mask &= ~abi::kPipeClearNoMasks, c.color[1] = step(), c.depth = frnd(0.4f, 1), c.stencil = static_cast<uint8_t>(rnd(8));
            st->scissor_en = true, st->scissor = {rnd(kTW - 20), rnd(kTH - 20), 20 + rnd(200), 20 + rnd(150)};
            st->blend[0].color_mask = static_cast<uint8_t>(rnd(16)), st->ds.depth_write = rnd(2), st->ds.front.writemask = static_cast<uint8_t>(rnd(16));
            g_notes.clear();
            ok &= d->pipe_clear(d, *st, c);
            card_clear(nullptr, *ref_state(), c);
            st->blend[0].color_mask = 15, st->ds.front.writemask = 255, st->scissor_en = false;
        }

        if (rnd(2)) st->rs.flags |= abi::kPipeRsFlatShade;
        const bool flat = st->rs.flags & abi::kPipeRsFlatShade;
        FogParam fog;
        if (afb && one_in(3)) {
            fog.on = true, fog.start = frnd(0, 0.1f), fog.end = frnd(0.9f, 3);
            f->fog = abi::PipeFog::kLinear, f->fog_start = fog.start, f->fog_end = fog.end;
            for (int i = 0; i < 3; ++i) f->fog_color[i] = step();
            f->projection.m[10] = -1;
        }
        P::Blend& b = st->blend[0];
        bool konst = false;
        if (one_in(4) && !fog.on) { // logic operations turn the rounding of the fog into any colour
            b.logic = true, b.logic_op = static_cast<abi::PipeLogicOp>(rnd(16));
        } else if (rnd(2)) {
            auto pick = [&](bool allow_const) {
                uint32_t i;
                do i = rnd(15);
                while (!(caps.blend_src >> i & 1) || (!allow_const && (static_cast<PipeBlendFactor>(i) == PipeBlendFactor::kConstAlpha ||
                                                                       static_cast<PipeBlendFactor>(i) == PipeBlendFactor::kOneMinusConstAlpha)));
                return static_cast<PipeBlendFactor>(i);
            };
            auto alpha_based = [](PipeBlendFactor x) { return x == PipeBlendFactor::kSrcAlpha || x == PipeBlendFactor::kOneMinusSrcAlpha; };
            auto is_const = [](PipeBlendFactor x) { return x == PipeBlendFactor::kConstAlpha || x == PipeBlendFactor::kOneMinusConstAlpha; };
            b.enable = true, b.src_rgb = pick(true), b.dst_rgb = pick(!alpha_based(b.src_rgb));
            if (is_const(b.src_rgb) && alpha_based(b.dst_rgb)) b.dst_rgb = PipeBlendFactor::kOne;
            konst = is_const(b.src_rgb) || is_const(b.dst_rgb);
            b.src_a = b.src_rgb, b.dst_a = b.dst_rgb;
            st->blend_color[3] = step();
        }
        if (one_in(4)) b.color_mask = static_cast<uint8_t>(rnd(16));
        uint32_t aref = 0;
        if (afb && !konst && one_in(3)) {
            f->alpha_func = static_cast<PipeCompare>(rnd(8));
            aref = f->alpha_func == PipeCompare::kEqual || f->alpha_func == PipeCompare::kNotEqual ? rnd(2) * 255 : rnd(256);
            f->alpha_ref = static_cast<float>(aref) / 255;
        }
        uint32_t tris = one_in(6) ? 512 : 1 + rnd(12);
        if (depth) {
            st->ds.depth_test = rnd(4), st->ds.depth_write = rnd(3), st->ds.depth_func = rnd(2) ? PipeCompare::kLessEqual : static_cast<PipeCompare>(rnd(8));
            if (afb && rnd(2) && st->ds.depth_func != PipeCompare::kNever) {
                P::Stencil& s = st->ds.front;
                auto op = [&] {
                    uint32_t i;
                    do i = rnd(8);
                    while (!(caps.stencil_ops >> i & 1));
                    return static_cast<PipeStencilOp>(i);
                };
                st->ds.stencil = true, s.func = static_cast<PipeCompare>(rnd(8)), s.fail = op(), s.zfail = op(), s.zpass = op();
                s.ref = static_cast<uint8_t>(rnd(16)), s.mask = static_cast<uint8_t>(one_in(3) ? 0xff : rnd(16));
                s.writemask = static_cast<uint8_t>(one_in(3) ? 0xff : rnd(16));
                // 4 stencil bits: values stay below 16 for the software's 8
                bool grows = false, inverts = false;
                for (const PipeStencilOp o : {s.fail, s.zfail, s.zpass}) grows |= o == PipeStencilOp::kIncrSat, inverts |= o == PipeStencilOp::kInvert;
                if (inverts) s.mask &= 0xf, s.writemask &= 0xf;
                if (grows) tris = std::min(tris, 7u), s.writemask |= 0xf; // a partial mask makes 15 + 1 differ from 4-bit saturation
                st->ds.back = s;
            }
        }
        if (one_in(3)) st->scissor_en = true, st->scissor = {rnd(kTW), rnd(kTH), 1 + rnd(kTW), 1 + rnd(kTH)};

        Triangles tri;
        random_triangles(tri, tris, flat, fog);
        g_notes.clear();
        const bool twice = depth && st->ds.depth_func == PipeCompare::kEqual;
        if (twice) st->ds.depth_func = PipeCompare::kAlways;
        ok &= d->draw_tris(d, *st, tri.b);
        if (twice) st->ds.depth_func = PipeCompare::kEqual, ok &= d->draw_tris(d, *st, tri.b);
        check(ok, "%s: draw: %s", g_where.c_str(), d->pipe_reason ? d->pipe_reason : "");
        for (const std::string& n : g_notes) check(false, "%s: %s reported missing", g_where.c_str(), n.c_str());
        // the board compares alpha in 8 bits: thresholds between two steps make the software do the same
        if (f->alpha_func != PipeCompare::kAlways && f->alpha_func != PipeCompare::kNever) {
            if (f->alpha_func == PipeCompare::kEqual) f->alpha_func = aref ? PipeCompare::kGreaterEqual : PipeCompare::kLessEqual;
            if (f->alpha_func == PipeCompare::kNotEqual) f->alpha_func = aref ? PipeCompare::kLess : PipeCompare::kGreater;
            const bool below = f->alpha_func == PipeCompare::kLess || f->alpha_func == PipeCompare::kGreaterEqual;
            f->alpha_ref = (static_cast<float>(aref) + (below ? -0.5f : 0.5f)) / 255;
        }
        {
            auto r = ref_state();
            if (twice) r->ds.depth_func = PipeCompare::kAlways;
            card_draw(nullptr, *r, tri.b);
            if (twice) r->ds.depth_func = PipeCompare::kEqual, card_draw(nullptr, *r, tri.b);
        }
        d->hw_wait_idle(d);

        uint64_t differ = 0, drawn = 0;
        uint32_t worst = 0, wx = 0, wy = 0;
        const uint32_t tol = (b.logic && !b.enable ? 1u : 3u) * (b.enable ? 2u : 1u) + (fog.on ? 8u : 0u);
        const uint32_t bg = ref_rgb(cf, 0, 0), zbg = depth ? ref_zs(0, 0) : 0;
        for (uint32_t y = 0; y < kTH; ++y)
            for (uint32_t x = 0; x < kTW; ++x) {
                const uint32_t a = board_rgb(at, x, y), r = ref_rgb(cf, x, y);
                bool bad = distance(a, r) > tol;
                drawn += r != bg;
                if (depth) {
                    const uint32_t zr = ref_zs(x, y), zb = g_emu.z_at(at.x + x, at.y + y) >> 4, yb = g_emu.y_at(at.x + x, at.y + y);
                    drawn += zr != zbg && r == bg;
                    bad |= static_cast<uint32_t>(std::abs(static_cast<int>(zb) - static_cast<int>(zr & 0xffffff))) > 16 || (afb && yb != zr >> 24);
                }
                bad |= x_of(at.plane, at.x + x, at.y + y) != g_ffb.wid;
                if (bad) ++differ, worst = std::max(worst, distance(a, r)), wx = x, wy = y;
            }
        ++t.scenes, t.drawn += drawn, t.differ += differ;
        if (!check(differ <= 12 + drawn / 200, "%s: %lu of %lu pixels differ, by up to %u (%u, %u), tolerance %u", g_where.c_str(), static_cast<unsigned long>(differ),
                   static_cast<unsigned long>(drawn), worst, wx, wy, tol) &&
            g_fail < 12) {
            printf("  board %06x software %06x, depth %07x %06x stencil %u %u; flat %d fog %d alpha %u blend %d %u %u logic %d %u mask %x depth %d %d %d %u stencil %d "
                   "tris %u at %u %u,%u fmt %u scissor %d %u,%u %ux%u stipple %d\n",
                   board_rgb(at, wx, wy), ref_rgb(cf, wx, wy), g_emu.z_at(at.x + wx, at.y + wy), depth ? ref_zs(wx, wy) & 0xffffff : 0, g_emu.y_at(at.x + wx, at.y + wy),
                   depth ? ref_zs(wx, wy) >> 24 : 0, flat, fog.on, static_cast<uint32_t>(f->alpha_func), b.enable, static_cast<uint32_t>(b.src_rgb),
                   static_cast<uint32_t>(b.dst_rgb), b.logic, static_cast<uint32_t>(b.logic_op), b.color_mask, depth, st->ds.depth_test, st->ds.depth_write,
                   static_cast<uint32_t>(st->ds.depth_func), st->ds.stencil, tri.b.verts / 3, at.plane, at.x, at.y,
                   static_cast<uint32_t>(cf), st->scissor_en, st->scissor.x, st->scissor.y, st->scissor.w, st->scissor.h,
                   !!(st->rs.flags & abi::kPipeRsPolyStipple));
            const P::Stencil& k = st->ds.front;
            if (st->ds.stencil)
                printf("  stencil func %u ops %u %u %u ref %u mask %x writemask %x, clear %u\n", static_cast<uint32_t>(k.func), static_cast<uint32_t>(k.fail),
                       static_cast<uint32_t>(k.zfail), static_cast<uint32_t>(k.zpass), k.ref, k.mask, k.writemask, c.stencil);
        }
    }
    printf("%-24s %lu scenes, %lu pixels drawn, %lu differ; %lu triangles, %lu rectangles, %lu block fills, %lu page fills\n", m.name,
           static_cast<unsigned long>(t.scenes), static_cast<unsigned long>(t.drawn), static_cast<unsigned long>(t.differ),
           static_cast<unsigned long>(g_emu.triangles), static_cast<unsigned long>(g_emu.rects), static_cast<unsigned long>(g_emu.block_fills),
           static_cast<unsigned long>(g_emu.page_fills));
}

// The polygon stipple in window rows from the top or the bottom, at any target position (the software pipe has none)
void test_stipple(const Model& m, uint32_t rounds) {
    fb::FbDev* d = open_card(m);
    if (!d->draw_tris) return;
    const bool dbl = g_ffb.caps & ffb::kCapDouble;
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    Triangles tri;
    random_triangles(tri, 1, true, {});
    const float kAt[3][2] = {{-1, -1}, {3 * kTW, -1}, {-1, 3 * kTH}};
    for (uint32_t i = 0; i < 3; ++i) memcpy(&tri.data[i * 6], kAt[i], 8), reinterpret_cast<fb::tnl::Vertex*>(&tri.data[i * 6])->argb = 0xffffffff;
    for (uint32_t n = 0; n < rounds; ++n) {
        g_where = std::string(m.name) + ", stipple " + std::to_string(n);
        const ffb::Spot at{dbl ? rnd(2) : 0u, rnd(kScrW - kTW + 1), rnd(kScrH - kTH + 1)};
        P::Surface& col = st->color[0];
        st->ncolor = 1, col.fmt = PipeFmt::kX8B8G8R8Unorm, col.width = col.tex_width = kTW, col.height = col.tex_height = kTH, col.pitch = ffb::kPitch;
        col.mem = {(at.plane ? ffb::kVramB : 0u) + uint64_t{at.y} * ffb::kPitch + at.x * 4u, uint64_t{ffb::kPitch} * kTH};
        const bool up = rnd(2);
        st->rs.flags = abi::kPipeRsPolyStipple | (up ? abi::kPipeRsFragCoordLowerLeft : 0u);
        for (uint32_t& r : st->rs.poly_stipple) r = rnd(~0u) ^ rnd(~0u) << 5;
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
        g_notes.clear();
        const bool ok = d->pipe_clear(d, *st, c) && d->draw_tris(d, *st, tri.b);
        d->hw_wait_idle(d);
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < kTH; ++y)
            for (uint32_t x = 0; x < kTW; ++x) {
                const uint32_t row = up ? kTH - 1 - y : y;
                wrong += (board_rgb(at, x, y) == 0xffffff) != (st->rs.poly_stipple[row & 31] >> (31 - (x & 31)) & 1);
            }
        check(ok && g_notes.empty() && !wrong, "%s: %u pixels of the pattern wrong, target %u %u,%u, from the %s", g_where.c_str(), wrong, at.plane, at.x, at.y,
              up ? "bottom" : "top");
    }
}

// What the boards lack is noted once and drawn by the nearest mode
// gpu-srv's BOs: plane B for one screen-pitch colour buffer, depth from the GPU-only range of plane C, the rest refused
void test_place(const Model& m) {
    g_where = std::string(m.name) + ", placement";
    fb::FbDev* d = open_card(m);
    const ffb::FfbDev& f = g_ffb;
    const bool dbl = (f.caps & ffb::kCapDouble) && ffb::accel(f);
    check(d->hw_bo_place && d->hw_bo_unplace && d->vram_bytes == ((f.caps & ffb::kCapDouble) ? ffb::kVramB : 0u) + d->fb_bytes &&
              ffb::kOffDfb24 + d->vram_bytes <= ffb::kApertureBytes, "%s: placement hooks, vram_bytes %#llx", m.name,
          static_cast<unsigned long long>(d->vram_bytes));
    fb::BoPlace q;
    q.kind = fb::BoKind::kColor, q.width = kScrW, q.height = kScrH, q.pitch = ffb::kPitch, q.bytes = d->fb_bytes, q.scanout = true;
    uint64_t off = 0, off2 = 0;
    const bool placed = d->hw_bo_place(d, q, off);
    check(placed == dbl && (!placed || off == ffb::kVramB), "%s: a screen-size colour buffer in plane B: %d", m.name, placed);
    check(!d->hw_bo_place(d, q, off2), "%s: a second one goes to system memory", m.name);
    if (placed) {
        d->hw_bo_unplace(d, off, q.bytes);
        fb::BoPlace small = q;
        small.width = 64, small.height = 64, small.bytes = uint64_t{ffb::kPitch} * 64, small.scanout = false;
        check(d->hw_bo_place(d, small, off2) && off2 == ffb::kVramB, "%s: plane B again after the release, for a smaller window", m.name);
        d->hw_bo_unplace(d, off2, small.bytes);
    }
    fb::BoPlace other = q;
    other.pitch = kScrW * 4;
    check(!d->hw_bo_place(d, other, off2), "%s: another pitch refused", m.name);
    other = q, other.width = kScrW + 1;
    check(!d->hw_bo_place(d, other, off2), "%s: wider than the screen refused", m.name);
    for (const fb::BoKind k : {fb::BoKind::kDepth, fb::BoKind::kTexture, fb::BoKind::kLinear}) {
        other = q, other.kind = k;
        check(!d->hw_bo_place(d, other, off2), "%s: kind %u refused", m.name, static_cast<uint32_t>(k));
    }
    if (placed) check(d->hw_bo_place(d, q, off) && off == ffb::kVramB, "%s: free after the refusals", m.name), d->hw_bo_unplace(d, off, q.bytes);

    const bool zs = ffb::accel(f) && (f.caps & ffb::kCapZ);
    check(d->zs_high == zs && (!zs || (d->high_start == ffb::kVramC && d->high_end == ffb::kVramC + d->fb_bytes &&
                                       d->high_start >= d->vram_bytes && d->high_write && d->high_read)),
          "%s: depth from plane C %d", m.name, d->zs_high);
    if (!zs) return;
    const bool afb = m.kind == emu::Ffb::kAfb;
    const uint32_t zmask = afb ? ~0u : 0x0fffffffu; // Y only with the stencil planes
    std::fill(g_emu.c.begin(), g_emu.c.end(), 0xa5a5a5a5u);
    check(d->high_write(d, ffb::kVramC + uint64_t{ffb::kPitch} * 10, nullptr, ffb::kPitch * 5), "%s: rows 10..14 cleared", m.name);
    bool rows = true;
    for (uint32_t y = 0; y < kScrH; ++y)
        for (uint32_t x = 0; x < kScrW; x += 5) rows &= (g_emu.c[y * 2048 + x] & zmask) == (y >= 10 && y < 15 ? 0u : 0xa5a5a5a5u & zmask);
    check(rows, "%s: only those rows of plane C", m.name);
    check(d->high_write(d, ffb::kVramC, nullptr, static_cast<uint32_t>(d->fb_bytes)), "%s: a screen-size depth buffer cleared", m.name);
    bool all = true;
    for (uint32_t y = 0; y < kScrH; ++y)
        for (uint32_t x = 0; x < kScrW; ++x) all &= (g_emu.c[y * 2048 + x] & zmask) == 0;
    check(all, "%s: Z%s zero", m.name, afb ? " and Y" : "");
    uint32_t data[4]{};
    check(!d->high_write(d, ffb::kVramC, data, sizeof(data)) && !d->high_read(d, ffb::kVramC, data, sizeof(data)),
          "%s: no CPU view of plane C", m.name);
    check(!d->high_write(d, ffb::kVramC + d->fb_bytes - 4096, nullptr, 8192), "%s: past the plane refused", m.name);
}

void test_notes(const Model& m) {
    g_where = std::string(m.name) + ", notes";
    fb::FbDev* d = open_card(m);
    if (!d->draw_tris) return;
    const bool afb = m.kind == emu::Ffb::kAfb;
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    P::Surface& col = st->color[0];
    st->ncolor = 1, col.fmt = PipeFmt::kX8B8G8R8Unorm, col.width = col.tex_width = kTW, col.height = col.tex_height = kTH, col.pitch = ffb::kPitch;
    col.mem = {0, uint64_t{ffb::kPitch} * kTH};
    st->vp = {0, 0, static_cast<float>(kTW), static_cast<float>(kTH), 0, 1};
    Triangles tri;
    random_triangles(tri, 4, false, {});
    auto expect = [&](const char* what, const char* note) {
        g_notes.clear();
        const bool ok = d->draw_tris(d, *st, tri.b);
        check(ok && g_notes.count(note), "%s: %s noted (%zu notes)", m.name, what, g_notes.size());
    };
    f->alpha_func = PipeCompare::kLess;
    if (!afb) expect("alpha test", "alpha test (Creator)");
    f->alpha_func = PipeCompare::kAlways, f->fog = abi::PipeFog::kLinear;
    if (!afb) expect("fog", "fog (Creator)");
    if (afb) f->frag_flags = abi::kPipeFragFogCoord, expect("fog coordinates", "fog coordinates (depth cue of window Z)"), f->frag_flags = 0;
    f->fog = abi::PipeFog::kOff;
    st->blend[0].enable = true, st->blend[0].src_rgb = PipeBlendFactor::kDstColor, st->blend[0].dst_rgb = PipeBlendFactor::kZero;
    expect("blend factor", "blend factor or equation");
    st->blend[0].src_rgb = PipeBlendFactor::kOne, st->blend[0].eq_rgb = abi::PipeBlendEq::kSubtract;
    expect("blend equation", "blend factor or equation");
    st->blend[0] = {};
    if (afb) {
        st->zs = col, st->zs.fmt = PipeFmt::kZ24UnormS8Uint, st->zs.mem = {ffb::kVramB * 2, 4096}, st->ds.stencil = true;
        st->ds.front.zpass = PipeStencilOp::kIncrWrap, st->ds.back = st->ds.front;
        expect("stencil wrap", "stencil increment with wrap (saturating)");
        st->ds.front.zpass = PipeStencilOp::kKeep, st->ds.back = st->ds.front, st->ds.back.func = PipeCompare::kLess;
        expect("two-sided stencil", "two-sided stencil (front state)");
    } else if (g_ffb.caps & ffb::kCapZ) {
        st->zs = col, st->zs.fmt = PipeFmt::kZ24UnormS8Uint, st->zs.mem = {ffb::kVramB * 2, 4096}, st->ds.stencil = true;
        expect("stencil", "stencil test (Creator: no stencil planes)");
    }
    st->zs = {}, st->ds = {};
    f->frag_flags = abi::kPipeFragColorSum;
    expect("secondary colour", "secondary colour (added per vertex)");
    f->frag_flags = 0;
    // targets the board cannot draw to
    for (const PipeFmt f : {PipeFmt::kB5G6R5Unorm, PipeFmt::kB8G8R8A8Unorm, PipeFmt::kR8G8B8A8Unorm}) { // layouts the engine does not write
        st->color[0].fmt = f;
        check(!d->draw_tris(d, *st, tri.b) && d->pipe_reason && !(d->pipe_fmt_caps(d, f) & abi::kFmtCapRender), "%s: target format %u declined", m.name,
              static_cast<uint32_t>(f));
    }
    st->color[0].fmt = PipeFmt::kX8B8G8R8Unorm, st->color[0].pitch = kTW * 4;
    check(!d->draw_tris(d, *st, tri.b) && d->pipe_reason, "%s: linear target declined", m.name);
    if (!(g_ffb.caps & ffb::kCapZ)) {
        st->color[0].pitch = ffb::kPitch, st->zs = st->color[0], st->zs.fmt = PipeFmt::kZ24UnormS8Uint;
        check(!d->draw_tris(d, *st, tri.b) && d->pipe_reason && !d->pipe_fmt_caps(d, PipeFmt::kZ24UnormS8Uint), "%s: depth without Z planes declined", m.name);
    }
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 200;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    g_ap = static_cast<uint8_t*>(mmap(nullptr, ffb::kApertureBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
    if (g_ap == MAP_FAILED) return printf("no aperture\n"), 1;
    const char* only = argc > 3 ? argv[3] : nullptr; // boards whose name has this
    for (const Model& m : kModels) {
        if (only && !strstr(m.name, only)) continue;
        test_probe(m);
        if (m.kind == emu::Ffb::kAfb && m.ucode) test_ucode(m);
        test_display(m);
        test_notes(m);
        test_place(m);
        test_2d(m, rounds);
        test_stipple(m, 16);
        test_pictures(m, rounds);
    }
    printf("FFB TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0); // the shader cache of card_draw stays
}
