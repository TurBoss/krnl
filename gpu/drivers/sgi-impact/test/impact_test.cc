// Host test of the IMPACT driver: what it sends to a model of the board gives the pictures and memory the 2D hooks,
// transfers, slots, cursor and scanout promise; with the geometry engine: its bring-up, contexts, textures in TRAM and
// 3D pictures
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/sgi-impact/impact_board.cc"
#include "drivers/sgi-impact/impact_fifo.cc"
#include "drivers/sgi-impact/impact_dma.cc"
#include "drivers/sgi-impact/impact_display.cc"
#include "drivers/sgi-impact/impact_2d.cc"
#include "drivers/sgi-impact/impact_mode.cc"
#include "drivers/sgi-impact/impact_vfc.cc"
#include "drivers/sgi-impact/impact_ddc.cc"
#include "drivers/sgi-impact/impact_ge.cc"
#include "drivers/sgi-impact/impact_3d.cc"
#include "drivers/sgi-impact/impact_tex.cc"
#include "drivers/sgi-impact/test/emu.h"
#include "drivers/sgi-impact/test/pcf8584.h"
#include "drivers/common/test/fixed_driver.h"

#include <deque>
#include <memory>

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Impact g_emu;
static emu::Pcf8584 g_pcf;
static std::vector<uint8_t> g_host;           // FbDev::pixels
static std::deque<std::vector<uint8_t>> g_dma; // contiguous DMA memory
static uint64_t g_clock, g_next_pa;
static std::vector<std::string> g_faults;
// Microcode of the GE board: the IRIX files when found (IMPACT_UCODE, else the IRIX tree under ~/src/sgi), else synthetic
static std::vector<uint8_t> g_uc_hq, g_uc_ge, g_uc_u;
static std::string g_ucode_from;
static std::vector<std::string> g_ge_log;
static uint32_t g_credit;

namespace fb::impact {
uint32_t r32(uintptr_t, uint32_t off) { return g_emu.r32(off); }
uint8_t r8(uintptr_t, uint32_t off) { return g_emu.r8(off); }
uint16_t r16(uintptr_t, uint32_t off) { return g_emu.r16(off); }
void w32(uintptr_t, uint32_t off, uint32_t v) { g_emu.w32(off, v); }
void w64(uintptr_t, uint32_t off, uint64_t v) { g_emu.w64(off, v); }
void w16(uintptr_t, uint32_t off, uint16_t v) { g_emu.w16(off, v); }
void w8(uintptr_t, uint32_t off, uint8_t v) { g_emu.w8(off, v); }

uint64_t now_us(ImpactDev*) { return g_clock += 1; }
void sleep_ms(ImpactDev*, uint32_t ms) { g_clock += uint64_t{ms} * 1000; }
bool dma_alloc(ImpactDev*, uint32_t bytes, DmaBuf& out) {
    bytes = (bytes + 4095u) & ~4095u;
    g_dma.emplace_back(bytes, 0);
    out.va = g_dma.back().data(), out.pa = g_next_pa, out.bytes = bytes;
    g_emu.map(g_next_pa, out.va, bytes);
    g_next_pa += bytes + 0x10000; // gaps: an access past the end is outside every range
    return true;
}
void fault(ImpactDev* d, const char* what) {
    d->hung = true;
    g_faults.push_back(what);
}
bool ge_files_load(ImpactDev*, const char*, GeFiles& f) {
    if (g_uc_hq.empty()) return false;
    return f.hq.append(g_uc_hq.data(), g_uc_hq.size()) && f.ge.append(g_uc_ge.data(), g_uc_ge.size()) && f.u.append(g_uc_u.data(), g_uc_u.size());
}
void ge_log(ImpactDev*, const char* what, uint32_t v) { g_ge_log.push_back(std::string(what) + " " + std::to_string(v)); }
} // namespace fb::impact

namespace {

using fb::impact::g_impact;
namespace im = fb::impact;

constexpr uint32_t kHost = 16u << 20;

// The platform side of the Octane bring-up: the link reset resets the GE part of the model
const im::GeHost g_ge_host = [] {
    im::GeHost h;
    h.link_reset = [](void*) { return g_emu.ge.link_reset(), true; };
    h.flow_setup = [](void*) { g_credit = 0x80; };
    h.flow_attach = [](void*, uint32_t c) { g_credit = c; };
    h.flow_detach = [](void*) { return g_credit; };
    h.vec[0] = 0x31, h.vec[1] = 0x32, h.vec[2] = 0x33, h.vec[3] = 0x34;
    return h;
}();

bool read_file(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    uint8_t b[65536];
    for (size_t n; (n = fread(b, 1, sizeof(b), f)) > 0;) out.insert(out.end(), b, b + n);
    fclose(f);
    return true;
}

// The _revB_HQ4 set of board class 3 (Maximum Impact): IRIX files or random words with the .u fields the driver reads
void load_ucode() {
    const char* env = getenv("IMPACT_UCODE");
    const char* home = getenv("HOME");
    const std::string dir = env ? env : std::string(home ? home : "") + "/src/sgi/irix6.5.22instToolsOverlays1of3Nov2003/OUT2/usr/gfx/ucode";
    if (read_file(dir + "/hq3_revB_HQ4.bin", g_uc_hq) && read_file(dir + "/ge11_revB_HQ4.bin", g_uc_ge) && read_file(dir + "/MGRAS/hq3_revB_HQ4.u", g_uc_u)) {
        g_ucode_from = dir;
        return;
    }
    g_uc_hq.resize(im::kHq3Bytes), g_uc_ge.resize(im::kGe11Bytes), g_uc_u.resize(0xe000);
    for (auto* v : {&g_uc_hq, &g_uc_ge, &g_uc_u})
        for (uint8_t& b : *v) b = static_cast<uint8_t>(rnd(256));
    auto put = [](uint32_t off, uint32_t val) { emu::Impact::put_be32(&g_uc_u[off], val); };
    put(0x380, 0xb27), put(0x384, 0x1853), put(0x49c, 0xb26), put(0x100, 0x284);
    g_ucode_from = "synthetic";
}

bool g_with_ge = false; // the default board of the tests: with the geometry engine
void open_board(uint8_t cfg = 0x62, uint8_t clk = 0x00, bool ge = g_with_ge) {
    g_emu = emu::Impact{};
    g_emu.cfg = cfg, g_emu.clk = clk, g_emu.monitor = 0x10;
    g_emu.rss_count = (cfg & 3) == 2 ? 2 : 1;
    g_emu.reset(1280, 1024);
    g_emu.error = [](const std::string& s) { check(false, "board: %s (%s)", s.c_str(), g_where.c_str()); };
    g_pcf = emu::Pcf8584{};
    g_emu.ddc_read = [](bool s1) { return g_pcf.read(s1); };
    g_emu.ddc_write = [](bool s1, uint8_t v) { g_pcf.write(s1, v); };
    g_dma.clear(), g_faults.clear(), g_next_pa = 0x08000000, g_clock = 0;
    g_host.assign(kHost, 0);
    im::ImpactDev& d = g_impact;
    d = im::ImpactDev{};
    d.chip = &im::kHq4, d.mmio = 0x1000;
    d.cfifo = d.chip->cfifo, d.cfifo_hw = d.chip->fifo_val[0], d.dma_flag_ok = true;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_host.data()), d.base.vram_bytes = kHost;
    d.base.mode_missing = on_missing;
    if (ge) {
        d.ge_host = &g_ge_host;
        g_emu.ge.hq_img = g_uc_hq, g_emu.ge.ge_img = g_uc_ge, g_emu.ge.u_img = g_uc_u, g_emu.ge.num_ge = cfg & 3;
        // TRAM of the PROM codes: 4 MiB on boards of class 2 and 3 unless clock bits 1:0 are 3 (Linux impact_board [T])
        g_emu.ge.tram_units = (cfg >> 5 & 3) >= 2 && (clk & 3) != 3 ? 256 : 0;
    }
    check(im::dma_alloc(&d, abi::kDmaAllocMaxPages * 4096u, d.pool) && im::board_start(&d), "board start");
    g_rig.name = ge ? "IMPACT GE" : "IMPACT", g_rig.dev = &d.base, g_rig.vram = &g_host;
    g_rig.open = [] { open_board(); };
    g_rig.tiled_color = ge, g_rig.color_fmts = {PipeFmt::kB8G8R8A8Unorm};
    // one texture unit, no level of detail bias, GL_CLAMP and the border clamp share bit 14 of 0x180, no ADD
    g_rig.units = 1, g_rig.lod_bias = false, g_rig.mixed_clamps = false, g_rig.cube_levels = false;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv;
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ24UnormS8Uint; };
    // the GE's single-precision viewport transform moves vertices by up to 1e-4 pixels: steep depth slopes then differ
    g_rig.z24_tolerance = ge ? 64 : 8;
    if (d.base.pipe_caps) d.base.pipe_caps(&d.base, g_rig.caps);
    g_rig.finish = [] {
        g_impact.base.hw_wait_idle(&g_impact.base);
        check(!g_impact.hung && g_faults.empty(), "%s: board hung (%s)", g_where.c_str(), g_faults.empty() ? "" : g_faults[0].c_str());
    };
}

