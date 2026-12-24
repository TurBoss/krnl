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
static std::deque<std::vector<uint8_t>> g_sys; // system pages of sys_pages, the CPU's view of each object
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
// Pages at bus addresses of their own, the last one lowest: the board reaches them through its table alone
uint8_t* sys_pages(ImpactDev*, uint64_t bytes, gpu::Vec<uint64_t>& bus, uint32_t& page, uint32_t& handle) {
    page = 4096;
    const size_t n = (bytes + page - 1) / page;
    if (!n || !bus.resize(n)) return nullptr;
    g_sys.emplace_back(n * page, 0);
    uint8_t* p = g_sys.back().data();
    for (size_t i = 0; i < n; ++i) bus[i] = g_next_pa + (n - 1 - i) * 3 * page, g_emu.map(bus[i], p + i * page, page);
    g_next_pa += n * 3 * page + 0x10000;
    handle = static_cast<uint32_t>(g_sys.size());
    return p;
}
void sys_free(ImpactDev*, uint32_t handle) {
    if (!handle || handle > g_sys.size()) return;
    std::vector<uint8_t>& v = g_sys[handle - 1];
    g_emu.unmap(v.data(), v.size());
    std::vector<uint8_t>().swap(v);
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

// What the pictures' scene has that the GE path notes: no fog, the secondary colour per vertex, CLAMP_TO_EDGE as GL_CLAMP
// with linear filters; border colours in the 12-bit fractions of 0x184 / 0x185. 2D between the scenes: the X role and back.
// Without depth and texture half the scenes keep fog and colour sums, drawn in software.
void ge_scene(P::State& st, P::Fixed& f) {
    if (st.zs.valid() || (f.unit[0].flags & abi::kPipeEnvEnable) || one_in(2)) f.fog = abi::PipeFog::kOff, f.frag_flags &= ~abi::kPipeFragColorSum;
    if (f.unit[0].flags & abi::kPipeEnvEnable) {
        P::Sampler& s = st.tex[1][0].samp;
        for (float& c : s.border) c = static_cast<float>(rnd(16)) / 16;
        for (abi::PipeWrap& w : s.wrap)
            if (w == abi::PipeWrap::kClampToEdge && (s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear)) w = abi::PipeWrap::kClamp, s.min = s.mag;
    }
    if (one_in(4)) check(g_impact.base.hw_fill_rect(&g_impact.base, 0, 1280, 400 + rnd(100), 300 + rnd(100), 10, 10, rnd(~0u) & 0xffffff), "%s: 2D fill", g_where.c_str());
}

void open_board(uint8_t cfg = 0x62, uint8_t clk = 0x00, bool ge = g_with_ge) {
    g_emu = emu::Impact{};
    g_emu.cfg = cfg, g_emu.clk = clk, g_emu.monitor = 0x10;
    g_emu.rss_count = (cfg & 3) == 2 ? 2 : 1;
    g_emu.reset(1280, 1024);
    g_emu.error = [](const std::string& s) { check(false, "board: %s (%s)", s.c_str(), g_where.c_str()); };
    g_pcf = emu::Pcf8584{};
    g_emu.ddc_read = [](bool s1) { return g_pcf.read(s1); };
    g_emu.ddc_write = [](bool s1, uint8_t v) { g_pcf.write(s1, v); };
    g_dma.clear(), g_sys.clear(), g_faults.clear(), g_next_pa = 0x08000000, g_clock = 0;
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
    g_rig.tiled_color = ge, g_rig.color_fmts = {PipeFmt::kB8G8R8A8Unorm}, g_rig.target_alpha = false; // the frame buffer stores no alpha
    // one texture unit, no level of detail bias, GL_CLAMP and the border clamp share bit 14 of 0x180, no ADD
    g_rig.units = 1, g_rig.lod_bias = false, g_rig.mixed_clamps = false, g_rig.cube_levels = false;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv;
    g_rig.depth_for = [](PipeFmt) { return one_in(4) ? PipeFmt::kNone : PipeFmt::kZ24UnormS8Uint; };
    // the GE's single-precision viewport transform moves vertices by up to 1e-4 pixels: steep depth slopes then differ
    g_rig.z24_tolerance = ge ? 64 : 8;
    // the model rounds interpolated colours to 8 bits (the board's iterator precision is not known)
    g_rig.vertex_color_bits = 8;
    if (d.base.pipe_caps) d.base.pipe_caps(&d.base, g_rig.caps);
    g_rig.scene = [](P::State& st, P::Fixed& f) { ge_scene(st, f); };
    // no GE depth pixel path: the model's Z buffer is the card's depth
    g_rig.zs_pixels = [](const P::Surface& s) {
        std::vector<uint32_t> z(size_t{s.width} * s.height);
        for (uint32_t y = 0; y < s.height; ++y)
            for (uint32_t x = 0; x < s.width; ++x) z[size_t{y} * s.width + x] = g_emu.ge.z[size_t{y} * g_emu.W + x];
        return z;
    };
    g_rig.counts = [] {
        char line[256];
        snprintf(line, sizeof(line), "%llu triangles, %llu clears, %llu context switches; %llu texture loads, %llu strips, %llu texels, %llu textured fragments",
                 static_cast<unsigned long long>(g_emu.ge.tris), static_cast<unsigned long long>(g_emu.ge.clears), static_cast<unsigned long long>(g_emu.ge.switches),
                 static_cast<unsigned long long>(g_emu.ge.tex_loads), static_cast<unsigned long long>(g_emu.ge.tex_strips), static_cast<unsigned long long>(g_emu.ge.tex_pixels),
                 static_cast<unsigned long long>(g_emu.ge.tex_frags));
        return std::string(line);
    };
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

// A column (or row) i of a quad n pixels long with coordinates 0 .. c1 whose texel under nearest filtering depends on
// where the far vertex lies within the precision of the two rasterizers: the software pipe snaps vertices to 1/256 pixel
// (up to 1/512 off), the GE's NDC viewport transform moves them by ~1e-4 pixel, and GL asks floating-point results to 1
// part in 10^5. Near a texel edge the board model and the software pipe then take the texels on either side of it.
bool texel_edge(const P::Texture& t, uint32_t i, float n, float c1, bool rows) {
    constexpr double kMove = 1.0 / 512 + 1e-4, kRel = 1e-5;
    for (uint32_t l = 0; l < t.levels; ++l) {
        const double u = (i + 0.5) * c1 * std::max((rows ? t.height : t.width) >> l, 1u);
        if (std::floor(u / (n + kMove) * (1 - kRel)) != std::floor(u / (n - kMove) * (1 + kRel))) return true;
    }
    return false;
}

// b drawn to the w x h pixels at the top left with (0, 0) .. (s1, t1) at the corners, GL_REPLACE; the pixels that differ from
// the software pipe by more than tolerance, those on a texel edge under a nearest filter not counted
uint32_t tex_quad(const P::TexBinding& b, float w, float h, float s1, float t1, uint32_t tolerance) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    *f = {};
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->tex[1][0] = b;
    f->unit[0].flags = abi::kPipeEnvEnable;
    classic_env(f->unit[0].env, kReplaceEnv, 1);
    const float tc[4][3] = {{0, 0, 0}, {s1, 0, 0}, {0, t1, 0}, {s1, t1, 0}};
    std::vector<float> data;
    quad(data, 1, 0, w, h, 0, ~0u, tc);
    fb::tnl::Batch tri;
    tri.data = data.data(), tri.verts = 6, tri.stride = 10, tri.units = 1;
    g_notes.clear();
    check(dev()->draw_tris(dev(), *st, tri), "%s: draw: %s", g_where.c_str(), dev()->pipe_reason ? dev()->pipe_reason : "");
    on_reference(*st, nullptr, &tri);
    g_rig.finish();
    check(g_notes.empty(), "%s: %s reported missing", g_where.c_str(), g_notes.empty() ? "" : g_notes.begin()->c_str());
    const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false);
    const bool nearest = b.samp.min == abi::PipeFilter::kNearest || b.samp.mag == abi::PipeFilter::kNearest;
    uint32_t bad = 0;
    for (uint32_t y = 0; y < static_cast<uint32_t>(h); ++y)
        for (uint32_t x = 0; x < static_cast<uint32_t>(w); ++x)
            bad += distance(PipeFmt::kB8G8R8A8Unorm, hw[y * kW + x] | 0xff000000u, sw[y * kW + x] | 0xff000000u) > tolerance &&
                   !(nearest && (texel_edge(b.tex, x, w, s1, false) || texel_edge(b.tex, y, h, t1, true)));
    return bad;
}

