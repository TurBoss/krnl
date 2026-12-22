// Host test of the Trident 3DImage driver against a model of the card: PLL, DDC, mode setting at every depth, the FIFO
// room checks of both chips, 2D fills and copies, flips, lockups, the setup encoders against the vectors of mesa-remeber
// and the fixed-function pictures of fixed_driver.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/trident-3dimage/driver.cc"
#include "drivers/trident-3dimage/trident_display.cc"
#include "drivers/trident-3dimage/trident_2d.cc"
#include "drivers/trident-3dimage/trident_setup.cc"
#include "drivers/trident-3dimage/trident_3d.cc"
namespace fb { using namespace trident; }
#include "drivers/trident-3dimage/test/emu.h"
#include "drivers/common/test/fixed_driver.h"
#include "drivers/common/vga_crtc.h"
// hardware-derived vectors of mesa-remeber/tools, when its directory is on the include path (run_trident.sh)
#if __has_include("trident-setup-vectors.h") && __has_include("trident-encode-vectors.h")
#include "trident-encode-vectors.h"
#include "trident-setup-vectors.h"
#define HAVE_VECTORS 1
#endif
#if __has_include("trident-vsetup-vectors.h")
#include "trident-vsetup-vectors.h"
#define HAVE_VSETUP_VECTORS 1
#endif

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;
static bool g_stuck = false; // the engine stays busy until CR3A bit 2 is pulsed
static bool g_exact = false; // cards with the option exact_setup

namespace fb::trident {
uint32_t r32(uintptr_t mmio, uintptr_t off) {
    if (mmio != g_tr.mmio) return check(false, "register BAR %lx", static_cast<unsigned long>(mmio)), 0u;
    if (g_stuck && off == kStatus) return g_emu.read(static_cast<uint32_t>(off)) | 0x10000000u;
    return g_emu.read(static_cast<uint32_t>(off));
}
void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    if (mmio != g_tr.mmio) return (void)check(false, "register BAR %lx", static_cast<unsigned long>(mmio));
    g_emu.write(static_cast<uint32_t>(off), v);
}
} // namespace fb::trident