uint32_t board_of(uint32_t xrgb) { return (xrgb >> 16 & 0xff) | (xrgb & 0xff00) | (xrgb & 0xff) << 16; }

// The register decode of the board names
void test_board() {
    struct Case {
        uint8_t cfg, clk;
        const char* name;
        uint32_t ge, rss, tram;
    } cases[] = {
        {0x41, 0x03, "Solid Impact", 1, 1, 0},
        {0x41, 0x00, "High Impact", 1, 1, 4},
        {0x62, 0x0f, "Super Solid Impact", 2, 2, 0},
        {0x62, 0x00, "Maximum Impact", 2, 2, 4},
    };
    for (const Case& c : cases) {
        g_where = std::string("board ") + c.name;
        open_board(c.cfg, c.clk);
        const im::ImpactDev& d = g_impact;
        check(!strcmp(d.board_name, c.name) && d.num_ge == c.ge && d.num_rss == c.rss && d.tram_mb == c.tram, "%s: %s, %u GE, %u RSS, %u MiB",
              g_where.c_str(), d.board_name, d.num_ge, d.num_rss, d.tram_mb);
    }
}

// The PROM-booted board after the start: display on, ramp loaded, cursor off, the screen in buffer 0 and black
void test_start() {
    open_board();
    g_where = "start";
    uint32_t ramp = 0;
    for (uint32_t k = 0; k < 256; ++k) ramp += g_emu.cmap[0x1d00 + k] != (k << 24 | k << 16 | k << 8);
    check(!ramp, "TrueColor ramp: %u entries differ", ramp);
    check(g_emu.dac[4] == 0xff && g_emu.dispen == 3 && g_emu.vc3[0x1d] == 1, "display enabled, cursor off");
    check(g_emu.shown() == 0 && g_impact.shown == 0 && g_impact.slot[0].used && !g_impact.slot[0].off, "screen in buffer 0");
    check(g_emu.tbl[0].max == abi::kDmaAllocMaxPages && (g_emu.tbl[0].base & 1), "staging pool table");
    check(std::all_of(g_emu.fb[0].begin(), g_emu.fb[0].end(), [](uint32_t v) { return !v; }), "black screen");
}

// Pixels to the board and back in both 32-bit formats; reads of 42 pixels and wider in two chunks
void test_transfers(uint32_t rounds) {
    open_board();
    for (uint32_t i = 0; i < rounds; ++i) {
        const PipeFmt f = one_in(2) ? PipeFmt::kB8G8R8A8Unorm : PipeFmt::kR8G8B8A8Unorm;
        const uint32_t w = 1 + rnd(one_in(4) ? 1280 : 100), h = 1 + rnd(one_in(8) ? 300 : 40), x = rnd(1280 - w + 1), y = rnd(1024 - h + 1), bank = rnd(2);
        g_where = "transfer " + std::to_string(w) + "x" + std::to_string(h);
        std::vector<uint8_t> in(size_t{w} * h * 4), out(in.size());
        for (uint8_t& b : in) b = static_cast<uint8_t>(rnd(256));
        check(im::put_rect(&g_impact, in.data(), w * 4, f, x, y, w, h, bank), "%s: put", g_where.c_str());
        uint32_t bad = 0;
        for (uint32_t r = 0; r < h; ++r)
            for (uint32_t k = 0; k < w; ++k) {
                const uint8_t* p = &in[(size_t{r} * w + k) * 4];
                const uint32_t want = f == PipeFmt::kR8G8B8A8Unorm ? p[0] | p[1] << 8 | p[2] << 16 : p[2] | p[1] << 8 | p[0] << 16;
                bad += g_emu.fb[bank][size_t{y + r} * 1280 + x + k] != uint32_t(want);
            }
        check(!bad, "%s: %u board pixels differ", g_where.c_str(), bad);
        check(im::get_rect(&g_impact, out.data(), w * 4, f, x, y, w, h, bank), "%s: get", g_where.c_str());
        for (size_t k = 0; k < in.size(); k += 4) in[k + 3] = 0xff;
        check(in == out, "%s: read back", g_where.c_str());
    }
}

// Hot spot, two planes and colours of the VC3 cursor; its position
void test_cursor() {
    open_board();
    g_where = "cursor";
    std::vector<uint32_t> img(64 * 64, 0);
    for (uint32_t y = 0; y < 32; ++y)
        for (uint32_t x = 0; x < 32; ++x) img[y * 64 + x] = (x + y) % 3 == 0 ? 0xffffffff : (x + y) % 3 == 1 ? 0xff102030 : 0;
    fb::FbDev& b = g_impact.base;
    check(b.hw_cursor_set(&b, img.data(), 3, 5) && b.hw_cursor_move(&b, 100, 200, true), "cursor set");
    uint32_t bad = 0;
    for (uint32_t y = 0; y < 32; ++y)
        for (uint32_t x = 0; x < 32; ++x) {
            const uint16_t p0 = g_emu.sram[0x400 + y * 2 + x / 16], p1 = g_emu.sram[0x400 + 64 + y * 2 + x / 16], bit = static_cast<uint16_t>(0x8000 >> (x & 15));
            const uint32_t k = (x + y) % 3;
            bad += ((p0 & bit) != 0) != (k == 0) || ((p1 & bit) != 0) != (k == 1);
        }
    check(!bad, "cursor planes: %u pixels differ", bad);
    check(g_emu.vc3[2] == 100 - 3 + 31 && g_emu.vc3[3] == 200 - 5 + 31 && g_emu.vc3[0x1d] == 3, "cursor position %u,%u", g_emu.vc3[2], g_emu.vc3[3]);
    check(g_emu.cmap[0x1cfd] == 0xffffff00 && g_emu.cmap[0x1cfe] == 0x10203000, "cursor colours %x %x", g_emu.cmap[0x1cfd], g_emu.cmap[0x1cfe]);
    check(b.hw_cursor_move(&b, 0, 0, false) && g_emu.vc3[0x1d] == 0, "cursor off");
}

