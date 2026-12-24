// Host test of the VPro driver: the words it sends to a model of the board give the memory the software pipe and the 2D
// reference give; identification, display set, DDC, timing loads, PLL, cursor and gamma against the DBE registers; the
// fixed-function pipe against the software pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/sgi-vpro/driver.cc"
#include "drivers/sgi-vpro/vpro_display.cc"
#include "drivers/sgi-vpro/vpro_dma.cc"
#include "drivers/sgi-vpro/vpro_2d.cc"
#include "drivers/sgi-vpro/vpro_3d.cc"
#include "drivers/sgi-vpro/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

static emu::Card g_emu;

namespace fb::vpro {
uint32_t r32(uintptr_t, uint32_t off) { return g_emu.r32(off); }
void w32(uintptr_t, uint32_t off, uint32_t v) { g_emu.w32(off, v); }
void w64(uintptr_t, uint32_t off, uint64_t v) { g_emu.w64(off, v); }
} // namespace fb::vpro

namespace {

namespace V = fb::vpro;
using V::g_vpro;

constexpr uint32_t kHostBytes = 16u << 20;
constexpr uint32_t kBuzzB = 0x9c013001u, kBuzzA1 = 0x1c013001u;
constexpr uint32_t kStrapAmi = 1u << 24, kStrapIcs = 0;

std::vector<uint8_t> g_host(kHostBytes), g_hwr, g_desc, g_stage;
std::vector<uint8_t> g_edid;
uint32_t g_widget = kBuzzB, g_strap = kStrapAmi;

void dma_buf(std::vector<uint8_t>& v, uint32_t bytes, uint64_t bus, V::DmaBuf& b) {
    v.assign(bytes, 0);
    b.va = v.data(), b.bus = bus, b.bytes = bytes;
    g_emu.map(bus, v.data(), bytes);
}

// The host pages in runs of 1 to 64 pages at shuffled bus addresses: descriptors split where the runs end
void host_pages(V::VproDev& d) {
    const uint32_t n = kHostBytes / 4096;
    std::vector<std::pair<uint32_t, uint32_t>> runs;
    for (uint32_t p = 0; p < n;) {
        const uint32_t len = std::min(n - p, 1 + rnd(64));
        runs.emplace_back(p, len), p += len;
    }
    for (size_t i = runs.size(); i > 1; --i) std::swap(runs[i - 1], runs[rnd(static_cast<uint32_t>(i))]);
    (void)d.host_bus.resize(n);
    uint64_t bus = 0x0000004000000000ull + 4096 * rnd(4096);
    for (const auto& [p, len] : runs) {
        for (uint32_t i = 0; i < len; ++i) d.host_bus[p + i] = bus + 4096ull * i;
        g_emu.map(bus, g_host.data() + size_t{p} * 4096, size_t{len} * 4096);
        bus += 4096ull * (len + 1 + rnd(3));
    }
}

bool open_card(uint32_t prom_w = 1280, uint32_t prom_h = 1024) {
    g_emu = emu::Card{};
    g_emu.widget_id = g_widget, g_emu.strap = g_strap, g_emu.mem_bytes = uint64_t{32} << 20;
    g_emu.error = [](const std::string& s) { check(false, "board: %s (%s)", s.c_str(), g_where.c_str()); };
    g_emu.ddc.mem.assign(256, 0xff);
    std::copy(g_edid.begin(), g_edid.end(), g_emu.ddc.mem.begin());
    g_emu.reset_board(prom_w, prom_h);
    std::fill(g_host.begin(), g_host.end(), 0);
    V::VproDev& d = g_vpro;
    d = V::VproDev{};
    d.mmio = 0x10000000;
    host_pages(d);
    dma_buf(g_hwr, 2 * V::kHwrBytes, 0x200000008000ull, d.hwr_mem);
    dma_buf(g_desc, 0x10000, 0x300000000000ull, d.desc);
    dma_buf(g_stage, 0x40000, 0x310000000000ull, d.stage);
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_host.data()), d.base.vram_bytes = kHostBytes;
    d.base.mode_missing = on_missing;
    const bool ok = V::setup(&d);
    check(ok, "setup of the board (%s)", g_where.c_str());
    g_rig.name = std::string("VPro ") + d.model, g_rig.dev = &d.base, g_rig.vram = &g_host, g_rig.units = 1;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv | 1u << kAddEnv;
    // depth and stencil are the Z/S word of the 8-byte pixel, whatever the colour
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ24UnormS8Uint; };
    // EyeZ24 keeps 18 mantissa bits, 32 steps of unorm24 from depth 0.5 on: a compare within one step, the readback
    // in the middle of it
    g_rig.z24_tolerance = 48;
    // the board's level of detail of perspective triangles is not known (I)
    g_rig.persp_mip = false;
    // no fog of the eye distance, no colour sum (a third of the scenes in software) and no wrapping stencil operations
    g_rig.scene = [](P::State& st, P::Fixed& f) {
        if (!one_in(3)) f.fog = abi::PipeFog::kOff, f.frag_flags &= ~abi::kPipeFragColorSum, f.light_flags &= ~abi::kPipeLtSepSpecular;
        auto sat = [](abi::PipeStencilOp& o) {
            if (o == abi::PipeStencilOp::kIncrWrap) o = abi::PipeStencilOp::kIncrSat;
            if (o == abi::PipeStencilOp::kDecrWrap) o = abi::PipeStencilOp::kDecrSat;
        };
        for (P::Stencil* s : {&st.ds.front, &st.ds.back}) sat(s->fail), sat(s->zfail), sat(s->zpass);
    };
    // the alpha test reference has 12 bits (Mesa, libGLcore)
    g_rig.alpha_bits = 12;
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [] { open_card(); };
    g_rig.finish = [] {
        V::hw_wait_idle_hook(dev());
        dev()->pipe_cpu_wrote(dev(), 0, kHostBytes);
        check(!g_vpro.dead && g_emu.posted.empty() && g_emu.dma_queue.empty(), "%s: board not idle", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[320];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu words, %lu rectangles, %lu stippled, %lu copies, %lu triangles, %lu clears, %lu descriptors (%lu depth/stencil, %lu texture), %lu DMA bytes, %lu tokens",
                 n(g_emu.words), n(g_emu.quads), n(g_emu.stipples), n(g_emu.copies), n(g_emu.triangles), n(g_emu.clears), n(g_emu.descs), n(g_emu.zs_descs), n(g_emu.tex_descs),
                 n(g_emu.dma_bytes), n(g_emu.tokens));
        return std::string(s);
    };
    return ok;
}