namespace {

using fb::g_tr;

constexpr uint32_t kVram = 16u << 20; // the tests of fixed_driver.h place surfaces up to 13 MB

uint8_t vga_in(void*, uintptr_t a) { return g_emu.vga_in(static_cast<uint32_t>(a - g_tr.mmio)); }
void vga_out(void*, uintptr_t a, uint8_t v) {
    const uint32_t port = static_cast<uint32_t>(a - g_tr.mmio);
    if (port == 0x3d5 && g_emu.cr_idx == fb::kCrDramCtl && (g_emu.cr[fb::kCrDramCtl] & 0x04) && !(v & 0x04)) g_stuck = false;
    g_emu.vga_out(port, v);
}

// Offscreen memory of gpu-srv for the driver's texture copies: first fit above what the tests place
constexpr uint64_t kTakeAt = 14u << 20;
std::vector<std::pair<uint64_t, uint64_t>> g_taken;
bool vram_take(fb::FbDev*, uint64_t bytes, uint64_t align, uint64_t& off) {
    std::sort(g_taken.begin(), g_taken.end());
    uint64_t at = kTakeAt;
    for (const auto& [o, n] : g_taken) {
        at = (at + align - 1) / align * align;
        if (at + bytes <= o) break;
        at = std::max(at, o + n);
    }
    at = (at + align - 1) / align * align;
    if (at + bytes > kVram) return false;
    g_taken.push_back({at, bytes}), off = at;
    return true;
}
void vram_give(fb::FbDev*, uint64_t off, uint64_t bytes) {
    const auto it = std::find(g_taken.begin(), g_taken.end(), std::make_pair(off, bytes));
    check(it != g_taken.end(), "video memory given back at %lx that was not taken", static_cast<unsigned long>(off));
    if (it != g_taken.end()) g_taken.erase(it);
}

bool reads_alpha(abi::PipeBlendFactor f) {
    using F = abi::PipeBlendFactor;
    return f == F::kSrcAlpha || f == F::kOneMinusSrcAlpha || f == F::kSrcAlphaSaturate;
}

void open_card(uint16_t device = fb::kDev9750) {

    g_emu = emu::Card{};
    g_emu.device = device;
    g_emu.cr[fb::kCrPci] = 0x01; // the MMIO window as the probe enabled it
    g_emu.vram.assign(kVram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_stuck = false;
    fb::TrDev& d = g_tr;
    d = fb::TrDev{};
    d.mmio = 0x10000, d.device = device, d.vram = kVram, d.exact = g_exact;
    d.io = fb::vga::mmio_io(d.mmio + fb::kVgaBase), d.io.in = vga_in, d.io.out = vga_out;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = kVram;
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.mode_missing = on_missing;
    d.base.hw_flush = [](fb::FbDev*) {}, d.base.hw_wait_idle = fb::tr_wait_idle;
    fb::init_display(d.base), fb::init_2d(d.base), fb::init_pipe(d.base);
    d.base.vram_take = vram_take, d.base.vram_give = vram_give, g_taken.clear();
    if (const char* e = getenv("TRIDENT_DBG")) { // scene,x,y
        static std::string scene;
        static int dx, dy;
        char buf[64];
        if (sscanf(e, "%63[^,],%d,%d", buf, &dx, &dy) == 3) scene = std::string("scene ") + buf;
        g_emu.dbg = [](int x, int y) { return x == dx && y == dy && g_where.size() >= scene.size() && g_where.compare(g_where.size() - scene.size(), scene.size(), scene) == 0; };
    }
    g_rig.name = std::string(device == fb::kDev9750 ? "3DImage 9750" : "3DImage 9850") + (g_exact ? " exact" : "");
    // The card's precision. Both setups: colour starts of whole 8 bit steps; texture starts in 12.4 (1/32 texel).
    // exact_setup: GL's edges, the texture steps cut to drift below 1/16 texel. The vendor's setup: whole pixel
    // vertices; edges one row behind GL's pixel centres (mesa-remeber SETUP-NOTES, measured), so the pixels along them
    // may differ; the 1/256 texel steps over the 64 pixels of a piece in x and y drift by up to 1/4 texel.
    g_rig.subpixel = g_exact ? 8 : 1;
    g_rig.edge_band = g_exact ? 0.0f : 1.0f;
    g_rig.texel_slack = g_exact ? 1.0f / 32 + 1.0f / 16 : 1.0f / 32 + 1.0f / 4;
    g_rig.color_start = true;
    g_rig.dev = &d.base, g_rig.vram = &g_emu.vram, g_rig.units = 1;
    g_rig.mixed_clamps = g_rig.stipple4 = g_rig.persp_mip = false;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv;
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    // scenes without what the driver names missing (the policy of the mesa-remeber driver)
    g_rig.scene = [](P::State& st, P::Fixed& f) {
        using F = abi::PipeBlendFactor;
        const bool c16 = st.color[0].fmt == PipeFmt::kB5G6R5Unorm, tex = f.unit[0].flags & abi::kPipeEnvEnable;
        P::Blend& b = st.blend[0];
        auto no_alpha = [&] {
            if (reads_alpha(b.src_rgb)) b.src_rgb = b.src_a = F::kOne;
            if (reads_alpha(b.dst_rgb)) b.dst_rgb = b.dst_a = F::kZero;
        };
        const bool atest = f.alpha_func != PipeCompare::kAlways;
        if (!tex) {
            if (b.enable) no_alpha(); // one alpha per triangle for blending, the vertices have several
            if (f.fog != abi::PipeFog::kOff && (b.enable || atest || !c16)) f.fog = abi::PipeFog::kOff;
            return;
        }
        if (f.unit[0].env.op_rgb == static_cast<uint32_t>(abi::PipeEnvOp::kModulate) && (b.enable || atest)) classic_env(f.unit[0].env, kReplaceEnv, 1);
        f.fog = abi::PipeFog::kOff, f.frag_flags &= ~abi::kPipeFragColorSum;
        P::TexBinding& tb = st.tex[1][0];
        P::Sampler& s = tb.samp;
        for (auto& w : s.wrap)
            if (w == abi::PipeWrap::kClamp) w = abi::PipeWrap::kClampToEdge;
        if (tb.tex.target != abi::PipeTexTarget::k1D) s.wrap[1] = s.wrap[0];
        if (s.mip == abi::PipeMipFilter::kLinear) s.mip = abi::PipeMipFilter::kNearest;
        if (s.mip != abi::PipeMipFilter::kNone) { // the 7 levels the engine draws, not the first row of one texel wide ones
            const P::Texture& t = tb.tex;
            const uint32_t base = std::min(t.base_level, t.levels - 1);
            uint32_t n = 0;
            while (n < 6 && base + n + 1 < t.levels && !((t.width >> (base + n + 1)) <= 1 && (t.height >> (base + n + 1)) > 1)) ++n;
            s.max_lod = std::min(s.max_lod, static_cast<float>(n));
        }
        const bool alpha = tb.tex.fmt != PipeFmt::kB5G6R5Unorm;
        if (c16 && alpha && b.enable) no_alpha(); // texture alpha at 16 bpp: a key, no partial alpha
        if (c16 && atest) s.mag = s.min = abi::PipeFilter::kNearest; // the alpha test at 16 bpp is a key of every texture
    };
    g_rig.caps = {}, d.base.pipe_caps(&d.base, g_rig.caps);

    g_rig.open = [device] { open_card(device); };
    g_rig.finish = [] {
        fb::wait_idle(&g_tr);
        check(!g_emu.busy && !g_tr.dead, "%s: engine not idle", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[240];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        const double per = g_tr.triangles ? static_cast<double>(g_emu.triangles + g_emu.vtx_triangles) / static_cast<double>(g_tr.triangles) : 0.0;
        snprintf(s, sizeof(s), "%lu triangles, %lu edge and %lu vertex setups (%.2f per triangle), %lu pixels, %lu writes, %lu FIFO checks, %lu fills, %lu copies, %u texture copies",
                 n(g_tr.triangles), n(g_emu.triangles), n(g_emu.vtx_triangles), per, n(g_emu.pixels), n(g_emu.writes), n(g_tr.fifo_waits), n(g_emu.fills), n(g_emu.copies),
                 static_cast<uint32_t>(g_tr.copies_.size()));
        return std::string(s);
    };
}

// Every clock the X driver allows has PLL settings within its 750 kHz
void test_pll() {
    g_where = "PLL";
    uint32_t bad = 0, worst = 0;
    for (uint32_t khz = 12000; khz <= 230000; khz += 125) {
        uint32_t n, m, k, got;
        const uint32_t startk = khz >= 100000 ? 0 : khz >= 50000 ? 1 : 2;
        if (!fb::pll_values(khz, n, m, k, got) || n > 255 || m < 1 || m > 63 || k < startk || k > 2) {
            ++bad;
            continue;
        }
        const uint32_t f = (n + 8) * 14318 / ((m + 2) << k), e = f > khz ? f - khz : khz - f;
        bad += f != got || e >= 750;
        worst = std::max(worst, e);
    }
    check(!bad, "PLL: %u clocks without settings, largest error %u kHz", bad, worst);
}

std::vector<uint8_t> edid_1024x768() {
    std::vector<uint8_t> e(128);
    const uint8_t head[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x52, 0x62, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x0e, 30, 23, 0x78, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    const uint8_t dtd[18] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88, 0x36, 0x00, 0x2c, 0x01, 0x11, 0x00, 0x00, 0x18};
    memcpy(&e[54], dtd, sizeof(dtd));
    for (int i = 72; i < 126; i += 18) e[i + 3] = 0x10;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

// The EDID through CR37, the preferred mode, then 1024x768 at every depth: CRTC, the extension registers, PLL, palette
void test_display() {
    open_card();
    g_where = "display";
    g_emu.cr[fb::kCrSpr] = 0x04; // 8 MB
    g_tr.base.vram_bytes = g_tr.vram = fb::vram_size(g_tr.io);
    check(g_tr.vram == 8u << 20, "video memory from CR1F: %u KB", g_tr.vram >> 10);
    g_emu.ddc = emu::DdcSlave{}, g_emu.ddc.edid = edid_1024x768();
    check(fb::display_init(&g_tr), "display init");
    fb::FbDev& b = g_tr.base;
    check(b.edid_len == 128 && !memcmp(b.edid_data, g_emu.ddc.edid.data(), 128), "EDID through DDC: %u bytes", static_cast<uint32_t>(b.edid_len));
    check(b.width == 1024 && b.height == 768 && b.bpp == 16, "preferred mode %ux%u at %u bpp (32 leaves too little of 8 MB)", b.width, b.height, b.bpp);
    for (const uint32_t depth : {8u, 15u, 16u, 24u, 32u}) {
        check(fb::tr_set_mode(&b, 1024, 768, depth), "mode at depth %u", depth);
        const uint32_t cpp = fb::depth_bpp(depth) / 8, pitch = 1024 * cpp, offset = pitch / 8;
        check(b.depth() == depth && b.pitch == pitch && b.fb_bytes == size_t{pitch} * 768, "depth %u: screen format", depth);
        fb::modes::ModeTiming m;
        check(fb::modes::mode_pick(&g_tr.edid_info, 1024, 768, fb::max_clock(depth), m) && m.clock == 65000, "depth %u: the EDID mode", depth);
        fb::vga::Crtc c;
        fb::vga::crtc_from_mode(m, offset, c);
        uint32_t crtc_bad = 0;
        for (uint32_t i = 0; i < 25; ++i) crtc_bad += i != 0x11 && i != 0x0c && i != 0x0d && g_emu.cr[i] != c.r[i];
        check(!crtc_bad && (g_emu.cr[0x11] & 0x7f) == (c.r[0x11] & 0x7f), "depth %u: %u CRTC registers", depth, crtc_bad);
        check(g_emu.cr[0x13] == (offset & 0xff) && (g_emu.cr[fb::kCrAddCol] & 0x30) == ((offset >> 4) & 0x30), "depth %u: offset %u", depth, offset);
        static constexpr uint8_t kBus[5] = {0x00, 0x05, 0x05, 0x29, 0x09}, kDac[5] = {0x00, 0x10, 0x30, 0xd0, 0xd0};
        const uint32_t i = depth == 8 ? 0 : depth == 15 ? 1 : depth == 16 ? 2 : depth == 24 ? 3 : 4;
        check(g_emu.cr[fb::kCrPixelBus] == kBus[i] && g_emu.dac_hidden == kDac[i], "depth %u: pixel bus %x, DAC %x", depth, g_emu.cr[fb::kCrPixelBus], g_emu.dac_hidden);
        check((g_emu.gr[fb::kGrMiscExt] & 0x0f) == (depth == 32 ? 0x0a : 0x02) && (g_emu.gr[fb::kGrMiscExt] & 0x10), "depth %u: GR0F %x", depth, g_emu.gr[fb::kGrMiscExt]);
        uint32_t n, pm, k, got;
        check(fb::pll_values(depth == 32 ? 130000 : 65000, n, pm, k, got) && g_emu.sr[fb::kSrClockLow] == n && g_emu.sr[fb::kSrClockHigh] == ((pm & 0x3f) | k << 6) &&
                  (g_emu.misc & 0x0c) == 0x08, "depth %u: pixel clock", depth);
        check(g_emu.cr[fb::kCrGraphEng] == 0x80 && (g_emu.cr[fb::kCrPci] & 0x07) == 0x07 && g_emu.cr[fb::kCrLinear] == 0x20, "depth %u: engine, MMIO, aperture", depth);
        check(!g_emu.cr[0x0c] && !g_emu.cr[0x0d] && !(g_emu.cr[fb::kCrCrtcStartHi] & 0x20) && !(g_emu.cr[fb::kCrHiOrd] & 7), "depth %u: start 0", depth);
        uint32_t pal_bad = 0;
        for (uint32_t p = 0; p < 256; ++p) {
            const uint32_t want = fb::dac_ramp(depth, p);
            pal_bad += g_emu.pal[p][0] != (want >> 18 & 63) || g_emu.pal[p][1] != (want >> 10 & 63) || g_emu.pal[p][2] != (want >> 2 & 63);
        }
        check(!pal_bad, "depth %u: %u palette entries", depth, pal_bad);
        // the 2D hooks take the screen's pixel size; none at 24 bits per pixel
        const uint32_t px = depth == 8 ? 0x5a : depth == 32 ? 0x123456 : 0x7bcd;
        const bool filled = b.hw_fill_rect(&b, 4096, 1024, 3, 2, 5, 4, px);
        fb::wait_idle(&g_tr);
        if (depth == 24) {
            check(!filled, "no 2D at 24 bits per pixel");
            continue;
        }
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 12; ++x) {
                uint32_t v = 0;
                memcpy(&v, &g_emu.vram[4096 + (y * 1024 + x) * cpp], cpp);
                wrong += v != (x >= 3 && x < 8 && y >= 2 && y < 6 ? px : 0u);
            }
        check(filled && !wrong, "depth %u: %u pixels of a fill", depth, wrong);
        std::fill(g_emu.vram.begin(), g_emu.vram.begin() + (1 << 20), 0);
    }
    check(!fb::tr_set_mode(&b, 1024, 768, 12) && b.depth() == 32, "no 12 bit depth");
    check(fb::tr_set_scanout(&b, 0x300000, true) && g_emu.start == 0x300000 && !g_emu.flip_reads, "scanout with the retrace");
    check(b.hw_queue_scanout(&b, 0x100000) && b.hw_scanout_pending(&b), "queued flip pending");
    for (uint32_t i = 0; i < 4 && b.hw_scanout_pending(&b); ++i) {}
    check(!b.hw_scanout_pending(&b) && g_emu.start == 0x100000, "queued flip latched");
}

// Raw fills and copies of 1, 2 and 4 byte pixels with masks, past the 2048 rows and columns of the engine, and overlapping
void test_areas(uint32_t rounds) {
    g_rig.open();
    g_where = g_rig.name + ", areas";
    std::vector<uint8_t> want = g_emu.vram;
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t cpp = 1u << rnd(3), px = 8 * (1 + rnd(one_in(8) ? 511 : 40)), pitch = px * cpp;
        const uint32_t base = cpp * (1 + rnd(200000)), w = 1 + rnd(std::min(px, one_in(6) ? 4096u : 64u)), h = 1 + rnd(one_in(8) ? 2600 : 40);
        const uint32_t x = rnd(px - w + 1), y = rnd(40);
        const fb::Surf2d s{base, pitch, cpp};
        if (uint64_t{base} + uint64_t{y + h + 40} * pitch > kVram) continue;
        bool ok;
        if (rnd(2)) {
            const uint32_t value = rnd(~0u), mask = one_in(3) ? rnd(~0u) : ~0u, all = cpp == 4 ? ~0u : (1u << 8 * cpp) - 1;
            ok = fb::fill_2d(&g_tr, s, x, y, w, h, value, mask);
            for (uint32_t r = 0; r < h; ++r)
                for (uint32_t c = 0; c < w; ++c) {
                    uint8_t* p = &want[base + (y + r) * pitch + (x + c) * cpp];
                    uint32_t v = 0;
                    memcpy(&v, p, cpp);
                    v = (v & ~mask & all) | (value & mask & all);
                    memcpy(p, &v, cpp);
                }
        } else {
            const uint32_t sx = rnd(px - w + 1), sy = one_in(2) ? y + rnd(3) - std::min(y, 1u) : rnd(40);
            for (uint32_t i = 0; i < 2048; ++i) want[base + rnd((sy + h) * pitch)] = static_cast<uint8_t>(rnd(256));
            g_emu.vram = want;
            std::vector<uint8_t> rows(size_t{w} * cpp * h);
            for (uint32_t r = 0; r < h; ++r) memcpy(&rows[size_t{r} * w * cpp], &want[base + (sy + r) * pitch + sx * cpp], w * cpp);
            for (uint32_t r = 0; r < h; ++r) memcpy(&want[base + (y + r) * pitch + x * cpp], &rows[size_t{r} * w * cpp], w * cpp);
            ok = fb::copy_2d(&g_tr, s, x, y, s, sx, sy, w, h);
        }
        g_rig.finish();
        if (!check(ok && g_emu.vram == want, "%s %u: %u bytes per pixel, %ux%u at %u,%u, pitch %u", g_where.c_str(), round, cpp, w, h, x, y, px)) return;
    }
    check(!fb::fill_2d(&g_tr, {0, 1004 * 4, 4}, 0, 0, 8, 8, 0, ~0u) && !fb::fill_2d(&g_tr, {0, 8200 * 2, 2}, 0, 0, 8, 8, 0, ~0u), "pitches of 1004 and 8200 pixels refused");
}

// The pixel word and the texture key of a 3D state are switched off before 2D
void test_2d_after_3d() {
    g_rig.open();
    g_where = "2D after 3D";
    g_emu.pixel = fb::kOpPixelFog, g_emu.tex_key = true, g_tr.state_3d = true;
    check(fb::fill_2d(&g_tr, {0, 64, 4}, 0, 0, 4, 4, 1, ~0u), "fill");
    g_rig.finish();
    check(g_emu.pixel == fb::kOpPixelPlain && !g_emu.tex_key && !g_tr.state_3d, "plain pixel word, key off");
}

// A busy engine that a reset brings back, and one that stays busy
void test_lockup() {
    for (const bool recovers : {true, false}) {
        g_rig.open();
        g_where = recovers ? "lockup, reset" : "lockup";
        static bool reset_ok;
        static uint32_t resets;
        resets = 0;
        g_tr.base.gpu_reset = [](fb::FbDev*, const fb::GpuReset& r) { reset_ok = r.ok, ++resets; };
        check(fb::fill_2d(&g_tr, {0, 64, 4}, 0, 0, 4, 4, 1, ~0u), "fill");
        g_stuck = true;
        if (!recovers) g_emu.error = [](const std::string&) {};
        if (!recovers) g_tr.io.out = [](void*, uintptr_t a, uint8_t v) { g_emu.vga_out(static_cast<uint32_t>(a - g_tr.mmio), v); };
        const bool idle = fb::wait_idle(&g_tr);
        check(resets == 1 && reset_ok == recovers && idle == recovers && g_tr.dead == !recovers && g_tr.base.hw_lost == !recovers, "%s: reset reported", g_where.c_str());
        g_stuck = false;
    }
}

// The vendor encoder bit exact against the setup vectors of the reference model (tools/trident/trsetup.py)
void test_setup_vectors() {
#ifdef HAVE_VECTORS
    g_where = "setup vectors";
    uint32_t bad = 0, n = 0;
    for (const setup_vec& c : setup_vecs) {
        const setup_mode& m = setup_modes[c.mode];
        fb::SetupState st;
        st.z = m.z, st.color = m.color, st.flat = m.flat, st.tex = m.tex, st.perspective = m.persp;
        st.log2w = static_cast<uint32_t>(m.log2w), st.log2h = static_cast<uint32_t>(m.log2h), st.levels = static_cast<uint32_t>(m.levels);
        fb::SetupVertex v[3];
        for (uint32_t k = 0; k < 3; ++k) v[k] = {c.v[k][0], c.v[k][1], c.v[k][2], c.v[k][3], c.argb[k], c.v[k][4], c.v[k][5], 0xff000000u};
        uint32_t w[fb::kSetupMaxWords];
        const uint32_t got = fb::setup_vendor(st, v, w, true);
        ++n;
        if (got != c.n || memcmp(w, c.w, got * 4)) {
            if (bad++ < 3) {
                printf("  vector %u mode %u: %u words, want %u\n   ", n - 1, c.mode, got, c.n);
                for (uint32_t i = 0; i < got; ++i) printf(" %08x", w[i]);
                printf("\n   ");
                for (uint32_t i = 0; i < c.n; ++i) printf(" %08x", c.w[i]);
                printf("\n");
            }
        }
    }
    check(!bad, "setup vectors: %u of %u differ", bad, n);
#else
    printf("setup vectors: mesa-remeber/tools not on the include path, skipped\n");
#endif
}

// The register writes the vendor HAL made for each render state (tools/trident-encode-vectors.h) through the model:
// accepted, the triangles closed, pixels drawn
void test_encode_vectors() {
#ifdef HAVE_VECTORS
    for (const vec_case& c : vec_cases) {
        open_card();
        g_where = std::string("encode vector ") + c.name;
        for (uint32_t i = 0; i < 0x40000; ++i) g_emu.vram[c.tex_base + i] = static_cast<uint8_t>(i * 7 + (i >> 9));
        for (uint32_t i = 0; i < VEC_WIDTH * VEC_HEIGHT * 2; i += 2) g_emu.vram[VEC_DEPTH_BASE + i + 1] = 0xff;
        uint32_t n = 0;
        auto run = [&](const vec_write* w, uint32_t count) {
            for (uint32_t i = 0; i < count; ++i, ++n) {
                if (!(n & 7)) (void)g_emu.read(fb::kStatus);
                g_emu.write(w[i].reg, w[i].val);
            }
        };
        run(c.state, c.nstate), run(c.draw, c.ndraw);
        for (int i = 0; i < 3; ++i) (void)g_emu.read(fb::kStatus);
        uint32_t closes = 0;
        for (uint32_t i = 0; i < c.ntri; ++i) closes += c.tri[i] == fb::kSetupClose;
        check(g_emu.triangles == closes && !g_emu.in_tri && !g_emu.need, "%s: %lu of %u triangles closed", g_where.c_str(), static_cast<unsigned long>(g_emu.triangles), closes);
        check(g_emu.pixels > 0 || c.tex_key, "%s: no pixel drawn", g_where.c_str());
    }
#endif
}

// The vertex setup encoder bit exact against the vectors of the reference model (tools/trident/vsetup.py, which matches
// the vendor HAL), the vendor's batches through the card model
void test_vsetup_vectors() {
#ifdef HAVE_VSETUP_VECTORS
    g_where = "vertex setup vectors";
    uint32_t bad = 0, n = 0;
    auto state = [](const vtx_mode& m) {
        fb::SetupState st;
        st.z = m.z, st.color = m.color, st.flat = m.flat, st.tex = m.tex, st.perspective = m.persp;
        st.log2w = static_cast<uint32_t>(m.log2w), st.log2h = static_cast<uint32_t>(m.log2h);
        return st;
    };
    for (const vtx_vec& c : vtx_vecs) {
        const fb::SetupState st = state(vtx_modes[c.mode]);
        fb::SetupVertex v[3];
        for (uint32_t k = 0; k < 3; ++k) {
            float f[7];
            for (uint32_t j = 0; j < 7; ++j) f[j] = fb::fm::from_bits(c.v[k][j]);
            v[k] = {f[0], f[1], f[2], f[3], c.v[k][4], f[5], f[6], 0};
        }
        uint32_t w[fb::kVtxMaxWords];
        const uint32_t got = fb::setup_vtx(st, v, w, true);
        ++n;
        if (got != c.n || memcmp(w, c.w, got * 4)) {
            if (bad++ < 3) {
                printf("  vector %u mode %s: %u words, want %u\n   ", n - 1, vtx_modes[c.mode].name, got, c.n);
                for (uint32_t i = 0; i < got; ++i) printf(" %08x", w[i]);
                printf("\n   ");
                for (uint32_t i = 0; i < c.n; ++i) printf(" %08x", c.w[i]);
                printf("\n");
            }
        }
    }
    check(!bad, "vertex setup vectors: %u of %u differ", bad, n);
    // the vendor's framing: fire word, mode words with their vertices, the close word
    for (const vtx_batch& b : vtx_batches) {
        open_card();
        g_where = std::string("vertex setup batch ") + vtx_modes[b.mode].name;
        g_emu.write(fb::kCmd, fb::kOpDstBpp | 1), g_emu.write(fb::kCmd, fb::kOpPitch | 640u << 16 | 640u);
        const vtx_mode& m = vtx_modes[b.mode];
        if (m.tex) { // a wrapped 16 bpp texture at 1 MB
            g_emu.texfmt = fb::kOpTexFmt | fb::kTexFmtWrap | static_cast<uint32_t>(m.log2w) | static_cast<uint32_t>(m.log2h) << 4;
            g_emu.texmode = fb::kOpTexMode | (m.persp ? fb::kTexModePerspective : 0u);
            g_emu.D(fb::kTexBase) = 1u << 20;
        }
        if (m.tex && m.color) g_emu.pixel = fb::kOpPixelModulate;
        for (uint32_t i = 0; i < b.nwrites; ++i) {
            if (!(i & 7)) (void)g_emu.read(fb::kStatus);
            g_emu.write(b.writes[i][0], b.writes[i][1]);
        }
        for (int i = 0; i < 3; ++i) (void)g_emu.read(fb::kStatus);
        uint32_t modes = 0;
        for (uint32_t i = 0; i < b.nwrites; ++i) modes += b.writes[i][0] == fb::kVtxMode && b.writes[i][1] != fb::kVtxClose;
        check(g_emu.vtx_triangles == modes && !g_emu.vtx_open, "%s: %lu of %u triangles", g_where.c_str(), static_cast<unsigned long>(g_emu.vtx_triangles), modes);
        check(g_emu.pixels > 0, "%s: no pixel drawn", g_where.c_str());
    }
#endif
}

// The GL encoder: fans of slivers around a centre cover every pixel centre of the polygon once
void test_coverage(uint32_t rounds) {
    open_card();
    g_where = "coverage";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt);
    st->blend[0].logic = true, st->blend[0].logic_op = abi::PipeLogicOp::kXor; // twice drawn pixels go back
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t n = 3 + rnd(40);
        std::vector<float> data;
        const float cx = frnd(40, kW - 40), cy = frnd(40, kH - 40), r = frnd(5, 120);
        std::vector<std::pair<float, float>> ring;
        for (uint32_t i = 0; i < n; ++i) {
            const float a = 6.2831853f * (static_cast<float>(i) + frnd(0, 0.9f)) / static_cast<float>(n);
            ring.push_back({cx + r * std::cos(a), cy + r * std::sin(a)});
        }
        for (uint32_t i = 0; i < n; ++i)
            for (const auto& p : {std::make_pair(cx, cy), ring[i], ring[(i + 1) % n]}) {
                const fb::tnl::Vertex v = {p.first, p.second, 0.5f, 1.0f, 0xffffffffu, 0xff000000u};
                const size_t at = data.size();
                data.resize(at + 6), memcpy(&data[at], &v, sizeof(v));
            }
        fb::tnl::Batch b;
        b.data = data.data(), b.verts = n * 3, b.stride = 6;
        std::fill(g_emu.vram.begin() + kColorAt, g_emu.vram.begin() + kColorAt + kW * kH * 4, 0);
        check(dev()->draw_tris(dev(), *st, b), "draw");
        g_rig.finish();
        uint32_t bad = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const double px = x + 0.5, py = y + 0.5;
                bool in = false;
                for (uint32_t i = 0, j = n - 1; i < n; j = i++) {
                    const double xi = ring[i].first, yi = ring[i].second, xj = ring[j].first, yj = ring[j].second;
                    if ((yi > py) != (yj > py) && px < (xj - xi) * (py - yi) / (yj - yi) + xi) in = !in;
                }
                uint32_t v;
                memcpy(&v, &g_emu.vram[kColorAt + (y * kW + x) * 4], 4);
                bad += (v == ~0u) != in || (v && v != ~0u);
            }
        if (!check(bad <= n, "coverage %u: %u of the pixels of a %u sided polygon wrong", round, bad, n)) return;
    }
}