// A frame in host memory shown through the buffer not shown, again without a transfer; the screen after a wait: loaded again
void test_scanout() {
    open_board();
    g_where = "scanout";
    fb::FbDev& b = g_impact.base;
    const uint32_t at = 8u << 20, pitch = 1280 * 4;
    std::vector<uint8_t> frame(size_t{pitch} * 1024);
    for (uint8_t& v : frame) v = static_cast<uint8_t>(rnd(256));
    check(b.pipe_write(&b, at, frame.data(), static_cast<uint32_t>(frame.size())), "frame written");
    check(b.hw_set_scanout(&b, at, true) && g_emu.shown() == 1, "frame shown from buffer 1");
    uint32_t bad = 0;
    for (uint32_t i = 0; i < 1280 * 1024; ++i) bad += g_emu.fb[1][i] != board_of(abi::rd_le32(&frame[i * 4]) & 0xffffff);
    check(!bad, "frame: %u pixels differ", bad);
    const uint64_t up = g_emu.uploads;
    check(b.hw_set_scanout(&b, at, true) && g_emu.shown() == 1 && g_emu.uploads == up, "frame shown again without a transfer");
    check(b.hw_set_scanout(&b, 0, true) && g_emu.shown() == 0 && g_emu.uploads > up, "screen loaded again after the CPU's write");
    check(b.hw_fill_rect(&b, 0, 1280, 10, 10, 20, 20, 0x123456) && g_emu.fb[0][15 * 1280 + 15] == board_of(0x123456), "screen fill on the board");
    g_rig.finish();
    check(abi::rd_le32(&g_host[(15 * 1280 + 15) * 4]) == 0xff123456 || (abi::rd_le32(&g_host[(15 * 1280 + 15) * 4]) & 0xffffff) == 0x123456, "the fill reaches host memory");
}

// Colour buffers in the board's layout: fills, text and copies on the board, the CPU's view through color_cpu_begin
void test_color(uint32_t rounds) {
    open_board();
    fb::FbDev& b = g_impact.base;
    fb::ColorSurf s[2];
    for (uint32_t i = 0; i < 2; ++i) {
        s[i].fmt = i ? PipeFmt::kR8G8B8A8Unorm : PipeFmt::kB8G8R8A8Unorm, s[i].width = 1280, s[i].height = 1024, s[i].use = abi::kTexUseTarget | abi::kTexUseScanout;
        check(b.color_layout(&b, s[i]) && s[i].tiling == 1 && s[i].shows, "colour layout %u", i);
        s[i].vram_off = (2u + 6u * i) << 20;
    }
    // the board keeps no alpha: opaque pixels before
    std::vector<uint32_t> ref[2] = {std::vector<uint32_t>(1280 * 1024), std::vector<uint32_t>(1280 * 1024)};
    for (uint32_t k = 0; k < 2; ++k)
        for (uint32_t i = 0; i < 1280 * 1024; ++i) ref[k][i] = rnd(~0u) | 0xff000000u, abi::wr_le32(&g_host[s[k].vram_off + i * 4], ref[k][i]);
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t k = rnd(2), op = rnd(3), w = 8 * (1 + rnd(40)), h = 1 + rnd(60), x = rnd(1280 - w), y = rnd(1024 - h);
        g_where = "colour op " + std::to_string(op);
        fb::ColorOp o;
        o.dst = &s[k], o.x = x, o.y = y, o.w = w, o.h = h, o.pixel = rnd(~0u) | 0xff000000u, o.back = rnd(~0u) | 0xff000000u;
        std::vector<uint8_t> bits(w / 8 * h);
        std::vector<uint32_t> px(size_t{w} * h, o.pixel);
        if (op == 1) {
            o.kind = fb::ColorOpKind::kMono, o.bits = bits.data(), o.bits_len = bits.size();
            for (uint32_t i = 0; i < w * h; ++i) {
                if (!(i & 7)) bits[i / 8] = static_cast<uint8_t>(rnd(256));
                px[i] = bits[i / 8] >> (7 - (i & 7)) & 1 ? o.pixel : o.back;
            }
        } else if (op == 2) {
            o.kind = fb::ColorOpKind::kCopy, o.src = &s[k], o.sx = rnd(1280 - w), o.sy = rnd(1024 - h);
            for (uint32_t r = 0; r < h; ++r) memcpy(&px[size_t{r} * w], &ref[k][size_t{o.sy + r} * 1280 + o.sx], w * 4);
        }
        check(b.color_2d(&b, o), "%s", g_where.c_str());
        for (uint32_t r = 0; r < h; ++r)
            for (uint32_t i = 0; i < w; ++i) ref[k][size_t{y + r} * 1280 + x + i] = px[size_t{r} * w + i] | 0xff000000u;
        if (one_in(8)) check(b.color_show(&b, s[k], true) && g_emu.shown() == g_impact.shown, "show %u", k);
    }
    for (uint32_t k = 0; k < 2; ++k) {
        fb::CpuRows rows;
        const P::Rect all{0, 0, 1280, 1024};
        check(b.color_cpu_begin(&b, s[k], all, true, rows), "view %u", k);
        uint32_t bad = 0;
        for (uint32_t i = 0; i < 1280 * 1024; ++i) bad += abi::rd_le32(rows.at + i * 4) != ref[k][i];
        b.color_cpu_end(&b, s[k], all, false);
        check(!bad, "colour buffer %u: %u pixels differ", k, bad);
    }
}

// The Octane bring-up of the IRIX microcode: both GEs run, the idle context and then the X context are in, the X
// role's texmode1 list went out, the staging pool's table is installed again; 2D on the board as before
void test_ge_start() {
    open_board(0x62, 0x00, true);
    g_where = "GE start (" + g_ucode_from + ")";
    const im::Ge* g = im::ge_of(&g_impact);
    check(g && g->up && g_emu.ge.running() && g_emu.ge.started, "%s: GE up", g_where.c_str());
    check(g && g->cur == &g->x && g_emu.ge.cur == g->ctx_base + g->ctx_size && !g_emu.ge.texmode_due, "%s: X context in", g_where.c_str());
    check(g_impact.flow_active && g_impact.cfifo == 0x120400 && g_emu.tbl[0].max == abi::kDmaAllocMaxPages, "%s: user port and pool table", g_where.c_str());
    check(g_impact.base.draw_tris && g_impact.base.pipe_clear && g_impact.base.pipe_zs_size, "%s: 3D hooks", g_where.c_str());
    // without the platform's services or the microcode: the PROM-booted board, 2D only
    open_board(0x62, 0x00, false);
    check(!g_impact.base.draw_tris && !g_emu.ge.running(), "no GE without the platform services");
    std::vector<uint8_t> keep;
    keep.swap(g_uc_hq);
    open_board(0x62, 0x00, true);
    check(!g_impact.base.draw_tris && !g_emu.ge.running(), "no GE without microcode");
    keep.swap(g_uc_hq);
}

// A mode set on the GE board: the X role, the GE screen height (em_screenres) per GE
void test_ge_mode() {
    open_board(0x62, 0x00, true);
    g_where = "GE mode set";
    fb::FbDev& b = g_impact.base;
    check(b.hw_set_mode(&b, 1024, 768, 32) && g_emu.ge.screenres == 767, "%s: screen height %u", g_where.c_str(), g_emu.ge.screenres);
}

// --- Textures: RGBA8 in TRAM, one unit; the frame buffer stores no alpha, so pictures compare colour only ---

