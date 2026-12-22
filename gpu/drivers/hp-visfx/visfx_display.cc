// HP VISUALIZE-FX: timing blocks (flash monitor records, setmon's blocks, timings of the fitted 0x800058 rule), pixel
// PLL, DDC, scanout of image buffers A and B, LUT and the cursor plane
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/hp-visfx/visfx.h"

#include "common/klog.h"
#include "drivers/common/edid.h"

namespace fb::visfx {

namespace {

constexpr uint32_t kPllRef = 20250, kPllTries = 30, kPllDelayMs = 10, kMaxRefresh = 90;
constexpr uint32_t kMonRecords[] = {0x60000, 0x50000, 0x40000};
constexpr char kMonMagic[] = "VALID USER HEADER";

// setmon's FX5 blocks (PHSS_32939), as the flash takes them: w, h, p0, p1, 0x800060, 0x800068, 0x800044, 0x800058, 0x800048
constexpr Timing kSetmon[] = {
    {1600, 1200, 0x00524f07, 0x00522703, 0x12f2fc3f, 0x002d0200, 0x000c0000, 0x0001211b, 0, TimingSource::kSetmon},
    {1600, 1024, 0x00522904, 0x00522904, 0x12f27c1f, 0x00270202, 0x00000000, 0x000120d6, 0, TimingSource::kSetmon},
    {1920, 1200, 0x00527b0c, 0x00527b0c, 0x14f33c7f, 0x00250200, 0x00000000, 0x00012260, 0, TimingSource::kSetmon},
    {1920, 1080, 0x00525708, 0x00525708, 0x14f33c7f, 0x00260200, 0x00000000, 0x00012260, 0, TimingSource::kSetmon},
    {1280, 1024, 0x00524106, 0x00524106, 0x0ef23c5f, 0x00380200, 0x00080000, 0x0001213b, 0, TimingSource::kSetmon},
    {1024, 768, 0x00522f06, 0x00522f06, 0x0bf1bc4f, 0x00320200, 0x00080000, 0x000120c3, 0, TimingSource::kSetmon},
    {1280, 1024, 0x00524508, 0x00524508, 0x0df27c3f, 0x002b0200, 0x000c0000, 0x000120d0, 0, TimingSource::kSetmon},
    {1024, 768, 0x0052370b, 0x00521b05, 0x0cf17c2f, 0x00230200, 0x000c0000, 0x00012029, 0, TimingSource::kSetmon},
    {1280, 1024, 0x00524f0b, 0x00522705, 0x0f723c0f, 0x00250200, 0x00010000, 0x0001209a, 0, TimingSource::kSetmon},
    {1600, 1200, 0x00523f07, 0x00521f03, 0x12f2fc3f, 0x002d0200, 0x000d0000, 0x00012073, 0, TimingSource::kSetmon},
    {1920, 1200, 0x00524b09, 0x00522504, 0x04f07c2f, 0x00190502, 0x00050000, 0x00012260, 0, TimingSource::kSetmon},
};

// VESA DMT timings with more blanking than the fit allows: (M + 1) / (N + 1) below HP's range, the lock bit decides
struct Dmt {
    uint32_t clock;
    uint16_t w, h, hfp, hsw, hbp, vfp, vsw, vbp;
    uint8_t m, n;
};
constexpr Dmt kDmt[] = {{25175, 640, 480, 16, 96, 48, 10, 2, 33, 20, 16}, {65000, 1024, 768, 24, 136, 160, 3, 6, 29, 45, 14}};

bool timing_sane(const Timing& t) { return t.w >= 320 && t.w <= 4096 && t.h >= 200 && t.h <= 4096 && (t.pll1 & 0xff00) && (t.pll1 & 0xff) != 0xff; }

int timing_add(VisfxDev* d, const Timing& t) {
    if (!timing_sane(t)) return -1;
    for (uint32_t i = 0; i < d->timings.size(); ++i) {
        const Timing& o = d->timings[i];
        if (o.w == t.w && o.h == t.h && o.pll1 == t.pll1 && o.htim == t.htim && o.vtim == t.vtim && o.output == t.output && o.r58 == t.r58)
            return static_cast<int>(i);
    }
    return d->timings.push(t) ? static_cast<int>(d->timings.size() - 1) : -1;
}

// B2_ETG of HP's Linux X driver: 750 core clocks in pixels against porches and sync
uint32_t etg(uint32_t clock_khz, uint32_t hfp, uint32_t hsw, uint32_t hbp) {
    const uint32_t t = clock_khz * 25 / 6000, a = hfp + 1, b = hsw + 1, c = hbp + 1;
    if (t >= a + b + c) return 0x12000 | (t - a - b - c);
    if (t >= b + c) return 0x12001;
    if (t >= c) return 0x12000 | (t - c);
    return 0x1000 | t;
}

void pll_words(uint32_t m, uint32_t n, uint32_t& p0, uint32_t& p1) {
    p1 = 0x00520000 | (m - 1) << 8 | (n - 1);
    p0 = m <= 40 && 2 * n <= 18 ? 0x00520000 | (2 * m - 1) << 8 | (2 * n - 1) : p1;
}

uint32_t round8(uint32_t x) {
    const uint32_t r = (x + 4) / 8 * 8;
    return r < 8 ? 8 : r;
}

// The flash records in region 0, timing block at record + 0x20
void flash_timings(VisfxDev* d) {
    for (const uint32_t rec : kMonRecords) {
        char magic[20];
        for (uint32_t i = 0; i < sizeof(magic); i += 4) {
            const uint32_t v = flash_rd(d, rec + i);
            for (uint32_t k = 0; k < 4; ++k) magic[i + k] = static_cast<char>(v >> (24 - 8 * k));
        }
        if (__builtin_memcmp(magic, kMonMagic, sizeof(kMonMagic) - 1)) continue;
        uint32_t b[24];
        for (uint32_t i = 0; i < 24; ++i) b[i] = flash_rd(d, rec + 0x20 + 4 * i);
        Timing t;
        t.w = b[0] & 0xffff, t.h = b[1] >> 16, t.pll0 = b[2], t.pll1 = b[3], t.htim = b[6], t.vtim = b[7], t.output = b[8], t.r58 = b[9];
        t.r48 = b[11], t.source = TimingSource::kFlash;
        timing_add(d, t);
    }
}

void gen_add(VisfxDev* d, uint32_t w, uint32_t h, uint32_t rate) {
    Timing t;
    if (!gen_timing(w, h, rate, t)) return;
    t.output = 1u << 19; // CVT polarity: hsync negative, vsync positive
    timing_add(d, t);
}

// --- DDC: B2_DDC bit banging, B2_CFG VMS set around transfers, paced (unpaced reads reset the C3700) ---

constexpr uint32_t kDdcHalfUs = 20, kDdcBurst = 128, kDdcPauseMs = 2;
uint32_t g_ddc_ops = 0;

void ddc_pace(VisfxDev* d) {
    if (!(++g_ddc_ops % kDdcBurst)) sleep_ms(d, kDdcPauseMs);
}
void ddc_set(void* ctx, bool sda, bool scl) {
    VisfxDev* d = static_cast<VisfxDev*>(ctx);
    ddc_pace(d);
    w32(d->regs, kDdc, (sda ? kDdcSda : 0u) | (scl ? kDdcScl : 0u));
}
bool ddc_sda(void* ctx) {
    VisfxDev* d = static_cast<VisfxDev*>(ctx);
    ddc_pace(d);
    return r32(d->regs, kDdc) & kDdcSdaPin;
}
bool ddc_scl(void* ctx) {
    VisfxDev* d = static_cast<VisfxDev*>(ctx);
    ddc_pace(d);
    return r32(d->regs, kDdc) & kDdcSclPin;
}
constexpr i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

} // namespace

bool ddc_read_edid(VisfxDev* d, gpu::Vec<uint8_t>& out) {
    if (!drain(d)) return false;
    const uint32_t cfg = r32(d->regs, kOutputCtrl);
    w32(d->regs, kOutputCtrl, cfg | kCfgVms);
    i2c::BitBang bb;
    edid_ddc_init(bb, &kDdcOps, d, "visfx DDC");
    bb.half_us = kDdcHalfUs;
    const bool ok = edid_read_all(bb.ad, out);
    w32(d->regs, kOutputCtrl, cfg);
    return ok;
}

// The timing of w x h at rate Hz with the least vertical, then the longest horizontal blanking the PLL reaches, inside
// the fitted 0x800058 range and with CRT retraces of at least 2.9 us and 550 us
bool gen_timing(uint32_t w, uint32_t h, uint32_t rate, Timing& t) {
    const uint32_t vsw = w * 3 == h * 4 ? 4 : w * 9 == h * 16 ? 5 : 6;
    uint32_t best_vt = ~0u, best_hb = 0;
    for (uint32_t n = 4; n <= 18; ++n)
        for (uint32_t m = 28; m <= 124; ++m) {
            const uint32_t clock = kPllRef * m / n;
            if (clock > 202500) continue;
            for (uint32_t hb = 400; hb >= 64; hb -= 8) {
                const uint32_t ht = w + hb, vt = (clock * 1000 + ht * rate / 2) / (ht * rate);
                const uint32_t vmin = (550 * clock + ht * 1000 - 1) / (ht * 1000);
                const int v = static_cast<int>(clock * 25 / 6000) - static_cast<int>(hb);
                if (uint64_t{hb} * 1000000 < uint64_t{2900} * clock) break;
                if (v < 0x028 || v > 0x13b || clock / ht > 108 || vt < h + vmin || vt > h * 3 / 2 || vt > best_vt || (vt == best_vt && hb <= best_hb))
                    continue;
                const uint32_t hfp = round8(clock * 3 / 10000), hsw = round8(clock / 1000);
                if (hfp + hsw + 8 > hb || hb - hfp - hsw > 1024) continue;
                const uint32_t vfp = 3 + (vt - h - vmin) / 2;
                if (vfp + vsw + 1 > vt - h || vfp > 256 || vt - h - vfp - vsw > 256) continue;
                best_vt = vt, best_hb = hb;
                t = Timing{};
                t.w = w, t.h = h, t.source = TimingSource::kGenerated;
                pll_words(m, n, t.pll0, t.pll1);
                t.htim = (hb - hfp - hsw - 1) << 20 | (hsw - 1) << 10 | (hfp - 1);
                t.vtim = (vt - h - vfp - vsw - 1) << 16 | (vsw - 1) << 8 | (vfp - 1);
                t.r58 = etg(clock, hfp, hsw, hb - hfp - hsw);
            }
        }
    return best_vt != ~0u;
}

uint32_t timing_clock(const Timing& t) { return kPllRef * ((t.pll1 >> 8 & 0xff) + 1) / ((t.pll1 & 0xff) + 1); }

bool timing_mode(const Timing& t, modes::ModeTiming& m) {
    m = modes::ModeTiming{};
    m.clock = timing_clock(t);
    m.hdisplay = static_cast<uint16_t>(t.w), m.hsync_start = static_cast<uint16_t>(t.w + (t.htim & 0x3ff) + 1);
    m.hsync_end = static_cast<uint16_t>(m.hsync_start + (t.htim >> 10 & 0x3ff) + 1), m.htotal = static_cast<uint16_t>(m.hsync_end + (t.htim >> 20 & 0x3ff) + 1);
    m.vdisplay = static_cast<uint16_t>(t.h), m.vsync_start = static_cast<uint16_t>(t.h + (t.vtim & 0xff) + 1);
    m.vsync_end = static_cast<uint16_t>(m.vsync_start + (t.vtim >> 8 & 0xff) + 1), m.vtotal = static_cast<uint16_t>(m.vsync_end + (t.vtim >> 16 & 0xff) + 1);
    m.flags = (t.output & 1u << 18 ? modes::kModePHSync : modes::kModeNHSync) | (t.output & 1u << 19 ? modes::kModePVSync : modes::kModeNVSync);
    return m.htotal && m.vtotal;
}

// HP's blocks, the flash records and generated timings, the EDID's sizes among them
void timings_init(VisfxDev* d) {
    d->timings.clear();
    d->cfg_outputs = r32(d->regs, kOutputCtrl) & (kCfgFpEn | kCfgDualMon);
    flash_timings(d);
    for (const Timing& t : kSetmon) timing_add(d, t);
    static constexpr uint16_t kSizes[][2] = {{640, 480}, {800, 600}, {1280, 720}};
    static constexpr uint8_t kRates[] = {60, 72, 75, 85};
    for (const auto& s : kSizes)
        for (const uint8_t r : kRates) gen_add(d, s[0], s[1], r);
    for (const Dmt& m : kDmt) {
        Timing t;
        t.w = m.w, t.h = m.h, t.source = TimingSource::kGenerated;
        pll_words(m.m, m.n, t.pll0, t.pll1);
        t.htim = static_cast<uint32_t>(m.hbp - 1) << 20 | static_cast<uint32_t>(m.hsw - 1) << 10 | (m.hfp - 1u);
        t.vtim = static_cast<uint32_t>(m.vbp - 1) << 16 | static_cast<uint32_t>(m.vsw - 1) << 8 | (m.vfp - 1u);
        t.r58 = etg(m.clock, m.hfp, m.hsw, m.hbp);
        timing_add(d, t);
    }
    gpu::Vec<uint8_t> raw;
    d->have_edid = ddc_read_edid(d, raw) && modes::edid_parse(raw.data(), raw.size(), d->edid);
    if (d->have_edid) {
        d->base.edid_data = d->edid.raw.data(), d->base.edid_len = d->edid.raw.size();
        for (const modes::ModeTiming& m : d->edid.modes) gen_add(d, m.hdisplay, m.vdisplay, modes::mode_refresh(m) ? modes::mode_refresh(m) : 60);
    }
}

// The best timing for w x h: one the monitor takes, highest refresh up to 90 Hz; -1: none
static int timing_find(VisfxDev* d, uint32_t w, uint32_t h) {
    int best = -1;
    uint32_t best_hz = 0;
    for (uint32_t i = 0; i < d->timings.size(); ++i) {
        const Timing& t = d->timings[i];
        modes::ModeTiming m;
        if (t.w != w || t.h != h || !timing_mode(t, m)) continue;
        const uint32_t hz = modes::mode_refresh(m);
        if (hz > kMaxRefresh || (d->have_edid && d->edid.has_range && !modes::mode_in_range(d->edid, m))) continue;
        if (best < 0 || hz > best_hz) best = static_cast<int>(i), best_hz = hz;
    }
    return best;
}

// ROM helper 0x1bc8: p0, p1, p0 | strobe with pauses until the lock bit
bool pll_program(VisfxDev* d, uint32_t p0, uint32_t p1) {
    for (uint32_t i = 0; i < kPllTries; ++i) {
        w32(d->regs, kPixelPll, p0), sleep_ms(d, kPllDelayMs);
        w32(d->regs, kPixelPll, p1), sleep_ms(d, kPllDelayMs);
        w32(d->regs, kPixelPll, p0 | kPllStrobe), sleep_ms(d, kPllDelayMs);
        if (r32(d->regs, kPixelPll) & kPllLock) return true;
    }
    return false;
}

// sti_util op 2 with the timing generator latched: PLL, timings, size, ETG, 0x800048, outputs
static bool mode_program(VisfxDev* d, uint32_t idx) {
    const Timing& t = d->timings[idx];
    if (!drain(d)) return false;
    const uint32_t ctl = r32(d->regs, kVideoState);
    if (!(ctl & kVideoLatch) && !sti_reg_write(d, kVideoState, ctl | kVideoLatch)) return false;
    bool ok = pll_program(d, t.pll0, t.pll1);
    if (!ok && d->cur_timing >= 0) pll_program(d, d->timings[d->cur_timing].pll0, d->timings[d->cur_timing].pll1);
    if (ok) {
        w32(d->regs, kTimingH, t.htim), w32(d->regs, kTimingV, t.vtim), w32(d->regs, kTimingSize, (t.h - 1) << 16 | (t.w - 1));
        w32(d->regs, kTiming58, t.r58), w32(d->regs, kTiming48, t.r48), w32(d->regs, kOutputCtrl, t.output | d->cfg_outputs);
    }
    w32(d->regs, kVideoState, ctl);
    if (!ok) {
        if (d->ring) usr::KlogLine(*d->ring).s("[visfx] pixel PLL not locked for ").u(t.w).s("x").u(t.h);
        return false;
    }
    d->cur_timing = static_cast<int>(idx);
    return true;
}

// Attribute entry 0 shows image buffer A or B
void show(VisfxDev* d, uint32_t slot) {
    if (!drain(d) || !reserve(d, 1)) return;
    w32(d->regs, kAttrDbuf, slot);
    if (slot != d->shown) ++d->flips;
    d->shown = slot;
}

bool visfx_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    VisfxDev* d = dev_of(self);
    if (depth != 32 || d->dead) return false;
    const int idx = timing_find(d, width, height);
    if (idx < 0 || width > d->max_w || height > d->max_h) return false;
    if (idx != d->cur_timing && !mode_program(d, static_cast<uint32_t>(idx))) return false;
    // the screen's pixels stay on the host; its card copy is image buffer A again
    for (uint32_t i = 0; i < d->mirrors.size(); ++i)
        if (d->mirrors[i].slot != kNoSlot && (d->mirrors[i].w != width || d->mirrors[i].h != height)) slot_take(d, nullptr, d->mirrors[i].slot);
    d->width = width, d->height = height;
    self->width = width, self->height = height, self->pitch = width * 4, self->fb_bytes = size_t{self->pitch} * height;
    self->set_depth(32);
    if (!reserve(d, 2)) return false;
    w64(d->regs, kClipMin, 0, xy(width, height));
    Mirror* m = mirror_get(d, 0, self->pitch, width, height);
    if (!m || !slot_take(d, m, 0)) return false;
    show(d, 0);
    return mirror_prepare(d, *mirror_find(d, 0, self->pitch), 0, height) && drain(d);
}