// Alpha tested against a reference between two 8-bit steps, of interpolated colours times a texel (seed '50 12345'
// scene 13): the card's rounded colours decide only within half a colour step of the reference, as in test_pictures
// The depth clear word of the GE: d * 2^24, 1.0 as 0xffffff (traced: clear 0.75 stores what a quad at 0.75 draws)
void test_clear_depth() {
    open_board(0x62, 0x00, true);
    g_where = "depth clear";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, g_rig.depth_at);
    for (const auto& [depth, word] : {std::pair{0.75f, 0xc00000u}, std::pair{1.0f, 0xffffffu}, std::pair{0.0f, 0u}}) {
        P::Clear c;
        c.mask = abi::kPipeClearDepth | abi::kPipeClearNoMasks, c.depth = depth;
        check(dev()->pipe_clear(dev(), *st, c), "%s: clear", g_where.c_str());
        g_rig.finish();
        const uint32_t z = g_emu.ge.z[size_t{5} * g_emu.W + 7] & 0xffffff;
        check(z == word, "%s %g: word %06x, want %06x", g_where.c_str(), double(depth), z, word);
    }
}

void test_alpha_steps() {
    open_board(0x62, 0x00, true);
    g_where = "alpha steps";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    *f = {};
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, g_rig.depth_at);
    P::TexBinding& b = st->tex[1][0];
    b.tex = tex_desc(PipeTexTarget::k1D, 64, 1, PipeFmt::kB8G8R8A8Unorm, 1);
    b.tex.mem = {kTexAt, dev()->pipe_tex_size(dev(), b.tex)};
    const std::vector<uint32_t> texels(64, 0x88c0a0ffu);
    check(dev()->pipe_tex_write(dev(), b.tex, 0, 0, 0, 0, 64, 1, texels.data()), "%s: texture write", g_where.c_str());
    memcpy(g_mem + kTexAt, texels.data(), texels.size() * 4);
    b.samp.min = b.samp.mag = abi::PipeFilter::kLinear, b.samp.mip = abi::PipeMipFilter::kNone;
    b.samp.wrap[0] = b.samp.wrap[1] = abi::PipeWrap::kClamp;
    const float border[4] = {0.25f, 0.5f, 0.75f, 0.5f};
    memcpy(b.samp.border, border, sizeof(border));
    abi::PipeTexEnv& e = f->unit[0].env; // GL_MODULATE
    e.op_rgb = e.op_a = static_cast<uint32_t>(PipeEnvOp::kModulate);
    e.src_rgb[1] = e.src_a[1] = static_cast<uint32_t>(PipeEnvSrc::kPrevious);
    for (uint32_t& o : e.operand_a) o = static_cast<uint32_t>(PipeEnvOperand::kAlpha);
    f->unit[0].flags = abi::kPipeEnvEnable;
    f->alpha_func = PipeCompare::kGreater, f->alpha_ref = 98.5f / 255;
    st->blend[0].enable = true, st->blend[0].src_rgb = st->blend[0].src_a = abi::PipeBlendFactor::kDstColor, st->blend[0].dst_rgb = st->blend[0].dst_a = abi::PipeBlendFactor::kOne;
    st->ds.depth_test = st->ds.depth_write = true, st->ds.depth_func = PipeCompare::kLessEqual, st->ds.stencil = true;
    for (P::Stencil* sp : {&st->ds.front, &st->ds.back}) sp->zfail = sp->zpass = abi::PipeStencilOp::kInvert;
    P::Clear c;
    c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
    c.color[0] = c.color[1] = c.color[2] = 0.5f, c.depth = 0.6f, c.stencil = 0x77;
    check(clear_both(*st, c), "%s: clear", g_where.c_str());
    // behind the clear (alpha decides the depth fail's invert) and in front, alpha across the threshold the other way
    std::vector<float> d;
    constexpr float kQw = 256, kQh = 64;
    for (const float z : {0.8f, 0.4f})
        for (const int k : {0, 1, 2, 2, 1, 3}) {
            const bool right = k & 1, low = k >> 1, behind = z > 0.6f;
            const uint32_t a = (right == behind ? 0xe0u : 0x60u) + (low ? 3u : 0u);
            const fb::tnl::Vertex v = {right ? kQw : 0, low ? kQh : 0, z, 1.0f, a << 24 | 0x80c0e0u, 0xff000000u};
            const float tc[4] = {right ? 1.5f : 0.25f, 0.5f, 0, 1};
            const size_t at = d.size();
            d.resize(at + 10), memcpy(&d[at], &v, sizeof(v)), memcpy(&d[at + 6], tc, sizeof(tc));
        }
    fb::tnl::Batch tri;
    tri.data = d.data(), tri.verts = 12, tri.stride = 10, tri.units = 1;
    g_notes.clear();
    check(dev()->draw_tris(dev(), *st, tri), "%s: draw: %s", g_where.c_str(), dev()->pipe_reason ? dev()->pipe_reason : "");
    g_rig.finish();
    check(g_notes.empty(), "%s: %s reported missing", g_where.c_str(), g_notes.empty() ? "" : g_notes.begin()->c_str());
    const std::vector<uint8_t> start[2] = {ref_save(st->color[0]), ref_save(st->zs)};
    const float half = g_rig.vertex_color_bits ? 0.5f / static_cast<float>((1u << g_rig.vertex_color_bits) - 1) : 0.0f;
    std::vector<uint32_t> edge[2][2];
    for (int k = 0; k < 2; ++k) {
        f->alpha_ref = 98.5f / 255 + (k ? half : -half);
        on_reference(*st, nullptr, &tri);
        edge[k][0] = pixels(st->color[0], false), edge[k][1] = pixels(st->zs, false);
        ref_load(st->color[0], start[0]), ref_load(st->zs, start[1]);
    }
    f->alpha_ref = 98.5f / 255;
    on_reference(*st, nullptr, &tri);
    const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false), hz = pixels(st->zs, true), sz = pixels(st->zs, false);
    uint32_t bad = 0, undecided = 0, apart = 0;
    for (uint32_t y = 0; y < static_cast<uint32_t>(kQh); ++y)
        for (uint32_t x = 0; x < static_cast<uint32_t>(kQw); ++x) {
            const uint32_t i = y * kW + x;
            const bool differ = distance(PipeFmt::kB8G8R8A8Unorm, hw[i], sw[i]) > 3 || distance(PipeFmt::kZ24UnormS8Uint, hz[i], sz[i]) > g_rig.z24_tolerance;
            if (edge[0][0][i] != edge[1][0][i] || edge[0][1][i] != edge[1][1][i]) ++undecided, apart += differ;
            else bad += differ;
        }
    check(!bad && undecided && apart, "%s: %u pixels differ outside half a colour step of the reference, %u within it of %u", g_where.c_str(), bad, apart, undecided);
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
// then the minimum level of detail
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
                    uint32_t bad = tex_quad(b, static_cast<float>(qw), static_cast<float>(qh), s1, t1, 0);
                    check(!bad, "%s, base level: %u pixels differ", g_where.c_str(), bad);
                    b.tex.base_level = 0, b.samp.mip = abi::PipeMipFilter::kNearest, b.samp.min_lod = b.samp.max_lod = static_cast<float>(l);
                    bad = tex_quad(b, static_cast<float>(qw), static_cast<float>(qh), s1, t1, 0);
                    check(!bad, "%s, chain: %u pixels differ", g_where.c_str(), bad);
                }
            }
    }
    open_board(0x62, 0x00, true);
    P::TexBinding b; // the largest level of detail 0: the Rig's test_max_lod
    g_where = "texture, minimum level of detail";
    b.tex = tex_new(PipeTexTarget::k2D, 64, 32, PipeFmt::kR8G8B8A8Unorm, 7, kTexAt);
    for (uint32_t r = 0; r < 12; ++r) {
        b.samp = {};
        b.samp.mip = rnd(2) ? abi::PipeMipFilter::kLinear : abi::PipeMipFilter::kNearest, b.samp.min = b.samp.mag = rnd(2) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
        b.samp.min_lod = static_cast<float>(rnd(256)) / 64, b.samp.max_lod = rnd(2) ? 1000.0f : static_cast<float>(3 + rnd(4));
        const float w = frnd(4, 300);
        const uint32_t bad = tex_quad(b, w, std::min(w / 2, 199.0f), 1, 1, 3);
        check(bad <= w / 4, "%s %g to %g, mipmap %u filter %u: %u pixels differ", g_where.c_str(), b.samp.min_lod, b.samp.max_lod, static_cast<uint32_t>(b.samp.mip), static_cast<uint32_t>(b.samp.min), bad);
    }
    // run_impact.sh 20: at w 235 the centre of column 117 samples s 0.5, the edge of texels 1 and 2 of level 4; the
    // model's interpolation gave just below it, the software pipe 0.5 (115 pixels differed). run_impact.sh 50 12345:
    // row 28 of 60.7994 samples t 15.00015 texels of level 0, the software pipe took texel 14 (240 pixels differed).
    // run_impact.sh 30 99: row 6 of 11.5561 samples 8.9995 texels of level 1, the software pipe took texel 9 from the
    // far vertex snapped to 11.5547 (23 pixels differed).
    b.samp = {};
    b.samp.mip = abi::PipeMipFilter::kNearest, b.samp.min_lod = 3.59375f, b.samp.max_lod = 5;
    uint32_t edges = 0;
    for (uint32_t x = 0; x < 235; ++x) edges += texel_edge(b.tex, x, 235, 1, false);
    const uint32_t bad = tex_quad(b, 235, 117.5f, 1, 1, 0);
    check(!bad && edges == 1 && texel_edge(b.tex, 117, 235, 1, false), "%s 3.59375 to 5 at 235 pixels: %u pixels differ, %u texel edges", g_where.c_str(), bad, edges);
    b.samp.mip = abi::PipeMipFilter::kLinear, b.samp.min_lod = 0.296875f, b.samp.max_lod = 3;
    const float w2 = 121.59882f, h2 = w2 / 2;
    const uint32_t bad2 = tex_quad(b, w2, h2, 1, 1, 3);
    check(bad2 <= w2 / 4 && texel_edge(b.tex, 28, h2, 1, true) && !texel_edge(b.tex, 27, h2, 1, true), "%s 0.296875 to 3 at %g pixels: %u pixels differ",
          g_where.c_str(), w2, bad2);
    b.samp.min_lod = 0, b.samp.max_lod = 1000;
    const float w3 = 23.1122818f, h3 = w3 / 2;
    const uint32_t bad3 = tex_quad(b, w3, h3, 1, 1, 3);
    check(bad3 <= w3 / 4 && texel_edge(b.tex, 6, h3, 1, true) && !texel_edge(b.tex, 5, h3, 1, true), "%s 0 to 1000 at %g pixels: %u pixels differ",
          g_where.c_str(), w3, bad3);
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
        const uint32_t bad = tex_quad(b, frnd(1, 40), frnd(1, 40), 1, 1, 0);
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
    const uint32_t bad = tex_quad(b, 30, 30, 1, 1, 2);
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
        const uint32_t bad = tex_quad(c, std::min(w, 320.0f), std::min(w / 2, 200.0f), 1, 1, 0);
        check(bad <= static_cast<uint32_t>(w / 8), "%s %u: %u pixels differ", g_where.c_str(), r, bad);
    }
    check(g_emu.ge.tex_loads > loads + rounds / 2, "%s: %llu loads", g_where.c_str(), static_cast<unsigned long long>(g_emu.ge.tex_loads - loads));
}

} // namespace