P::Texture tex_desc(PipeTexTarget target, uint32_t w, uint32_t h, PipeFmt fmt, uint32_t levels) {
    P::Texture t;
    t.fmt = fmt, t.target = target, t.width = w, t.height = h, t.levels = levels, t.driver_layout = true;
    return t;
}
uint32_t tex_levels(uint32_t w, uint32_t h) {
    uint32_t n = 1;
    while (std::max(w, h) >> n) ++n;
    return n;
}

// A texture of random texels at vram offset at, written in pieces and read back, also in a random part; the software
// pipe gets the same texels
P::Texture tex_new(PipeTexTarget target, uint32_t w, uint32_t h, PipeFmt fmt, uint32_t levels, uint32_t at, uint32_t serial = 0) {
    P::Texture t = tex_desc(target, w, h, fmt, levels);
    const uint64_t size = dev()->pipe_tex_size(dev(), t);
    check(size == P::linear_size(fmt, target, w, h, 1, levels, 1), "texture %ux%u, %u levels: %lu bytes", w, h, levels, static_cast<unsigned long>(size));
    t.mem = {at, size}, t.serial = serial;
    for (uint32_t l = 0; l < levels; ++l) {
        const uint32_t lw = std::max(w >> l, 1u), lh = std::max(h >> l, 1u);
        std::vector<uint32_t> px(size_t{lw} * lh);
        for (uint32_t& v : px) v = rnd(~0u);
        const uint32_t cut = lh > 1 ? 1 + rnd(lh - 1) : lh;
        bool ok = dev()->pipe_tex_write(dev(), t, l, 0, 0, 0, lw, cut, px.data());
        if (cut < lh) ok &= dev()->pipe_tex_write(dev(), t, l, 0, 0, cut, lw, lh - cut, &px[size_t{cut} * lw]);
        std::vector<uint32_t> back(px.size());
        ok &= dev()->pipe_tex_read(dev(), t, l, 0, 0, 0, lw, lh, back.data());
        const uint32_t x = rnd(lw), y = rnd(lh), pw = 1 + rnd(lw - x), ph = 1 + rnd(lh - y);
        std::vector<uint32_t> part(size_t{pw} * ph);
        ok &= dev()->pipe_tex_read(dev(), t, l, 0, x, y, pw, ph, part.data());
        for (uint32_t r = 0; r < ph; ++r) ok &= !memcmp(&part[size_t{r} * pw], &px[size_t{y + r} * lw + x], size_t{pw} * 4);
        memcpy(g_mem + t.mem.vram + P::linear_offset(t, l, 0), px.data(), px.size() * 4);
        check(ok && back == px, "texture %ux%u format %u level %u written and read back", w, h, static_cast<uint32_t>(fmt), l);
    }
    return t;
}

// b drawn to the w x h pixels at the top left with (0, 0) .. (s1, t1) at the corners in an environment; the pixels whose
// colour differs from the software pipe by more than tolerance
uint32_t tex_quad(const P::TexBinding& b, float w, float h, float s1, float t1, Classic env, uint32_t tolerance, uint32_t color = ~0u) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    *f = {};
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->tex[1][0] = b;
    f->unit[0].flags = abi::kPipeEnvEnable;
    classic_env(f->unit[0].env, env, 1);
    const float tc[4][3] = {{0, 0, 0}, {s1, 0, 0}, {0, t1, 0}, {s1, t1, 0}};
    std::vector<float> data;
    quad(data, 1, 0, w, h, 0, color, tc);
    fb::tnl::Batch tri;
    tri.data = data.data(), tri.verts = 6, tri.stride = 10, tri.units = 1;
    g_notes.clear();
    check(dev()->draw_tris(dev(), *st, tri), "%s: draw: %s", g_where.c_str(), dev()->pipe_reason ? dev()->pipe_reason : "");
    on_reference(*st, nullptr, &tri);
    g_rig.finish();
    check(g_notes.empty(), "%s: %s reported missing", g_where.c_str(), g_notes.empty() ? "" : g_notes.begin()->c_str());
    const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < static_cast<uint32_t>(h); ++y)
        for (uint32_t x = 0; x < static_cast<uint32_t>(w); ++x) bad += distance(PipeFmt::kB8G8R8A8Unorm, hw[y * kW + x] | 0xff000000u, sw[y * kW + x] | 0xff000000u) > tolerance;
    return bad;
}

// What the hardware takes: RGBA8 2D and 1D textures of power-of-two sides to 512 with full chains, one unit, only with
// 2 MiB of TRAM per RSS
void test_tex_caps() {
    struct Board {
        uint8_t cfg, clk;
        bool tex;
    } boards[] = {{0x62, 0x00, true}, {0x41, 0x00, true}, {0x62, 0x0f, false}, {0x41, 0x03, false}};
    using W = abi::PipeWrap;
    for (const Board& bd : boards) {
        open_board(bd.cfg, bd.clk, true);
        g_where = "texture caps of board " + std::to_string(bd.cfg) + "/" + std::to_string(bd.clk);
        const abi::PipeCaps& c = g_rig.caps;
        const uint32_t wraps = 1u << static_cast<uint32_t>(W::kRepeat) | 1u << static_cast<uint32_t>(W::kClamp) | 1u << static_cast<uint32_t>(W::kClampToEdge) | 1u << static_cast<uint32_t>(W::kClampToBorder);
        if (!bd.tex) {
            check(!c.max_tex_size && !c.max_fs_units && !supported(PipeTexTarget::k2D, 8, 8, PipeFmt::kB8G8R8A8Unorm, 1), "%s: none", g_where.c_str());
            continue;
        }
        check(c.max_tex_size == 512 && c.max_fs_units == 1 && c.tex_wraps == wraps, "%s: %u texels, %u units, wraps %x", g_where.c_str(), c.max_tex_size, c.max_fs_units, c.tex_wraps);
        check(c.env_ops == (1u << static_cast<uint32_t>(PipeEnvOp::kReplace) | 1u << static_cast<uint32_t>(PipeEnvOp::kModulate) | 1u << static_cast<uint32_t>(PipeEnvOp::kInterpolate)), "%s: environments %x", g_where.c_str(), c.env_ops);
        const uint32_t ft = abi::kFmtCapTexture | abi::kFmtCapFilter;
        check((dev()->pipe_fmt_caps(dev(), PipeFmt::kB8G8R8A8Unorm) & ft) == ft && (dev()->pipe_fmt_caps(dev(), PipeFmt::kR8G8B8A8Unorm) & ft) == ft &&
                  !(dev()->pipe_fmt_caps(dev(), PipeFmt::kB5G6R5Unorm) & ft) && !(dev()->pipe_fmt_caps(dev(), PipeFmt::kB4G4R4A4Unorm) & ft),
              "%s: texel formats", g_where.c_str());
        check(supported(PipeTexTarget::k2D, 512, 512, PipeFmt::kB8G8R8A8Unorm, 10) && supported(PipeTexTarget::k2D, 1, 512, PipeFmt::kR8G8B8A8Unorm, 10) &&
                  supported(PipeTexTarget::k1D, 512, 1, PipeFmt::kB8G8R8A8Unorm, 10) && supported(PipeTexTarget::k2D, 1, 1, PipeFmt::kB8G8R8A8Unorm, 1),
              "%s: the sizes of the board", g_where.c_str());
        check(!supported(PipeTexTarget::k2D, 1024, 1, PipeFmt::kB8G8R8A8Unorm, 1) && !supported(PipeTexTarget::k2D, 48, 16, PipeFmt::kB8G8R8A8Unorm, 1) &&
                  !supported(PipeTexTarget::k2D, 16, 16, PipeFmt::kB8G8R8A8Unorm, 6) && !supported(PipeTexTarget::kCube, 16, 16, PipeFmt::kB8G8R8A8Unorm, 1) &&
                  !supported(PipeTexTarget::k3D, 16, 16, PipeFmt::kB8G8R8A8Unorm, 1, 4) && !supported(PipeTexTarget::kRect, 16, 16, PipeFmt::kB8G8R8A8Unorm, 1) &&
                  !supported(PipeTexTarget::k2D, 16, 16, PipeFmt::kB5G6R5Unorm, 1) && !supported(PipeTexTarget::k2D, 16, 16, PipeFmt::kBc1Unorm, 1),
              "%s: what it has not", g_where.c_str());
        P::Texture z = tex_desc(PipeTexTarget::k2D, 16, 16, PipeFmt::kZ24UnormS8Uint, 1);
        z.driver_zs = true;
        uint32_t px[256];
        check(!dev()->pipe_tex_read(dev(), z, 0, 0, 0, 0, 16, 16, px) && dev()->pipe_reason, "%s: depth readback declined", g_where.c_str());
    }
}