// A texture one to one on a quad of its size: every texel at its pixel
void test_quad() {
    open_card();
    for (const auto& [w, h, fmt] : {std::tuple{128u, 64u, PipeFmt::kB8G8R8A8Unorm}, std::tuple{16u, 16u, PipeFmt::kB8G8R8A8Unorm}, std::tuple{128u, 32u, PipeFmt::kB5G6R5Unorm}}) {
        g_where = "quad " + std::to_string(w) + "x" + std::to_string(h);
        P::TexBinding b;
        b.tex = make_texture(PipeTexTarget::k2D, w, h, fmt, 1, kTexAt), b.samp.mip = abi::PipeMipFilter::kNone, b.samp.mag = b.samp.min = abi::PipeFilter::kNearest;
        const uint32_t bad = quad_differs(b, 0, 0, static_cast<float>(w), static_cast<float>(h), 1);
        if (bad) {
            const std::vector<uint32_t> hw = pixels(window(PipeFmt::kB8G8R8A8Unorm, kColorAt), true), sw = pixels(window(PipeFmt::kB8G8R8A8Unorm, kColorAt), false);
            for (uint32_t y = 0, shown = 0; y < h && shown < 6; ++y)
                for (uint32_t x = 0; x < w && shown < 6; ++x)
                    if (hw[y * kW + x] != sw[y * kW + x]) printf("  %u,%u: card %08x software %08x\n", x, y, hw[y * kW + x], sw[y * kW + x]), ++shown;
        }
        check(!bad && g_notes.empty(), "%s: %u pixels differ", g_where.c_str(), bad);
    }
}

