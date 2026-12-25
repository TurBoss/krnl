// Host test of the GLINT driver: the logical command DMA it sends to a model of the Gamma with one or two MX gives the
// picture the software pipe draws from the same state and triangles; mode setting and the RGB640 against the
// registers, fills and copies in the interleaved aperture of two MX; the Delta with a 500TX or 300SX and both alone
// through the input FIFO: modes, 2D and 3D, the host's triangle setup against the Delta's
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/3dlabs-common/glint.cc"
#include "drivers/3dlabs-glint/driver.cc"
#include "drivers/3dlabs-glint/gl_display.cc"
#include "drivers/3dlabs-glint/gl_2d.cc"
#include "drivers/3dlabs-glint/gl_3d.cc"
namespace fb { using namespace gl; }
#include "drivers/3dlabs-common/setup.h"
#include "drivers/3dlabs-glint/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;
constexpr uint32_t kBusPa = 0x10000000, kSlots = 8;
static std::vector<uint8_t> g_bus(kSlots * 65536 + fb::gl::kPageTableEntries * 4); // slots and page table

namespace fb::glint {
uint32_t r32(uintptr_t, uint32_t off) { return g_emu.read(off); }
void w32(uintptr_t, uint32_t off, uint32_t v) { g_emu.write(off, v); }
} // namespace fb::glint

namespace {

using fb::g_gl;
namespace GL = fb::gl;

constexpr uint32_t kVram = 16u << 20, kLb = 8u << 20;

// The local buffer through the model: the card has no CPU view of it, the test reads what the engine wrote
bool model_tex_read(fb::FbDev* self, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                    void* out) {
    const GL::GlDev* d = GL::dev_of(self);
    uint32_t base;
    if (layer || !GL::lb_addr(d, t.mem.vram, base)) return false;
    auto* o = static_cast<uint8_t*>(out);
    if (t.driver_zs) {
        const uint32_t pitch = GL::eng_pitch(d, t.width), n = P::fmt_info(t.fmt).bytes;
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const uint32_t row = y + j, k = d->nmx == 2 ? row & 1 : 0, lr = d->nmx == 2 ? row >> 1 : row;
                const uint32_t v = static_cast<uint32_t>(g_emu.mx[k].lb.at(base + size_t{lr} * pitch + x + i));
                memcpy(o + (size_t{j} * w + i) * n, &v, n);
            }
        return true;
    }
    if (!t.driver_layout || level >= t.levels) return false;
    const uint32_t lw = std::max(t.width >> level, 1u);
    base += static_cast<uint32_t>(GL::level_texels(t, level));
    for (uint32_t k = 0; k < d->nmx; ++k) // every MX holds the texture
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const uint32_t v = static_cast<uint32_t>(g_emu.mx[k].lb.at(base + size_t{y + j} * lw + x + i));
                if (k) {
                    uint32_t first;
                    memcpy(&first, o + (size_t{j} * w + i) * 4, 4);
                    if (first != v) return false;
                } else {
                    memcpy(o + (size_t{j} * w + i) * 4, &v, 4);
                }
            }
    return true;
}

std::string card_name(uint32_t nmx) { return nmx == 2 ? "Gamma + 2 MX" : "Gamma + MX"; }

// Boards without a Gamma: the input FIFO, one rasterizer, an RGB640
struct Board {
    GL::Front front;
    GL::Raster raster;
    const char* name;
};
constexpr Board kBoards[] = {
    {GL::Front::kDelta, GL::Raster::k500tx, "Delta + 500TX"},
    {GL::Front::kDelta, GL::Raster::k300sx, "Delta + 300SX"},
    {GL::Front::kNone, GL::Raster::k500tx, "500TX"},
    {GL::Front::kNone, GL::Raster::k300sx, "300SX"},
};

// Hashes of what the card holds at each finish of the rig, for drawing the same scenes on two boards
std::vector<uint64_t> g_frames;
bool g_record = false;
uint64_t card_hash() {
    uint64_t h = 1469598103934665603ull, w;
    for (size_t i = 0; i + 8 <= g_emu.vram.size(); i += 8) memcpy(&w, &g_emu.vram[i], 8), h = (h ^ w) * 1099511628211ull;
    for (const uint64_t p : g_emu.mx[0].lb) h = (h ^ p) * 1099511628211ull;
    return h;
}

// GLINT_DBG=<scene>,x,y: the model prints what it draws at that pixel of the scene
void debug_pixel() {
    if (const char* e = getenv("GLINT_DBG")) { // scene,x,y
        static std::string scene;
        static int dx, dy;
        char buf[64];
        if (sscanf(e, "%63[^,],%d,%d", buf, &dx, &dy) == 3) scene = std::string("scene ") + buf;
        g_emu.dbg = [](int x, int y) { return x == dx && y == dy && g_where.size() >= scene.size() && g_where.compare(g_where.size() - scene.size(), scene.size(), scene) == 0; };
    }
}