// Writes and reads of random parts of random levels of textures up to 512x512, also between draws that sample them
void test_tex_transfers(uint32_t rounds) {
    open_board(0x62, 0x00, true);
    g_where = "texture transfers";
    for (uint32_t r = 0; r < rounds; ++r) {
        const bool one = rnd(4) == 0;
        const uint32_t w = 1u << rnd(10), h = one ? 1 : 1u << rnd(10), levels = 1 + rnd(tex_levels(w, h));
        const PipeFmt fmt = rnd(2) ? PipeFmt::kB8G8R8A8Unorm : PipeFmt::kR8G8B8A8Unorm;
        P::Texture t = tex_new(one ? PipeTexTarget::k1D : PipeTexTarget::k2D, w, h, fmt, levels, kTexAt);
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t l = rnd(levels), lw = std::max(w >> l, 1u), lh = std::max(h >> l, 1u);
            const uint32_t x = rnd(lw), y = rnd(lh), pw = 1 + rnd(lw - x), ph = 1 + rnd(lh - y);
            std::vector<uint32_t> px(size_t{pw} * ph), back(px.size()), all(size_t{lw} * lh);
            for (uint32_t& v : px) v = rnd(~0u);
            bool ok = dev()->pipe_tex_write(dev(), t, l, 0, x, y, pw, ph, px.data()) && dev()->pipe_tex_read(dev(), t, l, 0, x, y, pw, ph, back.data());
            ok &= dev()->pipe_tex_read(dev(), t, l, 0, 0, 0, lw, lh, all.data());
            uint8_t* ref = g_mem + t.mem.vram + P::linear_offset(t, l, 0);
            for (uint32_t row = 0; row < ph; ++row) memcpy(ref + (size_t{y + row} * lw + x) * 4, &px[size_t{row} * pw], size_t{pw} * 4);
            check(ok && back == px && !memcmp(all.data(), ref, all.size() * 4), "%s: %ux%u level %u part %u,%u %ux%u", g_where.c_str(), w, h, l, x, y, pw, ph);
        }
        check(!dev()->pipe_tex_write(dev(), t, levels, 0, 0, 0, 1, 1, &r) && !dev()->pipe_tex_read(dev(), t, 0, 0, w, 0, 1, 1, &r), "%s: outside the texture", g_where.c_str());
    }
}

// Loads of whole chains on boards of one and two GEs: TRAM of the model holds every level's texels at the slots the driver
// placed them. One-RSS boards have no offscreen slot to draw into at 1280x1024 (no DB32): their loads are checked here.
void test_tex_loads() {
    struct Kind {
        PipeTexTarget target;
        uint32_t w, h;
    };
    static constexpr Kind kKinds[] = {{PipeTexTarget::k2D, 512, 512}, {PipeTexTarget::k2D, 128, 32}, {PipeTexTarget::k2D, 16, 64}, {PipeTexTarget::k2D, 1, 8},
                                      {PipeTexTarget::k2D, 256, 2}, {PipeTexTarget::k1D, 512, 1}, {PipeTexTarget::k2D, 64, 64}, {PipeTexTarget::k2D, 2, 128},
                                      {PipeTexTarget::k2D, 32, 32}, {PipeTexTarget::k2D, 128, 128}, {PipeTexTarget::k2D, 4, 32}};
    for (const uint8_t cfg : {0x41, 0x62}) {
        open_board(cfg, 0x00, true);
        im::ImpactDev& d = g_impact;
        for (const Kind& k : kKinds)
            for (const PipeFmt fmt : {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kR8G8B8A8Unorm}) {
                g_where = std::string(cfg == 0x62 ? "2 GE" : "1 GE") + " texture load " + std::to_string(k.w) + "x" + std::to_string(k.h);
                const uint32_t levels = tex_levels(k.w, k.h);
                auto f = std::make_unique<P::Fixed>();
                std::unique_ptr<P::State> st(new_state(*f));
                *f = {};
                f->unit[0].flags = abi::kPipeEnvEnable;
                classic_env(f->unit[0].env, kModulateEnv, 1);
                P::TexBinding& b = st->tex[1][0];
                b.tex = tex_new(k.target, k.w, k.h, fmt, levels, kTexAt), b.samp.mip = abi::PipeMipFilter::kNearest;
                im::TexDraw td;
                if (!check(im::ge_gl_ctx(&d) && im::tex_prepare(&d, *st, td) && td.on && td.res && td.res->levels == levels, "%s: placed and loaded", g_where.c_str())) continue;
                for (uint32_t l = 0; l < levels; ++l) {
                    const uint32_t lw = std::max(k.w >> l, 1u), lh = std::max(k.h >> l, 1u);
                    std::vector<uint8_t> px(size_t{lw} * lh * 4);
                    dev()->pipe_tex_read(dev(), b.tex, l, 0, 0, 0, lw, lh, px.data());
                    const emu::Ge::Level* in = nullptr;
                    for (const emu::Ge::Level& v : g_emu.ge.tram)
                        if (v.slot == td.res->level[l].slot && v.level == l) in = &v;
                    bool same = in && in->w == lw && in->h == lh;
                    const bool bgra = fmt == PipeFmt::kB8G8R8A8Unorm;
                    for (size_t i = 0; same && i < size_t{lw} * lh; ++i) {
                        const uint8_t* p = &px[i * 4];
                        same = in->texels[i] == (uint32_t{p[bgra ? 2 : 0]} | uint32_t{p[1]} << 8 | uint32_t{p[bgra ? 0 : 2]} << 16 | uint32_t{p[3]} << 24);
                    }
                    check(same, "%s, format %u, level %u in TRAM at slot %x", g_where.c_str(), static_cast<uint32_t>(fmt), l, td.res->level[l].slot);
                }
                g_rig.finish();
            }
    }
}

