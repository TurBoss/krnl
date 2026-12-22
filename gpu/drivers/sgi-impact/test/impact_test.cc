// Host test of the IMPACT driver: what it sends to a model of the board gives the pictures and memory the 2D hooks,
// transfers, slots, cursor and scanout promise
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
} // namespace fb::impact

namespace {

using fb::impact::g_impact;
namespace im = fb::impact;

constexpr uint32_t kHost = 16u << 20;

void open_board(uint8_t cfg = 0x62, uint8_t clk = 0x00) {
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
    check(im::dma_alloc(&d, abi::kDmaAllocMaxPages * 4096u, d.pool) && im::board_start(&d), "board start");
    g_rig.name = "IMPACT", g_rig.dev = &d.base, g_rig.vram = &g_host;
    g_rig.open = [] { open_board(); };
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

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 200;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    test_board(), test_start(), test_transfers(rounds / 4), test_cursor(), test_scanout(), test_color(rounds);
    open_board();
    test_2d(rounds);
    printf("  board: %llu fills, %llu strips, %llu uploads, %llu reads, %llu FIFO words\n", static_cast<unsigned long long>(g_emu.fills),
           static_cast<unsigned long long>(g_emu.monos), static_cast<unsigned long long>(g_emu.uploads), static_cast<unsigned long long>(g_emu.readbacks),
           static_cast<unsigned long long>(g_emu.words));
    printf("IMPACT TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