// Linear rows of the screen's pitch: shown from image buffer A or B, whichever the surface holds or is free
bool visfx_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    (void)vsync; // the attribute entry is taken at the next frame (inferred)
    VisfxDev* d = dev_of(self);
    if (d->dead) return false;
    Mirror* m = mirror_get(d, vram_off, self->pitch, self->width, self->height);
    if (!m) return false;
    uint32_t slot = m->slot != kNoSlot ? static_cast<uint32_t>(m->slot) : 1 - d->shown;
    if (m->slot == kNoSlot && !slot_take(d, m, slot)) return false;
    m = mirror_find(d, vram_off, self->pitch);
    ++d->epoch; // a flip shows what the CPU wrote: every band is hashed again
    if (!m || !mirror_prepare(d, *m, 0, m->h)) return false;
    show(d, slot);
    return true;
}

namespace {

void get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    VisfxDev* d = dev_of(self);
    for (uint32_t i = 0; i < d->timings.size(); ++i) {
        const Timing& t = d->timings[i];
        modes::ModeTiming m;
        if (t.w > d->max_w || t.h > d->max_h || !timing_mode(t, m) || timing_find(d, t.w, t.h) != static_cast<int>(i)) continue;
        abi::DrmModeInfo o{};
        o.width = t.w, o.height = t.h, o.refresh_hz = modes::mode_refresh(m), o.clock_khz = m.clock;
        o.hsync_start = m.hsync_start, o.hsync_end = m.hsync_end, o.htotal = m.htotal;
        o.vsync_start = m.vsync_start, o.vsync_end = m.vsync_end, o.vtotal = m.vtotal;
        o.flags = static_cast<int>(i) == d->cur_timing ? abi::kDrmModeFlagPreferred : 0;
        (void)out.push(o);
    }
}