std::vector<uint8_t> edid_1024x768() {
    std::vector<uint8_t> e(128);
    const uint8_t head[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x38, 0xa3, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x0e, 30, 23, 0x78, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    const uint8_t dtd[18] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88, 0x36, 0x00, 0x2c, 0x01, 0x11, 0x00, 0x00, 0x18};
    memcpy(&e[54], dtd, sizeof(dtd));
    for (int i = 72; i < 126; i += 18) e[i + 3] = 0x10;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

// Widget ID and strap word make the model, memory size and PLL
void test_identify() {
    struct M {
        uint32_t widget, strap;
        const char* model;
        uint32_t mib;
    } const ms[] = {{0x1c013001, 0x00000000, "V6", 32}, {0x9c013001, 0x01000000, "V10", 32}, {0x2c013001, 0x80000000, "V8", 128},
                    {0xac013001, 0x81000000, "V12", 128}, {0x3c013001, 0x40000000, "VPRO", 64}, {0x9c013001, 0x41000000, "VPRO+", 64}};
    for (const M& m : ms) {
        g_emu = emu::Card{};
        g_emu.widget_id = m.widget, g_emu.strap = m.strap;
        V::VproDev d;
        d.mmio = 1;
        check(V::identify(&d) && !strcmp(d.model, m.model) && d.mem_bytes == uint64_t{m.mib} << 20 && d.rev == (m.strap >> 24 & 15), "model %s: %s %u MiB",
              m.model, d.model, static_cast<uint32_t>(d.mem_bytes >> 20));
    }
    g_emu = emu::Card{};
    g_emu.widget_id = 0x1c102001;
    V::VproDev d;
    check(!V::identify(&d), "Kona widget is not a VPro");
}

// The X start: display mode table, the screen to the root DID in the overlay, the pool behind main layer and overlay
void test_setup() {
    g_where = "setup";
    g_edid.clear();
    open_card(1280, 1024);
    const V::VproDev& d = g_vpro;
    bool table = true;
    for (uint32_t i = 0; i < 15; ++i) table &= g_emu.dbe[V::dbe_dpy_mode(i)] == V::kMainDid[i];
    for (uint32_t i = 0; i < 5; ++i) table &= g_emu.dbe[V::dbe_dpy_mode(15 + i)] == V::kDb8Did[i] && g_emu.dbe[V::dbe_dpy_mode(32 + i)] == V::kOvlDid[i];
    check(table && g_emu.dbe[V::dbe_dpy_mode(V::kRootDid)] == V::kDpyModeTc, "display mode table");
    check(g_emu.ovl_did == V::kRootDid && g_emu.ovl_quads.size() == 1 && g_emu.ovl_quads[0].x1 == 1280 && g_emu.ovl_quads[0].y1 == 1024 && g_emu.ovl_px == 1280u * 1024,
          "root DID clear: DID %x, %zu rectangles, %llu pixels", g_emu.ovl_did, g_emu.ovl_quads.size(), static_cast<unsigned long long>(g_emu.ovl_px));
    const uint32_t main_units = 80 * 64 * 256 * 8 / 16, ovl = (V::kFbBase + main_units + 0x7ff) & ~0x7ffu, end = (ovl + 80 * 64 * 256 * 2 / 16 + 2047) & ~2047u;
    check(d.ovl_base == ovl && d.pool_base == end && d.pool_end == (32u << 20) / 16 && d.objs.size() == 1 && d.objs[0].main, "board memory: overlay %x pool %x..%x", d.ovl_base,
          d.pool_base, d.pool_end);
    check(d.base.width == 1280 && d.base.height == 1024 && d.base.bpp == 32 && d.keep_prom, "PROM mode kept");
    // other depth codes of the display set have no traced X words
    g_emu.reset_board(1280, 1024);
    g_emu.dbe[V::kDbeDepth] = 3;
    V::VproDev d2;
    d2.mmio = 1, d2.hwr_mem = g_vpro.hwr_mem;
    check(!V::setup(&d2), "display set with 16-byte pixels refused");
}

void test_display() {
    g_where = "display";
    g_edid = edid_1024x768();
    for (const uint32_t strap : {kStrapAmi, kStrapIcs}) {
        g_strap = strap;
        open_card();
        V::VproDev& d = g_vpro;
        fb::FbDev& b = d.base;
        check(b.edid_len == 128 && !memcmp(b.edid_data, g_edid.data(), 128), "EDID through DDC: %u bytes", static_cast<uint32_t>(b.edid_len));
        gpu::Vec<abi::DrmModeInfo> modes;
        b.hw_get_modes(&b, modes);
        bool prom = false, edid = false, big = false;
        for (const abi::DrmModeInfo& m : modes) {
            prom |= m.width == 1280 && m.height == 1024 && (m.flags & abi::kDrmModeFlagCurrent);
            edid |= m.width == 1024 && m.height == 768 && m.clock_khz == 65000;
            big |= m.width > 1280;
        }
        check(prom && edid && !big, "modes: PROM %d, EDID %d, larger than the display set %d", prom, edid, big);
        check(!b.hw_set_mode(&b, 1600, 1200, 32) && !b.hw_set_mode(&b, 1024, 768, 16), "modes the display set has not");
        check(b.hw_set_mode(&b, 1024, 768, 32) && b.width == 1024 && b.height == 768 && b.pitch == 4096 && !d.keep_prom, "mode 1024x768");
        fb::modes::ModeTiming m;
        V::Timing t;
        V::Vtg v;
        check(fb::modes::mode_pick(&V::g_edid, 1024, 768, 202600, m) && (V::timing_of(m, t), V::vtg_build(t, v) == 0), "timing of 1024x768");
        bool frame = true, line = true;
        for (uint32_t i = 0; i < v.frame.size(); ++i) frame &= (g_emu.dbe[V::kDbeFrameTab + i / 2] >> (i & 1 ? 16 : 0) & 0xffff) == v.frame[i];
        for (uint32_t i = 0; i < v.line.size(); ++i) line &= (g_emu.dbe[V::kDbeLineSeq + i / 2] >> (i & 1 ? 16 : 0) & 0xffff) == v.line[i];
        for (uint32_t i = (v.line.size() + 1) / 2; i < 1024; ++i) line &= !g_emu.dbe[V::kDbeLineSeq + i];
        check(frame && line, "frame and line tables (%zu, %zu halfwords)", static_cast<size_t>(v.frame.size()), static_cast<size_t>(v.line.size()));
        const auto& e = g_emu.dbe;
        check(e[V::kDbeWidth] == v.width && e[V::kDbeHeight] == v.height && e[V::kDbeDacCntrl] == v.dac && e[V::kDbeSmCntrl] == v.sm && e[V::kDbeDcbClock] == (v.dcb & 7u) &&
                  e[V::kDbeVtgControl] == (v.vtg_control & ~1u) && e[V::kDbeVtgChanEn] == (v.vtg_chanen | 0x20000) && e[V::kDbeVtgInit] == v.vtg_init,
              "timing registers");
        bool gen = true, pll = true;
        for (uint32_t i = 0; i < 12; ++i) gen &= e[V::kDbeGenlock + i] == v.gen[i];
        static const uint8_t ics_order[8] = {5, 4, 2, 3, 0, 1, 7, 6};
        if (strap == kStrapAmi)
            for (uint32_t i = 0; i < 8; ++i) pll &= g_emu.ami.mem[i] == v.ami[i];
        else
            for (uint32_t i = 0; i < 8; ++i) pll &= g_emu.ics.mem[ics_order[i]] == v.ics[i];
        pll &= strap == kStrapAmi ? g_emu.ami.writes == 8 && !g_emu.ics.writes : g_emu.ics.writes == 9 && g_emu.ics.mem[8] == 0x5a && !g_emu.ami.writes;
        check(gen && pll, "%s pixel PLL and genlock registers", strap == kStrapAmi ? "AMI" : "ICS");
        bool ramp = true;
        for (uint32_t i = 0; i < V::kDbeGammaSize; ++i) {
            const uint32_t c = (i < 0x200 ? i : i < 0x300 ? 2 * (i - 0x100) : 4 * (i - 0x200)) >> 2;
            ramp &= e[V::kDbeGamma + i] == (c << 20 | c << 10 | c);
        }
        check(ramp, "gamma ramp");
        V::set_blank(&d, true);
        check(e[V::kDbeVtgInit] == 0 && e[V::kDbeVtgChanEn] == 0x3fffdf, "blank");
        V::set_blank(&d, false);
        check(e[V::kDbeVtgChanEn] == 0x3fffff && e[V::kDbeDacCntrl] == v.dac, "unblank");
    }
    g_strap = kStrapAmi;
    g_edid.clear();
}

// 64x64 ARGB images to the 32x32 cursor of 15 colours: indices in the order of first use
void test_cursor() {
    g_where = "cursor";
    open_card();
    fb::FbDev& b = g_vpro.base;
    std::vector<uint32_t> img(64 * 64, 0);
    const uint32_t cols[3] = {0xff000000u, 0xffffffffu, 0xff123456u};
    for (uint32_t y = 0; y < 32; ++y)
        for (uint32_t x = 0; x < 32; ++x)
            if ((x + y) % 4) img[y * 64 + x] = cols[(x * 7 + y) % 3];
    check(b.hw_cursor_set(&b, img.data(), 3, 5) && b.hw_cursor_move(&b, 100, 50, true), "cursor load");
    uint32_t image[128] = {}, mask[64] = {}, order[3] = {~0u, ~0u, ~0u}, next = 0;
    for (uint32_t y = 0; y < 32; ++y)
        for (uint32_t x = 0; x < 32; ++x) {
            if (!((x + y) % 4)) continue;
            const uint32_t k = (x * 7 + y) % 3;
            if (order[k] == ~0u) order[k] = next++;
            image[y * 4 + x / 8] |= order[k] << (4 * (x % 8));
            mask[y * 2 + x / 16] |= 3u << (2 * (x % 16));
        }
    bool ok = true;
    for (uint32_t i = 0; i < 128; ++i) ok &= g_emu.dbe[V::kDbeCursorImage + i] == image[i];
    for (uint32_t i = 0; i < 64; ++i) ok &= g_emu.dbe[V::kDbeCursorMask + i] == mask[i];
    for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t r = cols[k] >> 16 & 0xff, g = cols[k] >> 8 & 0xff, bl = cols[k] & 0xff;
        ok &= g_emu.dbe[V::kDbeCursorColor + order[k]] == ((r << 2 | r >> 6) << 20 | (g << 2 | g >> 6) << 10 | (bl << 2 | bl >> 6));
    }
    check(ok, "cursor image, mask and colours");
    check(g_emu.dbe[V::kDbeCursorEnable] == 1 && g_emu.dbe[V::kDbeCursorPos] == (97u << 16 | 45u), "cursor enable and position");
    check(b.hw_cursor_move(&b, 10, 20, true) && g_emu.dbe[V::kDbeCursorPos] == (7u << 16 | 15u), "cursor move");
    check(b.hw_cursor_move(&b, 0, 0, false) && g_emu.dbe[V::kDbeCursorEnable] == 0, "cursor hidden");
    check(b.hw_cursor_move(&b, 1, 1, true) && g_emu.dbe[V::kDbeCursorEnable] == 3, "cursor shown again");
    std::vector<uint32_t> many(64 * 64, 0), wide(64 * 64, 0), soft(64 * 64, 0);
    for (uint32_t i = 0; i < 16; ++i) many[i] = 0xff000000u | i;
    wide[40] = 0xffffffffu, soft[0] = 0x80ffffffu;
    check(!b.hw_cursor_set(&b, many.data(), 0, 0) && !b.hw_cursor_set(&b, wide.data(), 0, 0) && !b.hw_cursor_set(&b, soft.data(), 0, 0),
          "cursors of 16 colours, beyond 32x32 or translucent refused");
}