void open_board(const Board& bd, GL::Dac dac = GL::Dac::kRgb640) {
    g_emu = emu::Card{};
    g_emu.open(1, kVram, kLb, bd.front, bd.raster);
    g_emu.set_dac(dac);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    debug_pixel();
    GL::GlDev& d = g_gl;
    d = GL::GlDev{};
    d.front = bd.front, d.raster = bd.raster;
    d.nmx = 1, d.mmio = 0x1000, d.vram = g_emu.vram.data(), d.fb_bytes = kVram;
    if (bd.raster == GL::Raster::k300sx) d.sx_cpp = fb::sx_cpp_of(g_emu.mx[0].ctl[GL::kFbModeSel / 4]);
    GL::setup_fifo(&d), GL::lb_probe(&d);
    check(d.lb_bytes == kLb && d.lb_z24, "%s: local buffer of %lu bytes", bd.name, static_cast<unsigned long>(d.lb_bytes));
    d.ring.on_reset = [](fb::glint::Ring&, bool, uint64_t hung) { check(false, "%s: engine reset after batch %u", g_where.c_str(), static_cast<uint32_t>(hung)); };
    d.dac = GL::dac_probe(&d);
    check(d.dac == dac, "%s: %s found as %s", bd.name, GL::dac_name(dac), GL::dac_name(d.dac));
    fb::FbDev& b = d.base;
    b.name = "3dlabs-glint", b.hw_present = b.hw_2d_accel = true;
    b.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), b.vram_bytes = kVram;
    b.width = kW, b.height = kH, b.pitch = kW * 4, b.mode_missing = on_missing;
    b.depths = fb::kDepth8 | fb::kDepth15 | fb::kDepth16 | fb::kDepth32, b.hw_set_mode = GL::gl_hw_set_mode;
    (void)b.set_depth(32);
    b.hw_flush = GL::gl_hw_flush, b.hw_wait_idle = GL::gl_wait_idle;
    GL::emit_reset(&d), GL::gl_init_2d(b), GL::gl_init_pipe(b);
    check(b.high_start == kVram && b.high_end == kVram + kLb && b.zs_high && b.high_write && !b.pipe_tex_size, "%s: local buffer, no textures", bd.name);
    b.pipe_tex_read = model_tex_read; // depth through the model
    g_rig.name = bd.name, g_rig.dev = &b, g_rig.vram = &g_emu.vram, g_rig.units = 0;
    g_rig.stipple4 = false, g_rig.any_level = false, g_rig.level_note = "", g_rig.lod_bias = false, g_rig.lod_clamps = false;
    g_rig.color_fmts = {PipeFmt::kB8G8R8A8Unorm}, g_rig.depth_for = nullptr, g_rig.tiled_color = true, g_rig.persp_mip = false;
    g_rig.depth_at = kVram, g_rig.tex_at = kVram + (1u << 20), g_rig.second_at = 12u << 20, g_rig.second_depth_at = kVram + kLb / 2;
    g_rig.scene = [](P::State&, P::Fixed& f) { f.frag_flags &= ~abi::kPipeFragColorSum; };
    // edges of 16.16 and the X correction from the stored edge: along an edge a parameter is off by the edge's
    // rounding times its gradient, which on slivers moves depth by many steps and decides depth tests otherwise
    g_rig.edge_band = 1;
    g_rig.caps = {}, b.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [&bd] { open_board(bd); };
    g_rig.finish = [] {
        GL::gl_wait_idle(dev());
        check(!g_gl.ring.lost && g_emu.mx[0].out.empty(), "%s: engine not idle", g_where.c_str());
        if (g_record) g_frames.push_back(card_hash());
    };
    g_rig.counts = [] {
        char s[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu words, %lu fills, %lu copies, %lu depth fills", n(g_emu.triangles), n(g_emu.words),
                 n(g_emu.fills), n(g_emu.copies), n(g_emu.lb_fills));
        return std::string(s);
    };
}

// Textures on a 500TX or 300SX: the closest picture without them, drawn in software where exact ones are wanted
void test_board_notes(const Board& bd) {
    open_board(bd);
    P::Texture tex;
    tex.fmt = PipeFmt::kB8G8R8A8Unorm, tex.target = PipeTexTarget::k2D, tex.width = tex.height = 32, tex.depth = tex.levels = 1;
    tex.pitch = 32 * 4, tex.mem = {kTexAt, 32 * 32 * 4};
    for (uint32_t i = 0; i < 32 * 32 * 4; ++i) g_emu.vram[kTexAt + i] = static_cast<uint8_t>(i * 7);
    auto drawn = [] {
        static uint64_t last = 0, n = 0;
        if (g_emu.triangles != last) last = g_emu.triangles, ++n;
        return n;
    };
    expect_note("textures on this rasterizer", &tex, drawn, [](P::State&, P::Fixed&) {});
}

// The same scenes behind a Delta and with the host's setup: the same pixels and local buffer at every step
void test_boards_3d(uint32_t rounds, uint64_t seed) {
    for (uint32_t i = 0; i < 2; ++i) {
        const Board &delta = kBoards[i], &alone = kBoards[i + 2];
        std::vector<uint64_t> frames[2];
        for (uint32_t k = 0; k < 2; ++k) {
            g_seed = 0x3d1ab5 + i + 2 * (seed - 1), g_frames.clear(), g_record = true; // seed 1 as before
            g_rig.open = [&bd = k ? alone : delta] { open_board(bd); };
            test_pictures(rounds);
            g_record = false, frames[k] = g_frames;
        }
        if (jumping()) continue; // FIXED_RNG draws one scene of one board
        size_t at = 0;
        while (at < frames[0].size() && at < frames[1].size() && frames[0][at] == frames[1][at]) ++at;
        check(!frames[0].empty() && frames[0] == frames[1], "%s and %s: %zu and %zu pictures, the same up to %zu", delta.name, alone.name,
              frames[0].size(), frames[1].size(), at);
    }
}

