// Host test of the Wildcat II driver: the board bring-up and the mode set against the vendor traces of mesa-remeber
// (tools/wildcat2: wcemu.py runs the vendor miniport, wcgddemu.py the display driver), then mode setting, LUT, cursor,
// the 2D hooks, flips and the placement of the second screen on the card model of test/emu.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/3dlabs-wildcat/wildcat_hw.cc"
#include "drivers/3dlabs-wildcat/wildcat_engine.cc"
#include "drivers/3dlabs-wildcat/wildcat_3d.cc"
#include "drivers/3dlabs-wildcat/driver.cc"
#include "drivers/3dlabs-wildcat/test/emu.h"
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace i2c {
void udelay(uint32_t) {}
} // namespace i2c

namespace usr { // the allocator of mode.cc and gpu::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

using namespace fb;
using namespace fb::wildcat;

namespace {

uint32_t g_checks = 0, g_failed = 0;
std::string g_where;

void check(bool ok, const char* fmt, ...) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FAIL [%s] ", g_where.c_str());
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

// --- Bring-up: the register model of tools/wildcat2/init-test.c and wcemu.py ---

// The defaults of wcemu.py CFGBLK
void default_cfgblk(uint8_t* b) {
    memset(b, 0, kCfgBlkSize);
    b[0x04] = 0x11, b[0x05] = 1, b[0x06] = 66, b[0x07] = 100, b[0x12] = 100, b[0x13] = 100, b[0x18] = 50, b[0x21] = 0x08,
    b[0x37] = 0x19 << 3;
}

struct BringUp {
    std::vector<uint32_t> regs = std::vector<uint32_t>(0x10000 / 4);
    std::vector<uint8_t> bank[2];
    std::vector<uint32_t> readq;
    size_t rq_head = 0;
    std::vector<uint32_t> pend;
    uint32_t need = 0, addr = 0, left = 0;
    std::vector<std::string> out;