// legoDisplayCursor: mask = alpha >= 0x80, source = nearer the brightest than the darkest opaque colour
uint32_t luma(uint32_t px) { return ((px >> 16 & 0xff) * 77 + (px >> 8 & 0xff) * 150 + (px & 0xff) * 29) >> 8; }

bool cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    VisfxDev* d = dev_of(self);
    if (!argb || d->dead || !drain(d)) return false;
    uint32_t fg = 0x00ffffff, bg = 0, fl = 0, bl = 255;
    bool seen = false;
    for (uint32_t i = 0; i < 64 * 64; ++i) {
        const uint32_t px = argb[i], l = luma(px);
        if (px >> 24 < 0x80) continue;
        if (!seen || l > fl) fl = l, fg = px & 0xffffff;
        if (!seen || l < bl) bl = l, bg = px & 0xffffff;
        seen = true;
    }
    wr(d, kCursorPos, 0);
    for (uint32_t plane = 0; plane < 2; ++plane) {
        wr(d, kCursorAddr, plane ? 0x80 : 0x00);
        for (uint32_t y = 0; y < 64; ++y)
            for (uint32_t word = 0; word < 2; ++word) {
                uint32_t v = 0;
                for (uint32_t x = 0; x < 32; ++x) {
                    const uint32_t px = argb[y * 64 + word * 32 + x], l = luma(px);
                    bool on = px >> 24 >= 0x80;
                    if (plane) on = on && fl - l < l - bl + 1;
                    v |= static_cast<uint32_t>(on) << (31 - x);
                }
                wr(d, kCursorData, v);
            }
    }
    wr(d, kCursorBg, bg), wr(d, kCursorFg, fg);
    d->cur_hot_x = static_cast<int32_t>(hot_x), d->cur_hot_y = static_cast<int32_t>(hot_y);
    return !d->dead;
}