void open_card(uint32_t nmx) {
    g_emu = emu::Card{};
    g_emu.open(nmx, kVram, kLb);
    std::fill(g_vram.begin(), g_vram.end(), 0), std::fill(g_bus.begin(), g_bus.end(), 0);
    g_emu.bus = g_bus.data(), g_emu.bus_pa = kBusPa, g_emu.bus_bytes = g_bus.size();
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    debug_pixel();
    GL::GlDev& d = g_gl;
    d = GL::GlDev{};
    d.nmx = nmx, d.mmio = 0x1000, d.vram = g_emu.vram.data(), d.fb_bytes = kVram, d.lb_bytes = kLb, d.dac = GL::Dac::kRgb640;
    if (nmx == 2) fb::glint::w32(d.mmio, GL::kGCsrAperture, GL::kCsrSecondary);
    fb::glint::Ring& r = d.ring;
    r.mmio = d.mmio, r.ctx = &d;
    r.start = GL::gamma_start, r.trailer = GL::gamma_trailer, r.read_output = GL::gamma_read_output, r.irq_ack = GL::gamma_irq_ack;
    r.on_reset = [](fb::glint::Ring&, bool, uint64_t hung) { check(false, "%s: engine reset after batch %u", g_where.c_str(), static_cast<uint32_t>(hung)); };
    check(GL::map_ring(&d, g_bus.data(), kBusPa, kSlots), "ring");
    fb::FbDev& b = d.base;
    b.name = "3dlabs-glint", b.hw_present = b.hw_2d_accel = true;
    b.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), b.vram_bytes = kVram;
    b.width = kW, b.height = kH, b.pitch = kW * 4, b.mode_missing = on_missing;
    b.depths = fb::kDepth8 | fb::kDepth15 | fb::kDepth16 | fb::kDepth32, b.hw_set_mode = GL::gl_hw_set_mode;
    (void)b.set_depth(32);
    b.hw_flush = GL::gl_hw_flush, b.hw_wait_idle = GL::gl_wait_idle;
    GL::emit_reset(&d), GL::gl_init_2d(b), GL::gl_init_pipe(b);
    check(b.high_start == kVram && b.high_end == kVram + kLb && b.zs_high && b.high_write && b.high_read, "local buffer as GPU-only memory");
    b.pipe_tex_read = model_tex_read;
    // two MX: a mode sets up the interleaved aperture and the engine rows
    if (nmx == 2) check(GL::gl_hw_set_mode(&b, 640, 480, 32) && d.stride == 4096 && d.eng_pitch == 640, "two MX: mode");

    g_rig.name = card_name(nmx), g_rig.dev = &b, g_rig.vram = &g_emu.vram, g_rig.units = 1;
    g_rig.stipple4 = false, g_rig.any_level = false, g_rig.level_note = "", g_rig.lod_bias = false, g_rig.lod_clamps = false;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv;
    g_rig.color_fmts = {PipeFmt::kB8G8R8A8Unorm}, g_rig.depth_for = nullptr, g_rig.tiled_color = true;
    g_rig.persp_mip = false; // how the MX derives the level of detail under perspective is not known
    g_rig.edge_band = 0;
    g_rig.depth_at = kVram, g_rig.tex_at = kVram + (1u << 20), g_rig.second_at = 12u << 20;
    g_rig.second_depth_at = kVram + kLb / 2; // depth lives in the local buffer only
    g_rig.scene = [](P::State&, P::Fixed& f) {
        f.frag_flags &= ~abi::kPipeFragColorSum; // added at the vertices without textures (see the Permedia test)
    };
    g_rig.caps = {}, b.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [nmx] { open_card(nmx); };
    g_rig.finish = [] {
        GL::gl_wait_idle(dev());
        check(!g_gl.ring.lost && g_emu.mx[0].out.empty() && g_emu.mx[1].out.empty(), "%s: engine not idle", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[200];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu batches, %lu words, %lu fills, %lu copies, %lu depth fills, %lu texels", n(g_emu.triangles),
                 n(g_emu.batches), n(g_emu.words), n(g_emu.fills), n(g_emu.copies), n(g_emu.lb_fills), n(g_emu.texels));
        return std::string(s);
    };
}

// RGB640 clocks at or a little above each wanted one, inside the VCO range
void test_pll() {
    uint32_t bad = 0, worst = 0;
    for (uint32_t khz = 25000; khz <= 220000; khz += 250) {
        uint8_t m, n, p, c;
        const uint32_t got = GL::rgb640_pll(GL::kRgb640RefKhz, khz, m, n, p, c), vco = GL::kRgb640RefKhz / (n + 1) * (m + 1);
        worst = std::max(worst, static_cast<uint32_t>((got - khz) * 10000ull / khz));
        bad += got < khz || vco < GL::kClockMin || vco > GL::kClockMax || GL::kRgb640RefKhz / (n + 1) < 1000 ||
               got != GL::kRgb640RefKhz * (m + 1) / ((n + 1) * (p ? 2 * p : 1)) || c != (vco <= GL::kRgb640VcoHigh ? 1 : 2);
    }
    check(!bad && worst <= 100, "RGB640 PLL: %u settings outside the ranges, largest error %u/10000", bad, worst);
}

// Local buffer sizes from the EDO bank setup (Linux glint_probe_lb, bank sizes in pixels of 500TX HRM 3.2.2)
void test_lb_size() {
    open_card(2);
    g_where = "local buffer size";
    struct Case {
        uint32_t ctl, edo;
        uint64_t bytes;
    };
    // bank sizes of 256K pixels << (n - 1), one LB pixel 8 bytes of the GPU-only memory
    static constexpr Case kCases[] = {{0, 0, 0}, {0, 1 | 1u << 1, 2u << 20}, {1, 1 | 3u << 1, 16u << 20}, {1, 1 | 6u << 1, 128u << 20}, {0, 3u << 1, 0}};
    for (const Case& c : kCases)
        for (uint32_t n = 0; n < 2; ++n) {
            g_emu.mx[n].ctl[GL::kLbMemoryCtl / 4] = c.ctl, g_emu.mx[n].ctl[GL::kLbMemoryEdo / 4] = c.edo;
            check(GL::lb_bytes(&g_gl, n) == c.bytes, "%s: control %x EDO %x: %lu bytes", g_where.c_str(), c.ctl, c.edo, static_cast<unsigned long>(GL::lb_bytes(&g_gl, n)));
        }
}