// A mesh of small triangles as applications draw it, depth tested, smooth colours or a mipmapped texture in perspective:
// the setups per triangle (the vertex setup's case) and the picture against the software pipe; a 565 texture at 16 bpp
// (what libGL stores with PipeCaps::fixed_tex_rgb) is sampled without a copy
void test_mesh() {
    open_card();
    g_tr.base.bpp = 16;
    abi::PipeCaps caps{};
    g_tr.base.pipe_caps(&g_tr.base, caps);
    check(caps.fixed_tex_rgb == static_cast<uint32_t>(PipeFmt::kB5G6R5Unorm), "%s: fixed_tex_rgb %u at 16 bpp", g_rig.name.c_str(), caps.fixed_tex_rgb);
    for (const uint32_t kind : {0u, 1u, 2u}) {
        const bool textured = kind != 0;
        g_where = g_rig.name + (kind == 2 ? ", 565 textured mesh" : textured ? ", textured mesh" : ", smooth mesh");
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt), st->zs = window(PipeFmt::kZ16Unorm, g_rig.depth_at);
        st->ds.depth_test = st->ds.depth_write = true, st->ds.depth_func = abi::PipeCompare::kLess;
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks, c.depth = 1.0f;
        clear_both(*st, c);
        P::TexBinding& tb = st->tex[1][0];
        if (textured) {
            f->unit[0].flags = abi::kPipeEnvEnable;
            plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
            tb.tex = make_texture(PipeTexTarget::k2D, 64, 64, kind == 2 ? PipeFmt::kB5G6R5Unorm : PipeFmt::kB8G8R8A8Unorm, 7, kTexAt);
            tb.samp.mip = abi::PipeMipFilter::kNearest, tb.samp.mag = tb.samp.min = abi::PipeFilter::kNearest;
        }
        // a plane leaning back: 12 x 10 pixel cells, depth and 1/w smooth over it
        const uint32_t units = textured ? 1 : 0, stride = 6 + 4 * units, cols = 24, rows = 18;
        std::vector<float> data;
        auto vertex = [&](uint32_t i, uint32_t j) {
            const float x = 16.0f + 12.0f * static_cast<float>(i), y = 12.0f + 10.0f * static_cast<float>(j), w = 1.0f + static_cast<float>(j) / 12.0f;
            const uint32_t r = 40 + 8 * i, g = 30 + 12 * j, b = 200 - 5 * (i + j);
            const fb::tnl::Vertex v = {x, y, 0.3f + 0.0005f * x + 0.0003f * y, 1.0f / w, 0xff000000u | r << 16 | g << 8 | b, 0xff000000u};
            const size_t at = data.size();
            data.resize(at + stride), memcpy(&data[at], &v, sizeof(v));
            if (units) data[at + 6] = static_cast<float>(i) / 6.0f, data[at + 7] = static_cast<float>(j) / 6.0f, data[at + 8] = 0, data[at + 9] = 1;
        };
        for (uint32_t j = 0; j < rows; ++j)
            for (uint32_t i = 0; i < cols; ++i)
                for (const uint32_t k : {0u, 1u, 2u, 2u, 1u, 3u}) vertex(i + (k & 1), j + (k >> 1));
        fb::tnl::Batch b;
        b.data = data.data(), b.verts = static_cast<uint32_t>(data.size() / stride), b.stride = stride, b.units = units;
        const uint64_t tris = g_tr.triangles, edge = g_emu.triangles, vtx = g_emu.vtx_triangles, copies = g_tr.copies_.size();
        g_notes.clear();
        check(dev()->draw_tris(dev(), *st, b), "%s: draw", g_where.c_str());
        on_reference(*st, nullptr, &b);
        g_rig.finish();
        const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false);
        const uint32_t tol = 18 + (textured ? 2 + texel_step(tb.tex, tb.tex.levels - 1) : 0);
        uint32_t bad = 0, drawn = 0;
        for (uint32_t i = 0; i < kW * kH; ++i) bad += distance(PipeFmt::kB5G6R5Unorm, hw[i], sw[i]) > tol, drawn += (sw[i] & 0xffffffu) != 0;
        // the outline of the mesh lies edge_band off
        const uint32_t band = static_cast<uint32_t>(g_rig.edge_band * 2 * (12 * cols + 10 * rows + 2));
        const uint64_t n = g_tr.triangles - tris, ne = g_emu.triangles - edge, nv = g_emu.vtx_triangles - vtx;
        printf("%s: %lu triangles, %lu edge and %lu vertex setups (%.2f per triangle), %u pixels differ\n", g_where.c_str(), static_cast<unsigned long>(n), static_cast<unsigned long>(ne),
               static_cast<unsigned long>(nv), n ? static_cast<double>(ne + nv) / static_cast<double>(n) : 0.0, bad);
        check(drawn > 12 * cols * 10 * rows * 9 / 10 && bad <= band && g_notes.empty(), "%s: %u of %u pixels differ", g_where.c_str(), bad, drawn);
        if (kind == 2 && !g_exact) // exact_setup copies nearest textures enlarged
            check(g_tr.copies_.size() == copies, "%s: %lu texture copies for a texture in the target format", g_where.c_str(), static_cast<unsigned long>(g_tr.copies_.size() - copies));
    }
}