// Colour rows to a pool object and back, staged or direct, with host gaps and page runs
void test_dma(uint32_t rounds) {
    g_where = "DMA";
    open_card();
    V::VproDev& d = g_vpro;
    for (uint32_t r = 0; r < rounds; ++r) {
        const bool direct = rnd(2);
        d.direct_dma = direct;
        const PipeFmt fmt = rnd(2) ? PipeFmt::kR8G8B8A8Unorm : PipeFmt::kB8G8R8A8Unorm;
        const uint32_t w = 1 + rnd(700), h = 1 + rnd(300), pitch = (w + rnd(64)) * 4, at = 4 * rnd(1u << 20), back = (8u << 20) + 4 * rnd(1u << 19);
        uint32_t i;
        if (!check(V::obj_new(&d, w + rnd(100), h + rnd(50), i), "object %ux%u", w, h)) continue;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w * 4; ++x) g_host[at + y * pitch + x] = static_cast<uint8_t>(rnd(256));
        const uint32_t x0 = rnd(d.objs[i].w - w + 1), y0 = rnd(d.objs[i].h - h + 1);
        const bool up = V::put_color(&d, d.objs[i], g_host.data() + at, pitch, fmt, x0, y0, w, h);
        // the board words: R in the low byte
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < h; y += 7)
            for (uint32_t x = 0; x < w; x += 5) {
                const uint8_t* p = &g_host[at + y * pitch + x * 4];
                const uint32_t want = fmt == PipeFmt::kR8G8B8A8Unorm ? uint32_t{p[3]} << 24 | p[2] << 16 | p[1] << 8 | p[0] : uint32_t{p[3]} << 24 | p[0] << 16 | p[1] << 8 | p[2];
                wrong += g_emu.pixel(d.objs[i].base, d.objs[i].pitch16, x0 + x, y0 + y) != want;
            }
        const bool down = V::get_color(&d, d.objs[i], g_host.data() + back, w * 4, fmt, x0, y0, w, h);
        for (uint32_t y = 0; y < h; ++y) wrong += memcmp(&g_host[at + y * pitch], &g_host[back + y * w * 4], w * 4) != 0;
        check(up && down && !wrong, "DMA %ux%u pitch %u %s %s: %u wrong", w, h, pitch, direct ? "direct" : "staged", fmt == PipeFmt::kR8G8B8A8Unorm ? "RGBA" : "BGRA", wrong);
        V::obj_free(&d, i);
    }
    d.direct_dma = false;
}