// Modes at each depth: the MX video timing, the RGB640, the palette and the cleared screen
void test_display(uint32_t nmx) {
    open_card(nmx);
    g_where = card_name(nmx) + ", display";
    fb::FbDev& b = g_gl.base;
    check(GL::dac_probe(&g_gl) == GL::Dac::kRgb640, "%s: RGB640", g_where.c_str());
    for (const uint32_t depth : {8u, 15u, 16u, 24u, 32u}) {
        std::fill(g_emu.vram.begin(), g_emu.vram.begin() + (4 << 20), 0xee);
        const bool ok = GL::gl_hw_set_mode(&b, 1024, 768, depth);
        if (depth == 24) {
            check(!ok, "%s: no packed 24 bit pixels", g_where.c_str());
            continue;
        }
        check(ok, "%s: mode at depth %u", g_where.c_str(), depth);
        const uint32_t cpp = fb::depth_bpp(depth) / 8, pitch = nmx == 2 ? (cpp == 1 ? 1024u : cpp == 2 ? 2048u : 4096u) : 1024 * cpp;
        check(b.depth() == depth && b.pitch == pitch && b.fb_bytes == size_t{pitch} * 768, "%s, depth %u: pitch %u", g_where.c_str(), depth, b.pitch);
        const uint32_t shift = cpp == 1 ? 4 : cpp == 2 ? 3 : 2;
        for (uint32_t n = 0; n < nmx; ++n) {
            auto C = [n](uint32_t off) { return g_emu.mx[n].ctl[off / 4]; };
            check(C(GL::kVtgHLimit) == 1344u >> shift && C(GL::kVtgVLimit) == 806 && C(GL::kVtgPolarity) == GL::kGmxPolarity &&
                      C(GL::kFbModeSel) == GL::kGmxFbModeSel && C(GL::kVtgModeCtl) == GL::kGmxModeCtl,
                  "%s, depth %u, MX %u: timing %u %u", g_where.c_str(), depth, n, C(GL::kVtgHLimit), C(GL::kVtgVLimit));
        }
        uint8_t m, nn, p, c;
        GL::rgb640_pll(GL::kRgb640RefKhz, 65000, m, nn, p, c);
        const uint8_t wat = cpp == 1 ? 0x03 : depth == 15 ? 0x0e : depth == 16 ? 0x05 : 0x09;
        const uint8_t* rd = g_emu.rd;
        check(rd[GL::kRgbPllM] == m && rd[GL::kRgbPllN] == nn && rd[GL::kRgbPllP] == p << 1 && rd[GL::kRgbFbWat] == wat && rd[GL::kRgbFbWat + 0x3c] == wat &&
                  rd[GL::kRgbOverlayWat + 3] == 0x44,
              "%s, depth %u: RGB640 PLL %u %u %u, window attribute %x", g_where.c_str(), depth, rd[GL::kRgbPllM], rd[GL::kRgbPllN], rd[GL::kRgbFbWat]);
        uint32_t pal_bad = 0;
        for (uint32_t i = 0; i < 256; ++i) pal_bad += g_emu.palette[i] != (cpp == 1 ? fb::rgb332_palette(i) : i * 0x010101u);
        check(!pal_bad, "%s, depth %u: %u palette entries", g_where.c_str(), depth, pal_bad);
        uint32_t dirty = 0;
        for (uint32_t y = 0; y < 768; ++y)
            for (uint32_t x = 0; x < 1024 * cpp; ++x) dirty += g_emu.vram[size_t{y} * pitch + x] != 0;
        check(!dirty, "%s, depth %u: %u bytes of the screen not cleared", g_where.c_str(), depth, dirty);
        if (nmx == 2) {
            const uint32_t ap = g_emu.gctl[GL::kGMultGlintAperture / 4];
            check((ap & 3) == (cpp == 1 ? 0u : cpp == 2 ? 1u : 2u) && (ap >> 10 & 3) == 2, "%s, depth %u: aperture %x", g_where.c_str(), depth, ap);
        }
    }
    check(!GL::gl_hw_set_mode(&b, 8192, 768, 32), "%s: rows wider than the partial products", g_where.c_str());
}

// An IBM RGB526 PLL setting of M, N, P, C: the output in kHz, 0 if out of range (IBMramdac526CalculateMNPCForClock)
uint32_t rgb526_clock(uint32_t m, uint32_t n, uint32_t p, uint32_t c) {
    const uint32_t ref = GL::kRgb526RefKhz, vco = ref / (n + 1) * (m + 1);
    if (m > 63 || n > 63 || p > 4 || ref / (n + 1) < 1000 || vco < GL::kClockMin || vco > GL::kClockMax || c != (vco <= 128000 ? 1u : 2u)) return 0;
    return p ? ref * (m + 1) / ((n + 1) * 2 * p) : vco;
}