// Textures in system pages of hw_sys_take and hw_sys_map load straight from their pages through selector 3, textures in
// host memory still through the staging pool. Given back, the board's table and the texture are gone.
void test_tex_sys() {
    open_board(0x62, 0x00, true);
    fb::FbDev& b = *dev();
    g_where = "textures in system pages";
    check(b.hw_sys_take && b.hw_sys_give && b.hw_sys_map && b.hw_sys_unmap && b.hw_sys_cpu && b.pipe_tex_sys && b.sys_max_addr == uint64_t{1} << 44, "%s: hooks", g_where.c_str());
    b.sys_limit = 32u << 20;
    auto direct = [&](const P::Texture& t, uint32_t levels, bool want) {
        const uint64_t d0 = g_impact.tex_direct, s0 = g_impact.tex_staged;
        P::TexBinding tb;
        tb.tex = t, tb.samp.mip = abi::PipeMipFilter::kNearest, tb.samp.min = tb.samp.mag = abi::PipeFilter::kNearest;
        const uint32_t bad = tex_quad(tb, 256, 128, 1, 1, 0);
        check(!bad && g_impact.tex_direct - d0 == (want ? levels : 0) && g_impact.tex_staged - s0 == (want ? 0 : levels),
              "%s: %u pixels differ, %llu levels from the pages, %llu staged", g_where.c_str(), bad, static_cast<unsigned long long>(g_impact.tex_direct - d0),
              static_cast<unsigned long long>(g_impact.tex_staged - s0));
    };
    const P::Texture desc = tex_desc(PipeTexTarget::k2D, 256, 256, PipeFmt::kB8G8R8A8Unorm, 9);
    const uint64_t size = b.pipe_tex_size(&b, desc);
    uint64_t off = 0, used = b.sys_used;
    uint8_t* cpu = nullptr;
    if (!check(b.hw_sys_take(&b, size, off, cpu) && off >= b.vram_bytes && cpu && b.sys_used == used + ((size + 4095) & ~uint64_t{4095}), "%s: taken", g_where.c_str())) return;
    check(b.hw_sys_cpu(&b, off, size) == cpu && !b.hw_sys_cpu(&b, off, size + 0x10000), "%s: CPU view", g_where.c_str());
    const P::Texture ts = tex_new(PipeTexTarget::k2D, 256, 256, PipeFmt::kB8G8R8A8Unorm, 9, static_cast<uint32_t>(off));
    direct(ts, 9, true);
    direct(tex_new(PipeTexTarget::k2D, 256, 256, PipeFmt::kR8G8B8A8Unorm, 9, kTexAt), 9, false);
    // rewritten texels load again from the pages
    const std::vector<uint32_t> px(size_t{256} * 256, rnd(~0u));
    check(b.pipe_tex_write(&b, ts, 0, 0, 0, 0, 256, 256, px.data()), "%s: write", g_where.c_str());
    memcpy(g_mem + ts.mem.vram, px.data(), px.size() * 4);
    direct(ts, 9, true);

    // a shared buffer's pages, each below the board's limit
    g_where = "texture in a shared buffer";
    gpu::Vec<uint64_t> bus;
    uint32_t page = 0, handle = 0;
    uint8_t* sp = im::sys_pages(&g_impact, size, bus, page, handle);
    uint64_t far = uint64_t{1} << 44, moff = 0;
    check(sp && !b.hw_sys_map(&b, &far, 1, page, sp, moff), "%s: a page past 2^44 refused", g_where.c_str());
    if (!check(b.hw_sys_map(&b, bus.data(), static_cast<uint32_t>(bus.size()), page, sp, moff) && moff >= b.vram_bytes && moff != off, "%s: mapped", g_where.c_str())) return;
    // gpu-srv's kBufWrite and buffer copies of a shared buffer: the 2D hooks reach its pages at their offset
    g_where = "writes and copies of a shared buffer";
    const uint64_t mapped = uint64_t{page} * bus.size();
    std::vector<uint8_t> src(3 * page + 100);
    for (uint8_t& v : src) v = static_cast<uint8_t>(rnd(256));
    bool wrote = b.pipe_write(&b, moff + 100, src.data(), static_cast<uint32_t>(src.size())) && !memcmp(sp + 100, src.data(), src.size());
    wrote &= b.pipe_write_rows(&b, moff + 8, 1024, src.data(), 64, 3);
    for (uint32_t r = 0; r < 3; ++r) wrote &= !memcmp(sp + 8 + r * 1024, src.data() + r * 64, 64);
    check(wrote, "%s: written", g_where.c_str());
    check(!b.pipe_write(&b, moff + mapped - 4, src.data(), 8) && !b.pipe_write_rows(&b, moff + mapped - 64, 64, src.data(), 64, 2),
          "%s: nothing past its end", g_where.c_str());
    // to host memory and back to the second page
    const std::vector<uint8_t> was(sp + 100, sp + 100 + src.size());
    check(b.pipe_copy(&b, kTexAt, moff + 100, src.size()) && !memcmp(g_host.data() + kTexAt, was.data(), was.size()) &&
              b.pipe_copy(&b, moff + page, kTexAt, 256) && !memcmp(sp + page, was.data(), 256) && !b.pipe_copy(&b, moff + mapped - 16, kTexAt, 32),
          "%s: copies", g_where.c_str());
    g_where = "texture in a shared buffer";
    direct(tex_new(PipeTexTarget::k2D, 256, 256, PipeFmt::kR8G8B8A8Unorm, 9, static_cast<uint32_t>(moff)), 9, true);
    auto gone = [](uint64_t at) {
        for (const im::TexRes& r : im::ge_of(&g_impact)->tex)
            if (r.vram == at) return false;
        return !g_impact.tbl[3].owner && !g_impact.tbl[3].entries;
    };
    b.hw_sys_unmap(&b, moff);
    check(gone(moff) && b.sys_used == used + ((size + 4095) & ~uint64_t{4095}), "%s: unmapped", g_where.c_str());
    im::sys_free(&g_impact, handle);

    g_where = "textures in system pages";
    const std::vector<uint32_t> px2(size_t{256} * 256, rnd(~0u));
    check(b.pipe_tex_write(&b, ts, 0, 0, 0, 0, 256, 256, px2.data()), "%s: write", g_where.c_str());
    memcpy(g_mem + ts.mem.vram, px2.data(), px2.size() * 4);
    direct(ts, 9, true);
    b.hw_sys_give(&b, off);
    check(gone(off) && b.sys_used == used && g_impact.sys.empty() && g_impact.sys_bus.empty() && !b.hw_sys_cpu(&b, off, 4), "%s: given back", g_where.c_str());
    g_rig.finish();
}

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
        test_tex_caps(), test_tex_transfers(rounds / 4), test_tex_loads(), test_tex_levels(), test_tex_tram(rounds / 4), test_clear_depth(), test_alpha_steps(), test_tex_sys();
        test_upload(), test_levels(), test_max_lod();
    } else {
        printf("  textures: none with the %s microcode (no pixel path tiles in its .u)\n", g_ucode_from.c_str());
    }
    test_pictures(rounds);
    open_board();
    test_2d(rounds / 4);
    printf("  board: %llu fills, %llu strips, %llu uploads, %llu reads, %llu FIFO words\n", static_cast<unsigned long long>(g_emu.fills),
           static_cast<unsigned long long>(g_emu.monos), static_cast<unsigned long long>(g_emu.uploads), static_cast<unsigned long long>(g_emu.readbacks),
           static_cast<unsigned long long>(g_emu.words));
    printf("IMPACT TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