// The shown surface in the main layer: from a pool object by a board copy, from host memory by DMA
void test_scanout() {
    g_where = "scanout";
    open_card();
    V::VproDev& d = g_vpro;
    fb::FbDev& b = d.base;
    const uint32_t a = 1u << 20, c = a + 1280 * 1024 * 4, pitch = 1280;
    check(b.hw_fill_rect(&b, a, pitch, 10, 20, 300, 200, 0x123456) && b.hw_set_scanout(&b, a, false), "fill, then shown");
    auto shown = [&](uint32_t x, uint32_t y) { return g_emu.pixel(V::kFbBase, d.scan_pitch16, x, y) & 0xffffff; };
    check(shown(10, 20) == 0x563412 && shown(309, 219) == 0x563412 && shown(9, 20) == 0 && shown(310, 219) == 0, "fill in the main layer %x", shown(10, 20));
    check(b.hw_fill_rect(&b, a, pitch, 0, 0, 4, 4, 0xff0000), "fill of the shown surface");
    g_rig.finish();
    uint32_t v;
    memcpy(&v, &g_host[a + 4 * 1280 * 20 + 40], 4);
    check(shown(0, 0) == 0x0000ff && v == 0x123456, "shown surface in host memory %x", v);
    for (uint32_t i = 0; i < 1280 * 1024; ++i) memcpy(&g_host[c + 4 * i], &i, 3);
    b.pipe_cpu_wrote(&b, c, 1280 * 1024 * 4);
    const bool sc = b.hw_set_scanout(&b, c, false);
    check(sc && shown(5, 0) == 0x050000 && shown(0, 1) == 0x000500, "shown from host memory %d %x %x (%llx %u %u)", sc, shown(5, 0), shown(0, 1),
          static_cast<unsigned long long>(d.objs[0].color.off), d.objs[0].color.vy0, d.objs[0].color.vy1);
    const uint32_t row = 1280 * 3 + 7;
    memcpy(&g_host[c + 4 * row], "\x11\x22\x33", 3);
    b.pipe_cpu_wrote(&b, c + 4 * row, 4);
    check(shown(7, 3) == 0x112233, "CPU write of the shown surface %x", shown(7, 3));
    check(b.hw_set_scanout(&b, a, false) && shown(0, 0) == 0x0000ff && shown(10, 20) == 0x563412, "back to the first surface");
}