// The RAMDAC of a mode at 65 MHz: its PLLs and depth registers
void check_dac(GL::Dac dac, uint32_t depth, const Board& bd) {
    const uint8_t* rd = g_emu.rd;
    const uint32_t cpp = depth / 8;
    if (dac == GL::Dac::kRgb640) {
        uint8_t m, nn, p, c;
        const uint32_t ref = bd.front == GL::Front::kDelta ? GL::kRgb640RefDeltaKhz : GL::kRgb640RefKhz;
        GL::rgb640_pll(ref, 65000, m, nn, p, c);
        check(rd[GL::kRgbPllM] == m && rd[GL::kRgbPllN] == nn && rd[GL::kRgbPllP] == p << 1, "%s, depth %u: RGB640 PLL at %u kHz reference",
              g_where.c_str(), depth, ref);
    } else if (dac == GL::Dac::kRgb526 || dac == GL::Dac::kRgb526db) {
        const uint32_t pix = rgb526_clock(rd[0x20], rd[0x21], rd[0x22], rd[0x23]), sys = rd[0x17] ? rgb526_clock(rd[0x16], rd[0x15], rd[0x17], rd[0x18]) : 0;
        check(pix >= 65000 && pix <= 65000 + 1300 && rd[0x10] == 5 && rd[0x11] == 0, "%s, depth %u: RGB526 pixel PLL %u kHz", g_where.c_str(), depth, pix);
        check(sys && (sys > 65000 ? sys - 65000 : 65000 - sys) <= 1300 && rd[0x08] == 5, "%s, depth %u: RGB526 system PLL %u kHz", g_where.c_str(), depth, sys);
        const uint8_t fmt = cpp == 4 ? 6 : cpp == 2 ? 4 : 3, reg = cpp == 4 ? 0x0e : cpp == 2 ? 0x0c : 0x0b, val = cpp == 4 ? 0x03 : cpp == 2 ? 0xc7 : 0;
        uint32_t others = 0;
        for (const uint8_t r : {0x0b, 0x0c, 0x0d, 0x0e}) others += r != reg && rd[r];
        check(rd[0x0a] == fmt && rd[reg] == val && !others && rd[0x70] == 0x11 && rd[0x71] == 0x45 && rd[0x02] == 1,
              "%s, depth %u: RGB526 format %x %x, misc %x %x", g_where.c_str(), depth, rd[0x0a], rd[reg], rd[0x70], rd[0x71]);
    } else {
        const bool t3030 = dac == GL::Dac::kTvp3030;
        const emu::Card::TvpClock pc = g_emu.tvp_clock(0);
        check(pc.ok && std::fabs(pc.hz - 65e6) <= 65e6 * 0.02 && (g_emu.ti_pll[0][0] & 0xc0) == 0xc0 && (g_emu.ti_pll[0][2] & 0xfc) == 0xbc,
              "%s, depth %u: TVP pixel PLL %u Hz", g_where.c_str(), depth, static_cast<uint32_t>(pc.hz));
        // tx_dac.c: N = 65 - ln, M = 61, the first P, Q with clock * (Q + 1) * 4 / ln << (P + 1) of 110 MHz
        const uint32_t ln = (t3030 ? 128u : 64u) * 4 / (cpp * 8), clock = static_cast<uint32_t>(pc.hz / 1000);
        uint32_t q = 0, p = 0;
        for (bool done = false; q < 8 && !done; q += !done)
            for (p = q ? 3 : 0; p < 4 && !done; p += !done) done = (uint64_t{clock} * (q + 1) * 4 / ln) << (p + 1) >= 110000;
        check(g_emu.ti_pll[2][0] == ((65 - ln) | 0xc0) && g_emu.ti_pll[2][1] == 61 && g_emu.ti_pll[2][2] == (p | 0xf0) && g_emu.ti[0x39] == (q | 0x38),
              "%s, depth %u: TVP loop PLL %x %x %x, clock control %x", g_where.c_str(), depth, g_emu.ti_pll[2][0], g_emu.ti_pll[2][1], g_emu.ti_pll[2][2]);
        const uint8_t mux = cpp == 4 ? (t3030 ? 0x5d : 0x5c) : cpp == 2 ? (t3030 ? 0x55 : 0x54) : (t3030 ? 0x4d : 0x4c);
        const uint8_t tc = cpp == 4 ? 0x46 : cpp == 2 ? 0x45 : 0x80, misc = cpp == 4 ? 0x3c : cpp == 2 ? 0x2c : 0x1c;
        const uint8_t clk = cpp == 2 && t3030 ? 0x85 : 0x05;
        check(g_emu.ti[0x0f] == 0x06 && g_emu.ti[0x18] == tc && g_emu.ti[0x19] == mux && g_emu.ti[0x1a] == clk && g_emu.ti[0x1d] == 0x10 &&
                  g_emu.ti[0x1e] == misc && g_emu.ti[0x37] == 0 && g_emu.ti[0x30] == 0xff && g_emu.ti[0x38] == 0x10,
              "%s, depth %u: TVP true colour %x, multiplex %x", g_where.c_str(), depth, g_emu.ti[0x18], g_emu.ti[0x19]);
    }
}

// The Oxygen GMX 2000: two MX behind the Gamma, the TVP3030 reached only through the second
void open_gmx() {
    open_card(2);
    g_emu.dac_mx = 1, g_emu.set_dac(GL::Dac::kTvp3030), g_gl.dac_mx = 1;
    g_gl.dac = GL::dac_probe(&g_gl);
    check(g_gl.dac == GL::Dac::kTvp3030, "GMX 2000: TVP3030 found as %s", GL::dac_name(g_gl.dac));
    g_rig.name = "GMX 2000", g_rig.open = open_gmx;
}
void test_gmx(uint32_t rounds) {
    open_gmx();
    g_where = "GMX 2000, display";
    fb::FbDev& b = g_gl.base;
    const Board gmx{GL::Front::kGamma, GL::Raster::kMx, "GMX 2000"};
    for (const uint32_t depth : {8u, 16u, 32u}) {
        check(GL::gl_hw_set_mode(&b, 1024, 768, depth), "%s: mode at depth %u", g_where.c_str(), depth);
        const uint32_t cpp = depth / 8, shift = 4 - (cpp == 1 ? 0 : cpp == 2 ? 1 : 2);
        for (uint32_t n = 0; n < 2; ++n) {
            auto C = [n](uint32_t off) { return g_emu.mx[n].ctl[off / 4]; };
            check(C(GL::kVtgHLimit) == 1344u >> shift && C(GL::kVtgModeCtl) == GL::kGmxModeCtl && C(GL::kFbModeSel) == GL::kGmxFbModeSel,
                  "%s, depth %u, MX %u: timing %u", g_where.c_str(), depth, n, C(GL::kVtgHLimit));
        }
        check_dac(GL::Dac::kTvp3030, depth, gmx);
        uint32_t pal_bad = 0;
        for (uint32_t i = 0; i < 256; ++i) pal_bad += g_emu.palette[i] != (cpp == 1 ? fb::rgb332_palette(i) : i * 0x010101u);
        check(!pal_bad, "%s, depth %u: %u palette entries", g_where.c_str(), depth, pal_bad);
    }
    test_pictures(rounds);
}