// legoMoveCursor: sign bits 28 / 12 and magnitudes
bool cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    VisfxDev* d = dev_of(self);
    if (d->dead || !drain(d)) return false;
    x -= d->cur_hot_x, y -= d->cur_hot_y;
    uint32_t v = visible ? kCursorEnable : 0;
    if (x < 0) v |= kCursorXNeg, x = -x;
    if (y < 0) v |= kCursorYNeg, y = -y;
    if (visible) v |= static_cast<uint32_t>(x < 0xfff ? x : 0xfff) << 16 | static_cast<uint32_t>(y < 0xfff ? y : 0xfff);
    wr(d, kCursorPos, v);
    d->cursor_on = visible;
    return !d->dead;
}

// Before a CPU read or software drawing of a screen-sized surface: its card rows to the host
bool sync_front(FbDev* self, uint32_t vram_off, uint32_t, uint32_t y, uint32_t, uint32_t h) {
    VisfxDev* d = dev_of(self);
    for (Mirror& m : d->mirrors)
        if (m.off == vram_off) {
            mirror_sync_rows(d, m, y, y + h);
            break;
        }
    return !d->dead;
}

bool sync_read(FbDev* self, uint64_t vram_off, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (vram_off > 0xffffffffu) return false;
    VisfxDev* d = dev_of(self);
    sync_all(d);
    return sync_front(self, static_cast<uint32_t>(vram_off), x, y, w, h);
}