// Every level one to one, through the base level and as the chain's level by the level of detail, both texel formats;
// then the largest level of detail 0 and the minimum level of detail
void test_tex_levels() {
    struct Kind {
        PipeTexTarget target;
        uint32_t w, h;
    };
    static constexpr Kind kKinds[] = {{PipeTexTarget::k2D, 512, 512}, {PipeTexTarget::k2D, 128, 32}, {PipeTexTarget::k2D, 16, 64}, {PipeTexTarget::k2D, 1, 8},
                                      {PipeTexTarget::k2D, 256, 2}, {PipeTexTarget::k1D, 512, 1}, {PipeTexTarget::k2D, 64, 64}, {PipeTexTarget::k2D, 2, 128}};
    for (const uint8_t cfg : {0x62}) {
        open_board(cfg, 0x00, true);
        for (const Kind& k : kKinds)
            for (const PipeFmt fmt : {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kR8G8B8A8Unorm}) {
                const uint32_t levels = tex_levels(k.w, k.h);
                const P::Texture t = tex_new(k.target, k.w, k.h, fmt, levels, kTexAt);
                for (uint32_t l = 0; l < levels; ++l) {
                    const uint32_t lw = std::max(k.w >> l, 1u), lh = std::max(k.h >> l, 1u), qw = std::min(lw, kW), qh = std::min(lh, kH);
                    const float s1 = static_cast<float>(qw) / static_cast<float>(lw), t1 = static_cast<float>(qh) / static_cast<float>(lh);
                    g_where = std::string(cfg == 0x62 ? "2 GE" : "1 GE") + " texture levels " + std::to_string(k.w) + "x" + std::to_string(k.h) + " level " + std::to_string(l);
                    P::TexBinding b;
                    b.tex = t, b.tex.base_level = l, b.samp.mip = abi::PipeMipFilter::kNone, b.samp.mag = b.samp.min = abi::PipeFilter::kNearest;
                    uint32_t bad = tex_quad(b, static_cast<float>(qw), static_cast<float>(qh), s1, t1, kReplaceEnv, 0);
                    check(!bad, "%s, base level: %u pixels differ", g_where.c_str(), bad);
                    b.tex.base_level = 0, b.samp.mip = abi::PipeMipFilter::kNearest, b.samp.min_lod = b.samp.max_lod = static_cast<float>(l);
                    bad = tex_quad(b, static_cast<float>(qw), static_cast<float>(qh), s1, t1, kReplaceEnv, 0);
                    check(!bad, "%s, chain: %u pixels differ", g_where.c_str(), bad);
                }
            }
    }
    open_board(0x62, 0x00, true);
    g_where = "texture, largest level of detail 0";
    P::TexBinding b;
    b.tex = tex_new(PipeTexTarget::k2D, 16, 16, PipeFmt::kB8G8R8A8Unorm, 5, kTexAt);
    b.samp.max_lod = 0;
    for (uint32_t mip = 0; mip < 3; ++mip)
        for (const bool linear : {false, true}) {
            b.samp.mip = static_cast<abi::PipeMipFilter>(mip);
            b.samp.mag = linear ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest, b.samp.min = linear ? abi::PipeFilter::kNearest : abi::PipeFilter::kLinear;
            const uint32_t bad = tex_quad(b, 7.25f, 5.25f, 1, 1, kReplaceEnv, 2);
            check(!bad, "%s: mipmap filter %u, linear %d: %u pixels differ", g_where.c_str(), mip, linear, bad);
        }
    g_where = "texture, minimum level of detail";
    b.tex = tex_new(PipeTexTarget::k2D, 64, 32, PipeFmt::kR8G8B8A8Unorm, 7, kTexAt);
    for (uint32_t r = 0; r < 12; ++r) {
        b.samp = {};
        b.samp.mip = rnd(2) ? abi::PipeMipFilter::kLinear : abi::PipeMipFilter::kNearest, b.samp.min = b.samp.mag = rnd(2) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
        b.samp.min_lod = static_cast<float>(rnd(256)) / 64, b.samp.max_lod = rnd(2) ? 1000.0f : static_cast<float>(3 + rnd(4));
        const float w = frnd(4, 300);
        const uint32_t bad = tex_quad(b, w, std::min(w / 2, 199.0f), 1, 1, kReplaceEnv, 3);
        check(bad <= w / 4, "%s %g to %g, mipmap %u filter %u: %u pixels differ", g_where.c_str(), b.samp.min_lod, b.samp.max_lod, static_cast<uint32_t>(b.samp.mip), static_cast<uint32_t>(b.samp.min), bad);
    }
}

// Texels written between draws load again; a freed BO with a new texture at its place too; more textures than TRAM holds,
// drawn in random order, give up their units to the next
void test_tex_tram(uint32_t rounds) {
    open_board(0x62, 0x00, true);
    g_where = "texture written between draws";
    P::TexBinding b;
    b.tex = tex_new(PipeTexTarget::k2D, 8, 8, PipeFmt::kB8G8R8A8Unorm, 4, kTexAt), b.samp.mip = abi::PipeMipFilter::kNearest;
    for (uint32_t i = 0; i < 4; ++i) {
        for (uint32_t l = 0; l < 4; ++l) {
            const uint32_t n = std::max(8u >> l, 1u);
            const std::vector<uint32_t> px(size_t{n} * n, rnd(~0u));
            check(dev()->pipe_tex_write(dev(), b.tex, l, 0, 0, 0, n, n, px.data()), "%s: write", g_where.c_str());
            memcpy(g_mem + b.tex.mem.vram + P::linear_offset(b.tex, l, 0), px.data(), px.size() * 4);
        }
        const uint32_t bad = tex_quad(b, frnd(1, 40), frnd(1, 40), 1, 1, kReplaceEnv, 0);
        check(!bad, "%s %u: %u pixels differ", g_where.c_str(), i, bad);
    }
    g_where = "texture at the place of a freed one";
    auto resident = [](uint64_t at) {
        uint32_t n = 0;
        for (const im::TexRes& r : im::ge_of(&g_impact)->tex) n += r.vram == at;
        return n;
    };
    const uint32_t before = resident(b.tex.mem.vram);
    dev()->hw_vram_free(dev(), b.tex.mem.vram, b.tex.mem.size);
    check(before == 1 && !resident(b.tex.mem.vram), "%s: TRAM given back", g_where.c_str());
    b.tex = tex_new(PipeTexTarget::k2D, 8, 8, PipeFmt::kB8G8R8A8Unorm, 4, kTexAt, 1);
    const uint32_t bad = tex_quad(b, 30, 30, 1, 1, kReplaceEnv, 2);
    check(!bad, "%s: %u pixels differ", g_where.c_str(), bad);

    // 40 chains of 16 units each where 256 units are
    g_where = "textures over the TRAM";
    std::vector<P::Texture> tex;
    for (uint32_t i = 0; i < 40; ++i) tex.push_back(tex_new(PipeTexTarget::k2D, 256, 128, i & 1 ? PipeFmt::kR8G8B8A8Unorm : PipeFmt::kB8G8R8A8Unorm, 9, kTexAt + i * 0x30000));
    const uint64_t loads = g_emu.ge.tex_loads;
    for (uint32_t r = 0; r < rounds; ++r) {
        P::TexBinding c;
        c.tex = tex[rnd(static_cast<uint32_t>(tex.size()))];
        c.samp.mip = rnd(2) ? abi::PipeMipFilter::kNone : abi::PipeMipFilter::kNearest, c.samp.min = c.samp.mag = abi::PipeFilter::kNearest;
        const float w = c.samp.mip == abi::PipeMipFilter::kNone ? 256 : static_cast<float>(256 >> rnd(9));
        const uint32_t bad = tex_quad(c, std::min(w, 320.0f), std::min(w / 2, 200.0f), 1, 1, kReplaceEnv, 0);
        check(bad <= static_cast<uint32_t>(w / 8), "%s %u: %u pixels differ", g_where.c_str(), r, bad);
    }
    check(g_emu.ge.tex_loads > loads + rounds / 2, "%s: %llu loads", g_where.c_str(), static_cast<unsigned long long>(g_emu.ge.tex_loads - loads));
}