// TXInit's timing of the other boards: polarity of the mode, gates two accesses earlier, the 300SX's FBModeSel and
// its missing FIFODis and VTGModeCtl when alone; horizontal units and VTGModeCtl of the RAMDAC
void test_board_display(const Board& bd, GL::Dac dac) {
    open_board(bd, dac);
    g_where = std::string(bd.name) + ", " + GL::dac_name(dac) + ", display";
    fb::FbDev& b = g_gl.base;
    const bool sx = bd.raster == GL::Raster::k300sx, alone = bd.front == GL::Front::kNone;
    for (const uint32_t depth : {8u, 16u, 32u}) {
        std::fill(g_emu.vram.begin(), g_emu.vram.begin() + (4 << 20), 0xee);
        g_emu.mx[0].ctl[GL::kVtgModeCtl / 4] = 0x55, g_emu.mx[0].ctl[fb::glint::kFifoDiscon / 4] = 0;
        check(GL::gl_hw_set_mode(&b, 1024, 768, depth), "%s: mode at depth %u", g_where.c_str(), depth);
        const bool wide = dac == GL::Dac::kRgb640 || dac == GL::Dac::kTvp3030;
        const uint32_t cpp = depth / 8, shift = (wide ? 4 : 3) - (cpp == 1 ? 0 : cpp == 2 ? 1 : 2);
        auto C = [](uint32_t off) { return g_emu.mx[0].ctl[off / 4]; };
        const uint32_t sel = !sx ? GL::kTxFbModeSel : cpp == 1 ? GL::kSxFbModeSel8 : cpp == 2 ? GL::kSxFbModeSel16 : GL::kSxFbModeSel32;
        // 1024x768 at 60 Hz: htotal 1344, both syncs negative
        check(C(GL::kVtgHLimit) == 1344u >> shift && C(GL::kVtgVLimit) == 806 && C(GL::kVtgPolarity) == (GL::kTxPolarity | 0xau) &&
                  C(GL::kVtgSerialClk) == GL::kTxSerialClk && C(GL::kVtgHGateStart) == (320u >> shift) - 2 &&
                  C(GL::kVtgHGateEnd) == (1344u >> shift) - 2 && C(GL::kFbModeSel) == sel,
              "%s, depth %u: timing %u, polarity %x, gate %u, FBModeSel %x", g_where.c_str(), depth, C(GL::kVtgHLimit), C(GL::kVtgPolarity),
              C(GL::kVtgHGateStart), C(GL::kFbModeSel));
        const uint32_t ctl = wide ? GL::kTxModeCtlWide : GL::kTxModeCtl;
        check(sx && alone ? C(GL::kVtgModeCtl) == 0x55 && !C(fb::glint::kFifoDiscon) : C(GL::kVtgModeCtl) == ctl && (C(fb::glint::kFifoDiscon) & 1),
              "%s, depth %u: VTGModeCtl %x, FIFODis %x", g_where.c_str(), depth, C(GL::kVtgModeCtl), C(fb::glint::kFifoDiscon));
        check_dac(dac, depth, bd);
        check(!sx || g_gl.sx_cpp == cpp, "%s, depth %u: 300SX pixel size %u", g_where.c_str(), depth, g_gl.sx_cpp);
        uint32_t dirty = 0;
        for (uint32_t y = 0; y < 768; ++y)
            for (uint32_t x = 0; x < 1024 * cpp; ++x) dirty += g_emu.vram[size_t{y} * b.pitch + x] != 0;
        check(!dirty, "%s, depth %u: %u bytes of the screen not cleared", g_where.c_str(), depth, dirty);
    }
    check(!sx || !GL::gl_hw_set_mode(&b, 1600, 2400, 8), "%s: rows beyond the 300SX's 2048", g_where.c_str());
}