    void mem_wr(uint32_t a, uint32_t v) {
        std::vector<uint8_t>& b = bank[a >> 31];
        const size_t off = size_t{a & 0x7fffffff} * 4;
        if (off + 4 > b.size()) b.resize((off + 4 + 0xfffff) & ~size_t{0xfffff});
        memcpy(b.data() + off, &v, 4);
    }
    uint32_t mem_rd(uint32_t a) const {
        const std::vector<uint8_t>& b = bank[a >> 31];
        const size_t off = size_t{a & 0x7fffffff} * 4;
        uint32_t v = 0;
        if (off + 4 <= b.size()) memcpy(&v, b.data() + off, 4);
        return v;
    }
    // 0x55 addr n data.., 0x56 addr n (read back), 0x59 addr n (lane check), others one word
    void fifo(uint32_t v) {
        if (need && pend.size() >= 3 && pend[0] >> 24 == 0x55) {
            mem_wr(addr++, v);
            if (!--left) need = 0, pend.clear();
            return;
        }
        if (pend.empty()) need = (v >> 24 == 0x55 || v >> 24 == 0x56 || v >> 24 == 0x59) ? 3 : 1;
        pend.push_back(v);
        if (pend.size() < need) return;
        switch (pend[0] >> 24) {
            case 0x55:
                addr = pend[1], left = pend[2];
                if (left) return;
                break;
            case 0x56:
                for (uint32_t i = 0; i < pend[2]; ++i) readq.push_back(mem_rd(pend[1] + i));
                break;
            case 0x59:
                for (uint32_t i = 0; i < pend[2]; ++i) readq.push_back((pend[1] + i) | 0xf0000000);
                break;
        }
        need = 0, pend.clear();
    }
    uint32_t rd(uint32_t off) {
        const uint32_t v = regs[off / 4];
        if (off >= kStatus4010 && off < kStatus4010 + 0x1000 && (off & 0xff) == 0x10) return v | 4;
        switch (off) {
            case kSdramMode: return v | 0x2000000;
            case kUnitStatus: return v | 4;
            case kSerGo: return v & ~3u;
            case kFifoStatus: {
                const size_t n = (readq.size() - rq_head + 1) / 2; // qwords, as the miniport reads them
                return 0x8100 | static_cast<uint32_t>(n > 0xffff ? 0xffff : n) << 16;
            }
            case kFifo: return rq_head < readq.size() ? readq[rq_head++] : 0;
        }
        return v;
    }
    void wr(uint32_t off, uint32_t v) {
        char b[32];
        snprintf(b, sizeof(b), "W %04x %08x", off, v);
        out.emplace_back(b);
        if (off == kFifo) return fifo(v);
        regs[off / 4] = v;
    }
};

BringUp* g_bu;

uint32_t bu_rd(Hw&, uint32_t off) { return g_bu->rd(off); }
void bu_wr(Hw&, uint32_t off, uint32_t v) { g_bu->wr(off, v); }
uint8_t bu_rd8(Hw&, uint32_t off) { return static_cast<uint8_t>(g_bu->regs[off / 4] >> 8 * (off & 3)); }
void bu_udelay(Hw&, uint32_t) {}
void bu_cfg_wr(Hw&, uint32_t where, uint32_t v) {
    char b[32];
    snprintf(b, sizeof(b), "C %02x %02x%02x%02x%02x", where, v & 0xff, v >> 8 & 0xff, v >> 16 & 0xff, v >> 24);
    g_bu->out.emplace_back(b);
}
void bu_log(Hw&, const char* msg, uint32_t a, uint32_t b) { fprintf(stderr, "wildcat: %s %x %x\n", msg, a, b); }
constexpr HwOps kBuOps = {bu_rd, bu_wr, bu_rd8, bu_udelay, bu_cfg_wr, bu_log};

std::vector<std::string> read_lines(const std::string& path) {
    std::vector<std::string> v;
    std::ifstream f(path);
    for (std::string l; std::getline(f, l);) v.push_back(l);
    return v;
}

// First difference of two write sequences, -1 if equal
long first_diff(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    const size_t n = a.size() < b.size() ? a.size() : b.size();
    for (size_t i = 0; i < n; ++i)
        if (a[i] != b[i]) return static_cast<long>(i);
    return a.size() == b.size() ? -1 : static_cast<long>(n);
}

void report_diff(const std::vector<std::string>& ours, const std::vector<std::string>& ref, long at) {
    for (long i = at > 3 ? at - 3 : 0; i < at + 4; ++i)
        fprintf(stderr, "  %6ld  ours %-16s  reference %s\n", i, static_cast<size_t>(i) < ours.size() ? ours[i].c_str() : "-",
                static_cast<size_t>(i) < ref.size() ? ref[i].c_str() : "-");
}

void prepare(BringUp& bu, Hw& hw, const uint8_t* blk) {
    g_bu = &bu;
    hw = Hw{};
    hw.ops = &kBuOps;
    hw.cls = Class::kII;
    for (uint32_t i = 0; i < kCfgBlkSize; ++i) bu.regs[(kCfgBlk + i) / 4] |= uint32_t{blk[i]} << 8 * (i & 3);
}

// hw_init against the miniport's writes (wcemu.py --stage init --raw, board 5110). The PCI config writes before the
// first register write belong to HwFindAdapter, not to the bring-up.
void test_bringup(const std::string& dir) {
    g_where = "bring-up";
    std::vector<std::string> ref = read_lines(dir + "/vendor.raw");
    if (ref.empty()) {
        check(false, "%s/vendor.raw missing (tools/wildcat2/wcemu.py --stage init --raw)", dir.c_str());
        return;
    }
    while (!ref.empty() && ref[0][0] == 'C') ref.erase(ref.begin());
    uint8_t blk[kCfgBlkSize];
    default_cfgblk(blk);
    BringUp bu;
    Hw hw;
    prepare(bu, hw, blk);
    hw.is_5110 = true;
    check(hw_init(hw), "hw_init failed");
    const long at = first_diff(bu.out, ref);
    check(at < 0, "%zu writes, the miniport %zu, first difference at %ld", bu.out.size(), ref.size(), at);
    if (at >= 0) report_diff(bu.out, ref, at);
    printf("bring-up: %zu writes, %s the vendor miniport\n", bu.out.size(), at < 0 ? "identical to" : "DIFFERENT from");
}

// display_mode against wcgddemu.py's mode set of the display driver. The engine set 0x3188 bit 4 before; the vendor
// selects the head around the 31a0 write once more and leaves unit 0 selected, so unit selects are not compared.
void test_mode_trace(const std::string& dir) {
    static const Mode kModes[] = {
        {640, 656, 752, 800, 480, 490, 492, 525, 25175, false, false},
        {1024, 1048, 1184, 1344, 768, 771, 777, 806, 65000, false, false},
    };
    for (uint32_t m = 0; m < 2; ++m) {
        g_where = "mode trace " + std::to_string(m + 1);
        std::vector<std::string> ref = read_lines(dir + "/trace-mode" + std::to_string(m + 1) + ".raw");
        if (ref.empty()) {
            check(false, "trace-mode%u.raw missing", m + 1);
            continue;
        }
        uint8_t blk[kCfgBlkSize];
        default_cfgblk(blk);
        BringUp bu;
        Hw hw;
        prepare(bu, hw, blk);
        check(cfg_decode(hw), "cfg_decode");
        bu.regs[kUnitSel / 4] = unit(0);
        bu.regs[kCtl3188 / 4] = 0x10;
        check(display_mode(hw, kModes[m]), "display_mode");
        auto strip = [](std::vector<std::string>& v) {
            std::vector<std::string> o;
            for (std::string& s : v)
                if (s.compare(0, 6, "W 8040") != 0) o.push_back(s);
            v.swap(o);
        };
        strip(bu.out), strip(ref);
        const long at = first_diff(bu.out, ref);
        check(at < 0, "first difference at %ld", at);
        if (at >= 0) report_diff(bu.out, ref, at);
        printf("mode %ux%u: %zu writes, %s the display driver\n", kModes[m].hdisplay, kModes[m].vdisplay, bu.out.size(),
               at < 0 ? "identical to" : "DIFFERENT from");
    }
}

// --- The driver on the card model ---

emu::Wildcat g_card;
std::vector<uint8_t> g_aperture;
constexpr uintptr_t kRegs = 0x10000000;

} // namespace

namespace fb::wildcat {
uint8_t r8(uintptr_t, uintptr_t off) { return g_card.read8(static_cast<uint32_t>(off)); }
uint32_t r32(uintptr_t, uintptr_t off) { return g_card.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_card.write(static_cast<uint32_t>(off), v); }

namespace {
uint32_t m_rd(Hw&, uint32_t off) { return g_card.read(off); }
void m_wr(Hw&, uint32_t off, uint32_t v) { g_card.write(off, v); }
uint8_t m_rd8(Hw&, uint32_t off) { return g_card.read8(off); }
void m_udelay(Hw&, uint32_t) {}
void m_cfg_wr(Hw&, uint32_t, uint32_t) {}
void m_log(Hw&, const char* msg, uint32_t a, uint32_t b) { fprintf(stderr, "wildcat: %s %x %x\n", msg, a, b); }
constexpr HwOps kModelOps = {m_rd, m_wr, m_rd8, m_udelay, m_cfg_wr, m_log};
} // namespace

void hw_bind(Dev& d) {
    d.hw.ops = &kModelOps;
    d.hw.priv = &d;
}
void udelay(Dev&, uint32_t) {}
void note(Dev&, const char* msg, uint32_t v) { fprintf(stderr, "wildcat: %s %u\n", msg, v); }
} // namespace fb::wildcat

namespace {

Dev g_d;

// A TCAT image: one resident segment of n 256 bit words and an overlay that is not loaded
std::vector<uint8_t> tcat(uint32_t n) {
    std::vector<uint8_t> v(16 + 2 * (16 + size_t{n} * 32));
    auto put = [&](size_t at, uint32_t x) { memcpy(v.data() + at, &x, 4); };
    memcpy(v.data(), "TCAT", 4);
    put(12, 1 << 8 | 2);
    put(16, 0), put(24, 0x100), put(28, n);
    for (uint32_t i = 0; i < 8 * n; ++i) put(32 + 4 * i, i * 0x01010101u);
    const size_t o = 32 + size_t{n} * 32;
    put(o, 5), put(o + 8, 0x400), put(o + 12, n);
    return v;
}

// A running board of 32 MiB frame buffer, one unit, the aperture of the frame buffer size
bool start_card() {
    g_aperture.assign(size_t{32} << 20, 0x20);
    g_card = emu::Wildcat{};
    g_card.aperture = &g_aperture;
    g_card.error = [](const std::string& s) { check(false, "card: %s", s.c_str()); };
    default_cfgblk(g_card.cfg);
    g_card.cfg[0x30] = 2; // 32 MiB frame buffer
    g_card.unit_reg[0][kDispSync] = 1;
    g_card.unit_reg[0][kDispCfg] = 0x1a0a0099;

    Dev& d = g_d;
    d = Dev{};
    d.regs = kRegs;
    d.vram = g_aperture.data();
    d.vram_size = g_aperture.size();
    d.vram_bus = g_card.bus;
    d.base.name = "3dlabs-wildcat2";
    hw_bind(d);
    d.fw_running = hw_running(d.hw);
    check(d.fw_running, "running board not seen");
    check(cfg_decode(d.hw), "cfg_decode");
    const std::vector<uint8_t> img = tcat(16);
    check(ucode_load(d, img.data(), img.size()), "microcode");
    check(g_card.ucode_words == 16 && g_card.ga_init && g_card.sincos, "microcode %u words, GA init %d, sin/cos %d", g_card.ucode_words, g_card.ga_init, g_card.sincos);
    d.ucode = engine_init(d);
    check(d.ucode, "engine_init");
    init_display(d);
    return d.ucode;
}

void test_mode(uint32_t w, uint32_t h) {
    g_where = "mode " + std::to_string(w) + "x" + std::to_string(h);
    Dev& d = g_d;
    const uint32_t clears = g_card.clears;
    check(d.base.hw_set_mode(&d.base, w, h, 32), "set_mode");
    check(g_card.width() == w && g_card.height() == h, "window %ux%u", g_card.width(), g_card.height());
    check(g_card.pitch() == layout_pitch(w) && d.base.pitch == layout_pitch(w) * 4, "pitch %u", g_card.pitch());
    check(g_card.screen_base(0) == 0 && g_card.screen_base(1) == d.window && d.window == layout_window(w, h), "screen windows");
    check(g_card.clears == clears + 1, "one frame buffer clear");
    check(g_card.displayed == 0 && d.displayed == 0, "screen A shown");
    check(d.base.fb_bytes == size_t{d.base.pitch} * h && d.base.vram_bytes == g_aperture.size(), "sizes");
    bool ramp = true;
    for (uint32_t i = 0; i < 256; ++i) ramp &= g_card.lut[i] == ((i << 2 | i >> 6) * 0x100401u);
    check(ramp, "LUT ramp");
}

// --- 2D on both screens against a plain model of the pixels ---

struct Ref {
    uint32_t w, h;
    std::vector<uint32_t> px[2];
};

uint32_t& at(Ref& r, uint32_t s, uint32_t x, uint32_t y) { return r.px[s][size_t{y} * r.w + x]; }

uint32_t card_px(uint32_t s, uint32_t x, uint32_t y) {
    uint32_t v;
    memcpy(&v, g_aperture.data() + s * uint64_t{g_d.window} + (uint64_t{y} * g_card.pitch() + x) * 4, 4);
    return v;
}

void compare(Ref& r, const char* what) {
    uint32_t bad = 0, fx = 0, fy = 0, fs = 0;
    for (uint32_t s = 0; s < 2; ++s)
        for (uint32_t y = 0; y < r.h; ++y)
            for (uint32_t x = 0; x < r.w; ++x)
                if (card_px(s, x, y) != at(r, s, x, y) && !bad++) fs = s, fx = x, fy = y;
    check(!bad, "%s: %u pixels differ, first screen %u (%u, %u): %08x, expected %08x", what, bad, fs, fx, fy,
          bad ? card_px(fs, fx, fy) : 0, bad ? at(r, fs, fx, fy) : 0);
}

void test_2d(uint32_t rounds, uint32_t seed) {
    Dev& d = g_d;
    FbDev& b = d.base;
    std::mt19937 rng(seed);
    auto rnd = [&](uint32_t n) { return n ? static_cast<uint32_t>(rng() % n) : 0u; };
    Ref r{b.width, b.height, {}};
    for (uint32_t s = 0; s < 2; ++s) r.px[s].assign(size_t{r.w} * r.h, 0);
    const uint32_t pitch_px = b.pitch / 4;
    for (uint32_t i = 0; i < rounds; ++i) {
        g_where = "2D round " + std::to_string(i) + " seed " + std::to_string(seed);
        const uint32_t s = rnd(2), w = 1 + rnd(r.w / 2), h = 1 + rnd(r.h / 2), x = rnd(r.w - w + 1), y = rnd(r.h - h + 1);
        const uint32_t off = s * d.window;
        switch (rnd(5)) {
            case 0: {
                const uint32_t c = rng() & 0xffffff;
                check(b.hw_fill_rect(&b, off, pitch_px, x, y, w, h, c), "fill");
                for (uint32_t j = 0; j < h; ++j)
                    for (uint32_t k = 0; k < w; ++k) at(r, s, x + k, y + j) = c;
                break;
            }
            case 1:
            case 2: {
                // overlapping copies in one screen, or from the other one
                const uint32_t ss = rnd(3) ? s : s ^ 1;
                const uint32_t sx = rnd(2) ? rnd(r.w - w + 1) : (x + rnd(9) - 4 + r.w) % (r.w - w + 1);
                const uint32_t sy = rnd(2) ? rnd(r.h - h + 1) : (y + rnd(9) - 4 + r.h) % (r.h - h + 1);
                check(b.hw_blit_2d(&b, off, ss * d.window, pitch_px, x, y, sx, sy, w, h), "copy");
                std::vector<uint32_t> tmp(size_t{w} * h);
                for (uint32_t j = 0; j < h; ++j)
                    for (uint32_t k = 0; k < w; ++k) tmp[size_t{j} * w + k] = at(r, ss, sx + k, sy + j);
                for (uint32_t j = 0; j < h; ++j)
                    for (uint32_t k = 0; k < w; ++k) at(r, s, x + k, y + j) = tmp[size_t{j} * w + k];
                break;
            }
            case 3: {
                const uint32_t mw = 1 + rnd(70), mh = 1 + rnd(40), mx = rnd(r.w - mw + 1), my = rnd(r.h - mh + 1);
                const uint32_t fg = rng() & 0xffffff, bg = rng() & 0xffffff, row = (mw + 7) / 8;
                std::vector<uint8_t> bits(size_t{row} * mh);
                for (uint8_t& v : bits) v = static_cast<uint8_t>(rng());
                check(b.hw_blit_mono1bpp(&b, off, pitch_px, mx, my, mw, mh, fg, bg, bits.data(), bits.size()), "mono");
                for (uint32_t j = 0; j < mh; ++j)
                    for (uint32_t k = 0; k < mw; ++k) at(r, s, mx + k, my + j) = bits[size_t{j} * row + k / 8] >> (7 - k % 8) & 1 ? fg : bg;
                break;
            }
            case 4:
                // flip; drawing stays in the screen it names
                check(b.hw_set_scanout(&b, s * d.window, true), "flip");
                check(g_card.displayed == static_cast<int>(s), "screen %u not shown", s);
                break;
        }
        if (i % 16 == 15 || i + 1 == rounds) {
            b.hw_wait_idle(&b);
            compare(r, "after the batch");
        }
    }
    // outside the screens and wrong pitches are declined
    g_where = "2D limits";
    check(!b.hw_fill_rect(&b, 0, pitch_px / 2, 0, 0, 1, 1, 0), "other pitch declined");
    check(!b.hw_fill_rect(&b, 2 * d.window, pitch_px, 0, 0, 1, 1, 0), "depth window declined");
    check(!b.hw_fill_rect(&b, 0, pitch_px, r.w - 1, 0, 2, 1, 0), "rectangle beyond the screen declined");
    printf("2D: %u fills, %u copies, %u monos, %u flips on the card model\n", g_card.fills, g_card.copies, g_card.monos, g_card.selects);
}

void test_cursor() {
    g_where = "cursor";
    Dev& d = g_d;
    FbDev& b = d.base;
    std::vector<uint32_t> img(64 * 64, 0);
    // a white 10x10 square with a black frame, hot spot (40, 36): the 32x32 window starts at (9, 5)
    for (uint32_t y = 30; y < 42; ++y)
        for (uint32_t x = 34; x < 46; ++x) img[y * 64 + x] = (y == 30 || y == 41 || x == 34 || x == 45) ? 0xff000000 : 0xffffffff;
    const uint32_t loads = g_card.cursor_loads;
    check(b.hw_cursor_set(&b, img.data(), 40, 36), "set");
    check(g_card.cursor_loads == loads + 1 && (g_card.cursor_mode & 0xffff0000) == kCursorShape, "64 rows");
    check((g_card.cursor_mode & 0xff) == 40 - 9 && (g_card.cursor_mode >> 8 & 0xff) == 36 - 5, "hot spot %08x", g_card.cursor_mode);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < 32; ++y)
        for (uint32_t x = 0; x < 32; ++x) {
            const uint32_t p = img[(y + 5) * 64 + x + 9];
            const int want = (p >> 24) < 0x80 ? 0 : (p & 0xffffff) ? 2 : 1;
            bad += g_card.cursor_pixel(x, y) != want;
        }
    check(!bad, "%u cursor pixels differ", bad);
    check(b.hw_cursor_move(&b, 100, 200, true) && g_card.cursor_pos == (200u << 16 | 100), "position %08x", g_card.cursor_pos);
    check(b.hw_cursor_move(&b, 100, 200, false) && g_card.cursor_pos == kCursorHide, "hidden");
}

// An EDID 1.3 block with the preferred detailed timing 1152x864 at 75 Hz (108 MHz, VESA)
std::vector<uint8_t> edid_1152() {
    std::vector<uint8_t> e(128, 0);
    const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memcpy(e.data(), hdr, 8);
    e[18] = 1, e[19] = 3, e[20] = 0x0e, e[24] = 0x0a;
    const uint32_t clk = 10800, ha = 1152, hb = 448, va = 864, vb = 36, hso = 64, hsw = 128, vso = 1, vsw = 3;
    uint8_t* d = e.data() + 54;
    d[0] = clk & 0xff, d[1] = clk >> 8, d[2] = ha & 0xff, d[3] = hb & 0xff, d[4] = (ha >> 8) << 4 | hb >> 8;
    d[5] = va & 0xff, d[6] = vb & 0xff, d[7] = (va >> 8) << 4 | vb >> 8, d[8] = hso, d[9] = hsw, d[10] = vso << 4 | vsw;
    d[17] = 0x1e;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum += e[i];
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

// The monitor's preferred mode through DDC
void test_edid() {
    g_where = "EDID";
    emu::DdcSlave mon;
    mon.edid = edid_1152();
    g_card.ddc = &mon;
    Dev& d = g_d;
    check(start_display(d), "start_display");
    check(d.base.edid_len == 128 && d.base.edid_data && !memcmp(d.base.edid_data, mon.edid.data(), 128), "EDID read");
    check(d.base.width == 1152 && d.base.height == 864 && g_card.width() == 1152, "preferred mode, %ux%u", d.base.width, d.base.height);
    check((g_card.read(kDdc0) & 3) == 3, "lines released");
    g_card.ddc = nullptr;
}

void test_place() {
    g_where = "placement";
    Dev& d = g_d;
    FbDev& b = d.base;
    BoPlace q;
    q.kind = BoKind::kColor, q.width = b.width, q.height = b.height, q.pitch = b.pitch, q.bytes = size_t{b.pitch} * b.height;
    uint64_t off = 0;
    check(b.hw_bo_place(&b, q, off) && off == d.window, "screen B for a screen-size colour buffer");
    uint64_t off2 = 0;
    check(!b.hw_bo_place(&b, q, off2), "a second one goes to system memory");
    check(!b.hw_set_mode(&b, 640, 480, 32) || b.width == q.width, "no other mode while B is placed");
    BoPlace z = q;
    z.kind = BoKind::kDepth;
    check(!b.hw_bo_place(&b, z, off2), "no depth window without 3D");
    BoPlace t = q;
    t.kind = BoKind::kLinear;
    check(!b.hw_bo_place(&b, t, off2), "linear refused");
    BoPlace s = q;
    s.width = 64;
    check(!b.hw_bo_place(&b, s, off2), "other size refused");
    b.hw_bo_unplace(&b, off, q.bytes);
    check(b.hw_bo_place(&b, q, off2) && off2 == d.window, "B again after the release");
    b.hw_bo_unplace(&b, off2, q.bytes);
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 400;
    const uint32_t seed = argc > 2 ? static_cast<uint32_t>(atoi(argv[2])) : 1;
    const char* home = getenv("HOME");
    const std::string dir = getenv("WILDCAT_TRACES") ? getenv("WILDCAT_TRACES") : std::string(home ? home : ".") + "/src/mesa-remeber/tmp/wildcat2";
    test_bringup(dir);
    test_mode_trace(dir);
    if (start_card()) {
        test_mode(1280, 1024);
        test_2d(rounds, seed);
        test_cursor();
        test_place();
        test_mode(1024, 768);
        test_2d(rounds / 4, seed + 1);
        test_edid();
        test_2d(rounds / 4, seed + 2);
    }
    printf("WILDCAT TEST %s (%u checks, %u failed)\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