// Random scenes through draw_tris and pipe_clear against the software pipe, three in four with a texture in a classic
// environment. The driver has no depth readback (GE depth pixel path): depth and stencil come from the model's Z buffer
// under the target. CLAMP_TO_EDGE draws as GL_CLAMP (noted): the software pipe gets GL_CLAMP.
void test_ge_pictures(uint32_t rounds) {
    g_rig.open();
    if (!check(dev()->draw_tris && dev()->pipe_clear, "%s: 3D hooks", g_rig.name.c_str())) return;
    const abi::PipeCaps& caps = g_rig.caps;
    std::vector<P::Texture> tex;
    if (caps.max_fs_units) {
        struct Kind {
            PipeTexTarget target;
            uint32_t w, h;
            PipeFmt fmt;
        };
        static constexpr Kind kKinds[] = {{PipeTexTarget::k2D, 64, 64, PipeFmt::kB8G8R8A8Unorm}, {PipeTexTarget::k2D, 128, 32, PipeFmt::kR8G8B8A8Unorm},
                                          {PipeTexTarget::k2D, 32, 64, PipeFmt::kB8G8R8A8Unorm}, {PipeTexTarget::k2D, 256, 16, PipeFmt::kR8G8B8A8Unorm},
                                          {PipeTexTarget::k1D, 64, 1, PipeFmt::kB8G8R8A8Unorm}, {PipeTexTarget::k2D, 512, 256, PipeFmt::kB8G8R8A8Unorm},
                                          {PipeTexTarget::k2D, 4, 4, PipeFmt::kR8G8B8A8Unorm}};
        uint32_t at = kTexAt;
        for (const Kind& k : kKinds) {
            tex.push_back(tex_new(k.target, k.w, k.h, k.fmt, tex_levels(k.w, k.h), at));
            at += (static_cast<uint32_t>(tex.back().mem.size) + 0xffff) & ~0xffffu;
        }
    }
    Totals t;
    uint64_t textured = 0;
    auto f = std::make_unique<P::Fixed>();
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = g_rig.name + ", scene " + std::to_string(round);
        std::unique_ptr<P::State> st(new_state(*f));
        *f = {};
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
        check(st->zs.driver_zs, "%s: depth in the board Z buffer", g_where.c_str());
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        rand4(c.color, 0, 1), c.depth = frnd(0.4f, 1), c.stencil = static_cast<uint8_t>(rnd(256));
        bool ok = clear_both(*st, c);
        if (one_in(3)) {
            c.mask &= ~abi::kPipeClearNoMasks, c.color[0] = frnd(0, 1), c.depth = frnd(0.4f, 1), c.stencil = static_cast<uint8_t>(rnd(256));
            st->scissor_en = true, st->scissor = {rnd(kW - 20), rnd(kH - 20), 20 + rnd(200), 20 + rnd(150)};
            st->blend[0].color_mask = static_cast<uint8_t>(rnd(16)), st->ds.depth_write = rnd(2), st->ds.front.writemask = static_cast<uint8_t>(rnd(256));
            ok &= clear_both(*st, c);
            st->blend[0].color_mask = 15, st->ds.front.writemask = 255, st->scissor_en = false;
        }
        const bool sum = false; // the screen-space path adds the secondary colour per vertex (noted)
        uint32_t units = 0;
        bool edge = false;
        if (!tex.empty() && rnd(4)) {
            units = 1, ++textured;
            f->unit[0].flags = abi::kPipeEnvEnable;
            uint32_t kind;
            do kind = rnd(kClassics);
            while (!(g_rig.classics >> kind & 1));
            classic_env(f->unit[0].env, static_cast<Classic>(kind), 1);
            P::TexBinding& tb = st->tex[1][0];
            tb.tex = tex[rnd(static_cast<uint32_t>(tex.size()))];
            random_sampler(tb.samp, tb.tex);
            // the border registers hold 12-bit fractions (0x184 / 0x185): colours they hold exactly, as alpha tests see them
            for (float& c : tb.samp.border) c = static_cast<float>(rnd(16)) / 16;
            for (const abi::PipeWrap w : tb.samp.wrap) edge |= w == abi::PipeWrap::kClampToEdge;
        }
        if (one_in(3)) f->alpha_func = static_cast<PipeCompare>(rnd(8));
        const uint32_t ref = f->alpha_func == PipeCompare::kEqual || f->alpha_func == PipeCompare::kNotEqual ? rnd(2) * 255 : rnd(256);
        f->alpha_ref = static_cast<float>(ref) / 255;
        P::Blend& b = st->blend[0];
        const bool logic = !units && one_in(4);
        if (logic) {
            b.logic = true, b.logic_op = static_cast<abi::PipeLogicOp>(rnd(16));
        } else if (rnd(2)) {
            using F = abi::PipeBlendFactor;
            b.enable = true, b.src_rgb = b.src_a = pick<F>(caps.blend_src), b.dst_rgb = b.dst_a = pick<F>(caps.blend_dst);
            if (one_in(3)) b.eq_rgb = b.eq_a = pick<abi::PipeBlendEq>(caps.blend_eqs);
            rand_reg(st->blend_color);
        }
        if (one_in(4)) b.color_mask = static_cast<uint8_t>(rnd(16));
        st->ds.depth_test = rnd(4), st->ds.depth_write = rnd(3), st->ds.depth_func = rnd(2) ? PipeCompare::kLessEqual : static_cast<PipeCompare>(rnd(8));
        bool inexact = false;
        if (rnd(2) && st->ds.depth_func != PipeCompare::kNever) {
            auto op = [&] {
                const auto o = static_cast<abi::PipeStencilOp>(rnd(8));
                inexact |= !(caps.stencil_ops >> static_cast<uint32_t>(o) & 1);
                return o;
            };
            P::Stencil& s = st->ds.front;
            s.func = static_cast<PipeCompare>(rnd(8)), s.fail = op(), s.zfail = op(), s.zpass = op();
            s.ref = static_cast<uint8_t>(rnd(256)), s.mask = static_cast<uint8_t>(rnd(256)), s.writemask = static_cast<uint8_t>(rnd(256));
            st->ds.stencil = true, st->ds.back = s;
        }
        if (one_in(3)) st->scissor_en = true, st->scissor = {rnd(kW), rnd(kH), 1 + rnd(kW), 1 + rnd(kH)};
        const bool stipple = one_in(4);
        if (stipple) {
            st->rs.flags |= abi::kPipeRsPolyStipple | (rnd(2) ? abi::kPipeRsFragCoordLowerLeft : 0u);
            for (uint32_t& r : st->rs.poly_stipple) r = rnd(0x10000) | rnd(0x10000) << 16;
        }
        Triangles tri;
        random_triangles(tri, one_in(6) ? 512 : 1 + rnd(12), units, *st, false, sum, false);
        tri.b.fill = stipple || rnd(2);
        const std::vector<uint32_t> before[2] = {pixels(st->color[0], false), pixels(st->zs, false)};
        g_notes.clear();
        const bool twice = st->ds.depth_func == PipeCompare::kEqual;
        if (twice) st->ds.depth_func = PipeCompare::kAlways;
        ok &= dev()->draw_tris(dev(), *st, tri.b);
        if (twice) st->ds.depth_func = PipeCompare::kEqual, ok &= dev()->draw_tris(dev(), *st, tri.b);
        check(ok, "%s: draw: %s", g_where.c_str(), dev()->pipe_reason ? dev()->pipe_reason : "");
        if (st->ds.stencil) check(g_notes.count("stencil operation") == inexact, "%s: note of the stencil operation", g_where.c_str());
        g_notes.erase("stencil operation");
        if (edge) {
            g_notes.erase("texture clamp to the edge (GL_CLAMP)");
            for (abi::PipeWrap& w : st->tex[1][0].samp.wrap)
                if (w == abi::PipeWrap::kClampToEdge) w = abi::PipeWrap::kClamp;
        }
        for (const std::string& n : g_notes) check(false, "%s: %s reported missing", g_where.c_str(), n.c_str());
        if (f->alpha_func != PipeCompare::kAlways && f->alpha_func != PipeCompare::kNever) {
            if (f->alpha_func == PipeCompare::kEqual) f->alpha_func = ref ? PipeCompare::kGreaterEqual : PipeCompare::kLessEqual;
            if (f->alpha_func == PipeCompare::kNotEqual) f->alpha_func = ref ? PipeCompare::kLess : PipeCompare::kGreater;
            const bool below = f->alpha_func == PipeCompare::kLess || f->alpha_func == PipeCompare::kGreaterEqual;
            f->alpha_ref = (static_cast<float>(ref) + (below ? -0.5f : 0.5f)) / 255;
        }
        if (twice) st->ds.depth_func = PipeCompare::kAlways;
        on_reference(*st, nullptr, &tri.b);
        if (twice) st->ds.depth_func = PipeCompare::kEqual, on_reference(*st, nullptr, &tri.b);
        g_rig.finish();
        const P::Surface& col = st->color[0];
        const std::vector<uint32_t> hw = pixels(col, true);
        std::vector<uint32_t> sw = pixels(col, false), sz = pixels(st->zs, false), hz(size_t{kW} * kH);
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) hz[size_t{y} * kW + x] = g_emu.ge.z[size_t{y} * g_emu.W + x];
        uint64_t differ = 0, drawn = 0;
        uint32_t worst = 0, at = 0;
        const uint32_t tol = ((logic ? 1u : 3u) + (units ? 3u : 0u)) * (b.enable && tri.b.verts > 40 ? 3 : b.enable ? 2 : 1);
        for (uint32_t i = 0; i < kW * kH; ++i) {
            const uint32_t y = i / kW, row = st->rs.flags & abi::kPipeRsFragCoordLowerLeft ? kH - 1 - y : y;
            if (stipple && !(st->rs.poly_stipple[row & 31] >> (31 - (i % kW & 31)) & 1)) sw[i] = before[0][i], sz[i] = before[1][i];
            drawn += sw[i] != before[0][i] || sz[i] != before[1][i];
            const uint32_t dz = static_cast<uint32_t>(std::abs(static_cast<int64_t>(hz[i] & 0xffffff) - static_cast<int64_t>(sz[i] & 0xffffff)));
            const uint32_t d = distance(col.fmt, hw[i] | 0xff000000u, sw[i] | 0xff000000u); // the frame buffer stores no alpha
            if (d > tol || dz > g_rig.z24_tolerance || (!inexact && (hz[i] >> 24) != (sz[i] >> 24))) ++differ, worst = std::max(worst, d), at = i;
        }
        ++t.scenes, t.drawn += drawn, t.differ += differ;
        if (!check(differ <= 12 + drawn / 200, "%s: %lu of %lu pixels differ, by up to %u (%u, %u), tolerance %u", g_where.c_str(), static_cast<unsigned long>(differ),
                   static_cast<unsigned long>(drawn), worst, at % kW, at / kW, tol) && g_fail < 12)
        {
            printf("  card %08x software %08x, depth %08x %08x; sum %u alpha %u blend %d %u %u %u logic %d %u mask %x depth %d %d %u stencil %d stipple %d tris %u\n",
                   hw[at], sw[at], hz[at], sz[at], f->frag_flags, static_cast<uint32_t>(f->alpha_func), b.enable, static_cast<uint32_t>(b.src_rgb),
                   static_cast<uint32_t>(b.dst_rgb), static_cast<uint32_t>(b.eq_rgb), b.logic, static_cast<uint32_t>(b.logic_op), b.color_mask,
                   st->ds.depth_test, st->ds.depth_write, static_cast<uint32_t>(st->ds.depth_func), st->ds.stencil, stipple, tri.b.verts / 3);
            if (units) {
                const P::TexBinding& q = st->tex[1][0];
                printf("  texture %u %ux%u format %u env %u/%u min %u mag %u mip %u wrap %u %u levels %u to %u lod %g to %g\n", static_cast<uint32_t>(q.tex.target), q.tex.width, q.tex.height,
                       static_cast<uint32_t>(q.tex.fmt), f->unit[0].env.op_rgb, f->unit[0].env.op_a, static_cast<uint32_t>(q.samp.min), static_cast<uint32_t>(q.samp.mag),
                       static_cast<uint32_t>(q.samp.mip), static_cast<uint32_t>(q.samp.wrap[0]), static_cast<uint32_t>(q.samp.wrap[1]), q.tex.base_level, q.tex.max_level, q.samp.min_lod, q.samp.max_lod);
            }
        }
        // 2D between the scenes: the X role and back
        if (one_in(4)) check(dev()->hw_fill_rect(dev(), 0, 1280, 400 + rnd(100), 300 + rnd(100), 10, 10, rnd(~0u) & 0xffffff), "%s: 2D fill", g_where.c_str());
    }
    printf("%-18s %lu scenes (%llu textured), %lu pixels drawn, %lu differ; %llu triangles, %llu clears, %llu context switches; %llu texture loads, %llu strips, %llu texels, %llu textured fragments\n",
           g_rig.name.c_str(), static_cast<unsigned long>(t.scenes), static_cast<unsigned long long>(textured), static_cast<unsigned long>(t.drawn), static_cast<unsigned long>(t.differ),
           static_cast<unsigned long long>(g_emu.ge.tris), static_cast<unsigned long long>(g_emu.ge.clears), static_cast<unsigned long long>(g_emu.ge.switches),
           static_cast<unsigned long long>(g_emu.ge.tex_loads), static_cast<unsigned long long>(g_emu.ge.tex_strips), static_cast<unsigned long long>(g_emu.ge.tex_pixels),
           static_cast<unsigned long long>(g_emu.ge.tex_frags));
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]); // the software pipe of the pictures
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 200;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    test_board(), test_start(), test_transfers(rounds / 4), test_cursor(), test_scanout(), test_color(rounds);
    open_board();
    test_2d(rounds);
    load_ucode();
    printf("  GE microcode: %s\n", g_ucode_from.c_str());
    test_ge_start(), test_ge_mode();
    g_with_ge = true;
    test_color(rounds / 4), test_scanout();
    open_board();
    if (g_rig.caps.max_fs_units) {
        test_tex_caps(), test_tex_transfers(rounds / 4), test_tex_loads(), test_tex_levels(), test_tex_tram(rounds / 4);
    } else {
        printf("  textures: none with the %s microcode (no pixel path tiles in its .u)\n", g_ucode_from.c_str());
    }
    test_ge_pictures(rounds);
    open_board();
    test_2d(rounds / 4);
    printf("  board: %llu fills, %llu strips, %llu uploads, %llu reads, %llu FIFO words\n", static_cast<unsigned long long>(g_emu.fills),
           static_cast<unsigned long long>(g_emu.monos), static_cast<unsigned long long>(g_emu.uploads), static_cast<unsigned long long>(g_emu.readbacks),
           static_cast<unsigned long long>(g_emu.words));
    printf("IMPACT TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