// Fills and copies on the screen of a mode: two MX, or a board without a Gamma at 16 bits per pixel
void test_screen_2d(uint32_t rounds, const std::string& name, const std::function<void()>& open, uint32_t w0, uint32_t h0, uint32_t cpp) {
    open();
    fb::FbDev& b = g_gl.base;
    check(GL::gl_hw_set_mode(&b, w0, h0, cpp * 8), "%s: %u bit mode", name.c_str(), cpp * 8);
    const uint32_t pitch = b.pitch;
    for (size_t i = 0; i < size_t{pitch} * h0; ++i) g_emu.vram[i] = static_cast<uint8_t>(rnd(256));
    std::vector<uint8_t> want(g_emu.vram.begin(), g_emu.vram.begin() + size_t{pitch} * h0);
    const bool two = g_gl.nmx == 2;
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = name + ", 2D " + std::to_string(round);
        const uint32_t w = 1 + rnd(300), h = 1 + rnd(200), x = rnd(w0 - w), y = rnd(h0 - h);
        bool ok;
        if (rnd(2)) {
            const uint32_t px = rnd(cpp == 4 ? ~0u : 1u << (8 * cpp));
            ok = b.hw_fill_area(&b, fb::Area{0, pitch, x, y}, w, h, cpp, px);
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) memcpy(&want[size_t{y + j} * pitch + (x + i) * cpp], &px, cpp);
        } else {
            uint32_t sx = rnd(w0 - w), sy = rnd(h0 - h);
            if (rnd(2)) sx = std::min(x + rnd(9), w0 - w), sy = std::min(y + rnd(3), h0 - h);
            ok = b.hw_copy_area(&b, fb::Area{0, pitch, x, y}, fb::Area{0, pitch, sx, sy}, w, h, cpp);
            if (two && (sy ^ y) & 1) {
                check(!ok, "%s: copy between rows of the two MX", g_where.c_str());
                continue;
            }
            std::vector<uint8_t> src(size_t{w} * h * cpp);
            for (uint32_t j = 0; j < h; ++j) memcpy(&src[size_t{j} * w * cpp], &want[size_t{sy + j} * pitch + sx * cpp], w * cpp);
            for (uint32_t j = 0; j < h; ++j) memcpy(&want[size_t{y + j} * pitch + x * cpp], &src[size_t{j} * w * cpp], w * cpp);
        }
        GL::gl_wait_idle(&b);
        check(ok && std::equal(want.begin(), want.end(), g_emu.vram.begin()), "%s: %ux%u at %u,%u", g_where.c_str(), w, h, x, y);
    }
    if (g_gl.raster == GL::Raster::k300sx) check(!b.hw_fill_area(&b, fb::Area{0, pitch, 0, 0}, 8, 8, cpp == 2 ? 4 : 2, 0), "%s: pixels of another size", name.c_str());
}

// What the hardware has not is named
void test_notes(uint32_t nmx) {
    open_card(nmx);
    const P::Texture tex = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1, g_rig.tex_at);
    auto drawn = [] {
        static uint64_t last = 0, n = 0;
        if (g_emu.triangles != last) last = g_emu.triangles, ++n;
        return n;
    };
    auto run = [&](const char* name, bool t, auto&& set) { expect_note(name, t ? &tex : nullptr, drawn, set); };
    using F = abi::PipeBlendFactor;
    run("blend factor", false, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = F::kConstColor; });
    run("blend equation", false, [](P::State& s, P::Fixed&) {
        s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kSubtract, s.blend[0].src_rgb = s.blend[0].src_a = F::kSrcAlpha;
        s.blend[0].dst_rgb = s.blend[0].dst_a = F::kOneMinusSrcAlpha;
    });
    run("separate alpha blend factors", false, [](P::State& s, P::Fixed&) { s.blend[0].src_a = F::kZero; });
    run("polygon stipple", false, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple; });
    run("colour sum", true, [](P::State&, P::Fixed& f) { f.frag_flags = abi::kPipeFragColorSum; });
    run("two-sided stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.func = PipeCompare::kLess; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kAdd); });
    run("wrap mode", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToBorder; });
    run("level of detail range", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.lod_bias = 1; });
}

// GPU-only memory: zeroed by the engine, no CPU reads, depth buffers of the window rows
void test_high(uint32_t nmx) {
    open_card(nmx);
    g_where = card_name(nmx) + ", local buffer";
    fb::FbDev& b = g_gl.base;
    for (uint32_t k = 0; k < nmx; ++k) std::fill(g_emu.mx[k].lb.begin(), g_emu.mx[k].lb.end(), ~0ull);
    check(b.high_write(&b, kVram + 4096, nullptr, 8192), "%s: clear", g_where.c_str());
    GL::gl_wait_idle(&b);
    uint32_t bad = 0;
    for (uint32_t k = 0; k < nmx; ++k)
        for (size_t i = 0; i < g_emu.mx[k].lb.size(); ++i) bad += (i >= 512 && i < 1536) != (g_emu.mx[k].lb[i] == 0);
    uint8_t buf[16] = {};
    check(!bad && !b.high_write(&b, kVram, buf, 16) && !b.high_read(&b, kVram, buf, 16) && !b.high_write(&b, kVram - 8, nullptr, 8) &&
              !b.high_write(&b, kVram + kLb - 8, nullptr, 16),
          "%s: %u pixels, CPU data and ranges", g_where.c_str(), bad);
    check(b.pipe_zs_size(&b, PipeFmt::kZ24UnormS8Uint, 320, 200, 1280) == (nmx == 2 ? 640ull * 100 * 8 : 320ull * 200 * 8) &&
              !b.pipe_zs_size(&b, PipeFmt::kZ32Float, 320, 200, 1280),
          "%s: depth buffer sizes", g_where.c_str());
}

} // namespace