// What the hardware has not is named
void test_notes() {
    open_card();
    const P::Texture tex = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    auto run = [&](const char* name, bool t, auto&& set) { expect_note(name, t ? &tex : nullptr, [] { return g_tr.triangles; }, set); };
    run("blend factor", false, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kConstColor; });
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kSubtract; });
    run("separate alpha blending", false, [](P::State& s, P::Fixed&) { s.blend[0].src_a = abi::PipeBlendFactor::kZero; });
    run("stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true; });
    run("colour mask", false, [](P::State& s, P::Fixed&) { s.blend[0].color_mask = 5; });
    run("polygon stipple", false, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple; });
    run("fog on a target with alpha", false, [](P::State& s, P::Fixed& f) { s.blend[0].enable = false, f.fog = abi::PipeFog::kLinear; });
    run("vertex alpha varying in a blended untextured triangle", false, [](P::State& s, P::Fixed&) {
        s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kSrcAlpha, s.blend[0].dst_rgb = s.blend[0].dst_a = abi::PipeBlendFactor::kOneMinusSrcAlpha;
    });
    run("texture environment", true, [](P::State&, P::Fixed& f) { classic_env(f.unit[0].env, kBlendEnv, 1); });
    run("texture modulate with blending or alpha test", true, [](P::State& s, P::Fixed& f) {
        classic_env(f.unit[0].env, kModulateEnv, 1), s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kDstColor;
    });
    run("fog with textures, blending or alpha test", true, [](P::State& s, P::Fixed& f) { s.blend[0].enable = false, f.fog = abi::PipeFog::kLinear; });
    run("different wraps of the two texture axes", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClampToEdge; });
    run("texture border", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClampToBorder; });
    run("depth buffer other than 16 bits at the pitch of the colour pixels", false, [](P::State& s, P::Fixed&) { s.ds.depth_test = true; });
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_pll(), test_display(), test_2d_after_3d(), test_lockup();
    for (const uint16_t device : {fb::kDev9750, fb::kDev9850}) {
        open_card(device);
        test_areas(rounds), test_2d(rounds);
    }
    test_setup_vectors(), test_vsetup_vectors(), test_encode_vectors(), test_notes();
    const char* only = getenv("TRIDENT_MODE"); // vendor or exact: the 3D tests of one setup
    for (const bool exact : {false, true}) { // the vendor's setup by default, the GL encoder of exact_setup
        if (only && strcmp(only, exact ? "exact" : "vendor")) continue;
        g_exact = exact;
        if (exact) test_coverage(rounds);
        test_quad();
        open_card();
        test_upload(), test_levels(), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod(), test_mesh();
    }
    printf("TRIDENT TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