bool visfx_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    VisfxDev* d = dev_of(self);
    if (len == 3 && !__builtin_memcmp(key, "dma", 3)) {
        dma_init(d);
        return dma_enable(d, value != 0);
    }
    return false;
}

} // namespace

// The boot timing, the X server's buffer layout, the screen in image buffer A
bool display_init(VisfxDev* d) {
    FbDev& b = d->base;
    b.hw_get_modes = get_modes, b.hw_cursor_set = cursor_set, b.hw_cursor_move = cursor_move;
    b.hw_sync_front = sync_front, b.hw_sync_read = sync_read, b.hw_set = visfx_set;
    // the size the firmware set, if a timing has it
    const uint32_t sz = r32(d->regs, kTimingSize), bw = (sz & 0xffff) + 1, bh = (sz >> 16) + 1;
    int boot = timing_find(d, bw, bh);
    uint32_t w = bw, h = bh;
    if (boot < 0) {
        modes::ModeTiming pref;
        w = 1024, h = 768;
        if (d->have_edid && modes::mode_preferred(d->edid, 202500, pref) && timing_find(d, pref.hdisplay, pref.vdisplay) >= 0)
            w = pref.hdisplay, h = pref.vdisplay;
        if (timing_find(d, w, h) < 0) w = d->timings[0].w, h = d->timings[0].h;
    } else {
        d->cur_timing = boot; // kept as the firmware programmed it
    }
    d->width = w, d->height = h;
    if (!hw_init(d)) return false;
    if (!visfx_hw_set_mode(&b, w, h, 32)) return false;
    if (d->ring) usr::KlogLine(*d->ring).s("[visfx] ").u(w).s("x").u(h).s(boot >= 0 ? " (firmware timing)" : "").s(d->have_edid ? ", EDID" : "");
    return true;
}

} // namespace fb::visfx