// Host setup (setup.h) through the model's trapezoid DDA: every pixel of a fan of triangles around a point drawn once
// inside the fan, pixel centres well inside or outside an edge on the right side, values on the plane at the centre
void run_setup(const fb::glint::SetupVtx* v, const std::function<void(int, int, const int64_t*)>& frag) {
    fb::glint::TriSetup s;
    if (!fb::glint::setup_triangle(v, 65535, s)) return;
    std::vector<uint32_t> tag(0x800);
    emu::glint::TrapDda dda;
    auto rd = [&tag](uint32_t t) { return tag[t]; };
    fb::glint::setup_regs(s, fb::glint::kSetupColor | fb::glint::kSetupDepth | fb::glint::kSetupFog, 0, [&](uint32_t t, uint32_t x) {
        tag[t] = x;
        if (t == fb::glint::kRender) dda.load(rd, fb::glint::kSetupBias), dda.run(tag[fb::glint::kCount], frag);
        if (t == fb::glint::kContinueNewSub) dda.new_sub(rd), dda.run(x, frag);
    });
}
void test_setup_dda(uint32_t rounds) {
    g_where = "host setup";
    uint32_t cover = 0, outside = 0, value = 0, fans = 0, steep = 0;
    for (uint32_t r = 0; r < rounds; ++r) {
        constexpr int kW = 160, kH = 120;
        std::vector<uint8_t> hits(kW * kH);
        const float cx = 20 + rnd(120 * 16) / 16.0f, cy = 20 + rnd(80 * 16) / 16.0f;
        const uint32_t n = 3 + rnd(6);
        std::vector<float> px(n), py(n);
        for (uint32_t i = 0; i < n; ++i) {
            const double a = 2 * M_PI * (i + rnd(64) / 128.0) / n, rad = 8 + rnd(12 * 16) / 16.0;
            px[i] = static_cast<float>(cx + rad * cos(a)), py[i] = static_cast<float>(cy + rad * sin(a));
        }
        for (uint32_t i = 0; i < n; ++i) {
            fb::glint::SetupVtx v[3] = {{cx, cy, 0.015f, {1, 0, 0, 1}, 0.5f}, {px[i], py[i], 0.45f, {0, 1, 0, 0.5f}, 0.0f},
                                        {px[(i + 1) % n], py[(i + 1) % n], 0.9f, {0, 0, 1, 0}, 1.0f}};
            // the plane of each parameter for the value check
            const double ax = v[1].x - v[0].x, ay = v[1].y - v[0].y, bx = v[2].x - v[0].x, by = v[2].y - v[0].y, det = ax * by - bx * ay;
            auto plane = [&](double p0, double p1, double p2, double x, double y) {
                const double u = ((x - v[0].x) * by - bx * (y - v[0].y)) / det, w = (ax * (y - v[0].y) - (x - v[0].x) * ay) / det;
                return p0 + u * (p1 - p0) + w * (p2 - p0);
            };
            auto edge_dist = [&](double x, double y) { // signed distance into the triangle, the smallest of the three edges
                double m = 1e9;
                for (int k = 0; k < 3; ++k) {
                    const fb::glint::SetupVtx &a = v[k], &b = v[(k + 1) % 3];
                    const double ex = b.x - a.x, ey = b.y - a.y, d = (ex * (y - a.y) - ey * (x - a.x)) / std::hypot(ex, ey) * (det > 0 ? 1 : -1);
                    m = std::min(m, d);
                }
                return m;
            };
            run_setup(v, [&](int x, int y, const int64_t* p) {
                if (x < 0 || y < 0 || x >= kW || y >= kH) return void(++outside);
                ++hits[y * kW + x];
                const double fx = x + 0.5, fy = y + 0.5;
                if (edge_dist(fx, fy) < -1.0 / 256) ++outside;
                // colour and depth half a step up, which the integer parts round
                const double c0 = p[0] / 32768.0 - 0.5, z = p[4] / 65536.0 - 0.5, f = p[5] / 4194304.0;
                // the 16 fraction bits of the dominant edge's start, not added up over its scanlines: a ten
                // thousandth of a pixel times the gradient on top
                // d/dx of 9.15 colour and 10.22 fog (PRM appendix A) saturates on slivers at 256 and 512 a pixel
                auto off = [&](double got, double p0, double p1, double p2, double tol, double range) {
                    const double want = plane(p0, p1, p2, fx, fy), gx = std::fabs(plane(p0, p1, p2, fx + 1, fy) - want);
                    if (gx >= range) return void(++steep), false;
                    const double g = gx + std::fabs(plane(p0, p1, p2, fx, fy + 1) - want);
                    return std::fabs(got - want) > tol + g * 1e-4;
                };
                value += off(c0, 255, 0, 0, 0.1, 256) || off(z, 0.015 * 65535, 0.45 * 65535, 0.9 * 65535, 0.1, 1u << 31) || off(f, 0.5, 0, 1, 1e-3, 512);
            });
            // centres well inside each triangle are drawn
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x)
                    if (edge_dist(x + 0.5, y + 0.5) > 1.0 / 256 && !hits[y * kW + x]) ++cover;
        }
        for (const uint8_t h : hits) fans += h > 1;
    }
    check(!cover && !outside && !value && !fans, "host setup: %u pixels missing, %u outside, %u values off (%u beyond the d/dx range), %u drawn twice",
          cover, outside, value, steep, fans);
}

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    const uint64_t seed0 = g_seed;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_pll(), test_lb_size(), test_setup_dda(rounds);
    for (const uint32_t nmx : {1u, 2u}) {
        test_display(nmx), test_notes(nmx), test_high(nmx);
        open_card(nmx);
        test_upload(), test_levels(), test_pictures(rounds), test_max_lod();
        if (nmx == 1) open_card(1), test_2d(rounds);
    }
    test_screen_2d(rounds, "two MX", [] { open_card(2); }, 800, 600, 2);
    const uint64_t seed = g_seed; // the rows after it as without the GMX 2000
    test_gmx(rounds), g_seed = seed;
    for (const Board& bd : kBoards) {
        for (const GL::Dac dac : {GL::Dac::kRgb640, GL::Dac::kRgb526, GL::Dac::kRgb526db, GL::Dac::kTvp3026, GL::Dac::kTvp3030}) test_board_display(bd, dac);
        test_2d(rounds / 2 + 1); // the rig opens the board
        test_screen_2d(rounds, std::string(bd.name) + ", 16 bits", [&bd] { open_board(bd); }, 800, 600, 2);
    }
    for (const Board& bd : kBoards) test_board_notes(bd);
    test_boards_3d(rounds, seed0);
    printf("GLINT TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