// What the raster engine has not is named
void test_notes() {
    g_edid.clear();
    open_card();
    const P::Texture tex = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    auto run = [&](const char* name, bool t, auto&& set) { expect_note(name, t ? &tex : nullptr, [] { return g_emu.triangles; }, set); };
    run("fog", false, [](P::State&, P::Fixed& f) { f.fog = abi::PipeFog::kLinear; });
    run("colour sum", false, [](P::State&, P::Fixed& f) { f.frag_flags |= abi::kPipeFragColorSum; });
    run("separate alpha blending", false, [](P::State& s, P::Fixed&) { s.blend[0].src_a = abi::PipeBlendFactor::kZero; });
    run("stencil operation", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.front.zpass = s.ds.back.zpass = abi::PipeStencilOp::kIncrWrap; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kSubtract); });
    run("mirrored texture wrap", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kMirroredRepeat; });
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_identify(), test_setup(), test_display(), test_cursor(), test_dma(rounds / 4 + 1), test_scanout(), test_notes();
    g_edid.clear();
    open_card();
    test_upload(), test_levels(), test_2d(rounds), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod();
    g_widget = kBuzzA1;
    g_where = "Buzz A minor 1";
    open_card();
    test_2d(rounds / 3 + 1);
    // depth and stencil in strips of 64 pixels
    test_render_to_texture(rounds / 10 + 1);
    g_widget = kBuzzB;
    printf("%s\n", g_rig.counts().c_str());
    printf("VPRO TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
