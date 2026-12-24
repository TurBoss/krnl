// SGI O2 GBE display: timing and PLL, power sequencing, tile list frames, colour maps, DDC, modes, cursor
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Timing, PLL search and the off/on sequences follow the documented behaviour of Linux gbefb.c
// (compute_gbe_timing 455-529, gbe_set_timing_info 531-638, gbe_turn_off 199-307, gbe_turn_on 309-369,
// gbefb_setup_flatpanel 411-445) as o2-crm crime-drm crime_kms.c restates it; the cursor is crime_cursor.c.

#include "drivers/sgi-crime/crime.h"

#include "common/klog.h"
#include "drivers/common/edid.h"

namespace fb::crime {

namespace {

constexpr uint32_t kCrsSize = 32, kCrsColors = 3;

template <typename F> bool poll(CrimeDev* d, F done, uint32_t tries, uint32_t us) {
    for (uint32_t i = 0; i < tries; ++i) {
        if (done()) return true;
        delay_us(d, us);
    }
    return false;
}

void note(CrimeDev* d, const char* what) {
    if (d->ring) usr::KlogLine(*d->ring).s("[crime] GBE: ").s(what);
}

uint64_t list_addr(const CrimeDev* d, uint32_t slot) { return d->tile_dev[d->list_off >> kTileShift] + uint64_t{slot} * kGbeListAlign; }
volatile uint16_t* list_cpu(const CrimeDev* d, uint32_t slot) {
    return reinterpret_cast<volatile uint16_t*>(pool(d, d->list_off + uint64_t{slot} * kGbeListAlign));
}

// A list slot the GBE does not scan: the frame it shows and the one it may still latch keep theirs
uint32_t list_take(CrimeDev* d) {
    uint32_t s = d->list_next;
    if (s == d->frame.list_slot) s = (s + 1) % kListSlots;
    d->list_next = (s + 1) % kListSlots;
    return s;
}

void set_wid(CrimeDev* d, uint32_t w) {
    for (uint32_t i = 0; i < 32; ++i) gbe_w32(d, kGbeModeRegs + 4 * i, w);
}

// gbefb gbefb_setup_flatpanel: data enable and drive signals of the 1600SW panel
void setup_flatpanel(CrimeDev* d, const Timing& t) {
    gbe_w32(d, kGbeVtFlags, (t.flags & modes::kModePHSync ? 0 : kVtFlagsHdrvInvert) | (t.flags & modes::kModePVSync ? 0 : kVtFlagsVdrvInvert));
    gbe_w32(d, kGbeFpDe, on_off(0, t.width));
    gbe_w32(d, kGbeFpHdrv, on_off(0, t.width));
    gbe_w32(d, kGbeFpVdrv, on_off(1, t.height + 1));
}

// The colour map drains its FIFO during blanking (gbefb gbe_loadcmap)
bool load_cmap(CrimeDev* d, uint32_t depth) {
    for (uint32_t i = 0; i < 256; ++i) {
        if (!poll(d, [&] { return gbe_r32(d, kGbeCmFifo) < 63; }, 1000, 10)) {
            note(d, "colour map FIFO timeout");
            return false;
        }
        gbe_w32(d, kGbeCmap + 4 * i, dac_ramp(depth, i) << 8);
    }
    return true;
}

void load_gamma(CrimeDev* d) {
    for (uint32_t i = 0; i < 256; ++i) gbe_w32(d, kGbeGmap + 4 * i, i << 24 | i << 16 | i << 8);
}

// --- DDC: IRIX crime_i2c line words on GBE + 8 ---
void ddc_set(void* ctx, bool sda, bool scl) {
    const CrimeDev* d = static_cast<const CrimeDev*>(ctx);
    gbe_w32(d, d->flat_panel ? kGbeI2cFp : kGbeI2c, (sda ? 0u : kI2cSdaLow) | (scl ? 0u : kI2cSclLow));
}
bool ddc_sda(void* ctx) {
    const CrimeDev* d = static_cast<const CrimeDev*>(ctx);
    return !(gbe_r32(d, d->flat_panel ? kGbeI2cFp : kGbeI2c) & kI2cSdaLow);
}
bool ddc_scl(void* ctx) {
    const CrimeDev* d = static_cast<const CrimeDev*>(ctx);
    return !(gbe_r32(d, d->flat_panel ? kGbeI2cFp : kGbeI2c) & kI2cSclLow);
}
const i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

void read_edid(CrimeDev* d) {
    d->edid_info = modes::EdidInfo{};
    d->base.edid_data = nullptr, d->base.edid_len = 0;
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &kDdcOps, d, "crime DDC");
    if (edid_read_all(ddc.ad, d->edid) && modes::edid_parse(d->edid.data(), d->edid.size(), d->edid_info) && d->edid_info.valid) {
        d->base.edid_data = d->edid.data(), d->base.edid_len = d->edid.size();
        if (d->ring) usr::KlogLine(*d->ring).s("[crime] EDID with ").u(static_cast<uint32_t>(d->edid_info.modes.size())).s(" timings");
    }
    ddc_set(d, true, true);
}

const modes::EdidInfo* edid(const CrimeDev* d) { return d->edid_info.valid ? &d->edid_info : nullptr; }

void push_mode(gpu::Vec<abi::DrmModeInfo>& out, const modes::ModeTiming& t, uint16_t flags) {
    for (const abi::DrmModeInfo& m : out)
        if (m.width == t.hdisplay && m.height == t.vdisplay && m.refresh_hz == modes::mode_refresh(t)) return;
    abi::DrmModeInfo m{};
    m.width = t.hdisplay, m.height = t.vdisplay, m.refresh_hz = modes::mode_refresh(t), m.clock_khz = t.clock;
    m.hsync_start = t.hsync_start, m.hsync_end = t.hsync_end, m.htotal = t.htotal;
    m.vsync_start = t.vsync_start, m.vsync_end = t.vsync_end, m.vtotal = t.vtotal;
    m.flags = static_cast<uint16_t>(flags | (t.flags & modes::kModeNHSync ? abi::kDrmModeFlagNHSync : abi::kDrmModeFlagPHSync) |
                                    (t.flags & modes::kModeNVSync ? abi::kDrmModeFlagNVSync : abi::kDrmModeFlagPVSync));
    (void)out.push(m);
}

// Bytes of the screen at offset 0: whole 512-byte lines of the linear trick
bool screen_fits(const CrimeDev* d, uint32_t w, uint32_t h, uint32_t bpp) {
    const uint64_t bytes = uint64_t{w} * h * (bpp / 8);
    return bytes % kTileW == 0 && bytes / kTileW <= 0xffffu && bytes <= d->base.vram_bytes;
}

void hw_get_modes_hook(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    CrimeDev* d = dev_of(self);
    if (d->flat_panel) {
        push_mode(out, flat_panel_mode(), abi::kDrmModeFlagPreferred | (d->on ? abi::kDrmModeFlagCurrent : 0));
        return;
    }
    if (const modes::EdidInfo* e = edid(d))
        for (const modes::ModeTiming& m : e->modes)
            if (usable(d, m)) push_mode(out, m, m.preferred ? abi::kDrmModeFlagPreferred : 0);
    static constexpr uint16_t kSizes[][2] = {{1920, 1200}, {1920, 1080}, {1600, 1200}, {1680, 1050}, {1280, 1024},
                                             {1280, 960}, {1280, 720}, {1152, 864}, {1024, 768}, {800, 600}, {640, 480}};
    static constexpr uint8_t kHz[] = {60, 72, 75, 85};
    for (const auto& z : kSizes)
        for (uint8_t hz : kHz) {
            modes::ModeTiming m;
            if (!modes::mode_dmt(z[0], z[1], hz, false, m) || (edid(d) && !modes::mode_in_range(*edid(d), m)) || !usable(d, m)) continue;
            push_mode(out, m, !edid(d) && z[0] == 1024 && z[1] == 768 && hz == 60 ? abi::kDrmModeFlagPreferred : 0);
        }
    for (abi::DrmModeInfo& m : out)
        if (d->on && m.width == d->mode.hdisplay && m.height == d->mode.vdisplay && m.clock_khz == d->mode.clock) m.flags |= abi::kDrmModeFlagCurrent;
}

bool set_mode(CrimeDev* d, const modes::ModeTiming& m, uint32_t depth) {
    Timing t;
    Frame f;
    const uint32_t bpp = depth_bpp(depth);
    if (!timing_of(d, m, t) || !screen_fits(d, m.hdisplay, m.vdisplay, bpp) || !linear_frame(d, 0, m.hdisplay, m.vdisplay, bpp, f)) return false;
    hw_wait_idle_hook(&d->base);
    // gbefb_set_par order: off, timing, WIDs, frame, on, colour maps
    gbe_turn_off(d);
    d->on = false;
    gbe_set_timing(d, t);
    set_wid(d, f.wid);
    gbe_w32(d, kGbeVtIntr01, 0xffffffffu);
    gbe_w32(d, kGbeVtIntr23, 0xffffffffu);
    d->frm_control = static_cast<uint32_t>(list_addr(d, f.list_slot)) & kFrmTilePtrMask;
    gbe_w32(d, kGbeFrmControl, d->frm_control);
    gbe_w32(d, kGbeFrmSizeTile, f.size_tile);
    gbe_w32(d, kGbeFrmSizePixel, f.size_pixel);
    gbe_w32(d, kGbeDidControl, 0);
    gbe_w32(d, kGbeOvrWidthTile, 0);
    gbe_w32(d, kGbeCrsCtl, 0);
    d->crs_loaded = d->crs_on = false;
    d->frm_control |= kFrmDmaEnable;
    gbe_turn_on(d);
    d->frame = f, d->timing = t, d->mode = m, d->on = true;
    d->shown_off = 0, d->shown_tiled = false;
    delay_us(d, 10);
    load_gamma(d);
    (void)load_cmap(d, depth);
    FbDev& b = d->base;
    b.width = m.hdisplay, b.height = m.vdisplay, b.pitch = m.hdisplay * (bpp / 8);
    (void)b.set_depth(depth);
    if (depth == 32) (void)b.set_format(abi::Fmt2d::kXbgr8888);
    b.fb_bytes = size_t{b.pitch} * b.height;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[crime] mode ").u(m.hdisplay).s("x").u(m.vdisplay).s("x").u(depth).s(", pixel clock ").u(t.clock_khz)
            .s(" kHz (m ").u(t.pll_m).s(" n ").u(t.pll_n).s(" p ").u(t.pll_p).s(")");
    return true;
}

bool hw_set_mode_hook(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    CrimeDev* d = dev_of(self);
    if ((depth != 8 && depth != 32) || self->hw_lost) return false;
    modes::ModeTiming m;
    if (d->flat_panel) m = flat_panel_mode();
    else if (!modes::mode_pick(edid(d), width, height, kMaxClockKhz, m)) return false;
    if (m.hdisplay != width || m.vdisplay != height || !usable(d, m)) return false;
    return set_mode(d, m, depth);
}

// Linear rows of the screen's pitch at a 64 KiB boundary
bool hw_set_scanout_hook(FbDev* self, uint32_t vram_off, bool vsync) {
    CrimeDev* d = dev_of(self);
    Frame f;
    if (!d->on || !linear_frame(d, vram_off, self->width, self->height, self->bpp, f)) return false;
    if (!frame_show(d, f, vsync)) return false;
    d->shown_off = vram_off, d->shown_tiled = false;
    return true;
}

// --- Cursor ---

uint32_t rgb_dist(uint32_t a, uint32_t b) {
    const int32_t dr = static_cast<int32_t>(a >> 16 & 0xff) - static_cast<int32_t>(b >> 16 & 0xff);
    const int32_t dg = static_cast<int32_t>(a >> 8 & 0xff) - static_cast<int32_t>(b >> 8 & 0xff);
    const int32_t db = static_cast<int32_t>(a & 0xff) - static_cast<int32_t>(b & 0xff);
    return static_cast<uint32_t>(dr * dr + dg * dg + db * db);
}

void cursor_load(CrimeDev* d, int32_t x, int32_t y) {
    if (!d->crs_loaded) {
        for (uint32_t i = 0; i < kCrsColors; ++i) gbe_w32(d, kGbeCrsCmap + 4 * i, d->crs_cmap[i]);
        for (uint32_t i = 0; i < 64; ++i) gbe_w32(d, kGbeCrsGlyph + 4 * i, d->crs_glyph[i]);
        d->crs_loaded = true;
    }
    gbe_w32(d, kGbeCrsPos, (static_cast<uint32_t>(y) & 0xfffu) << 16 | (static_cast<uint32_t>(x) & 0xfffu));
    gbe_w32(d, kGbeCrsCtl, kCrsCtlOn);
    d->crs_on = true;
}

// Pixels of alpha 0x80 or more are opaque; their three most frequent colours make the colour map, every opaque pixel
// takes the nearest (crime_cursor_convert); images beyond 32 x 32 stay with the software cursor
bool hw_cursor_set_hook(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    CrimeDev* d = dev_of(self);
    struct Count {
        uint32_t rgb, n;
    };
    gpu::Vec<Count> counts;
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x) {
            const uint32_t p = argb[y * 64 + x];
            if (p >> 24 < 0x80) continue;
            if (x >= kCrsSize || y >= kCrsSize) return false;
            const uint32_t c = p & 0xffffff;
            size_t i = 0;
            while (i < counts.size() && counts[i].rgb != c) ++i;
            if (i == counts.size() && !counts.push({c, 0})) return false;
            ++counts[i].n;
        }
    uint32_t cmap[kCrsColors] = {}, ncol = 0;
    for (uint32_t k = 0; k < kCrsColors && k < counts.size(); ++k) {
        size_t best = k;
        for (size_t i = k + 1; i < counts.size(); ++i)
            if (counts[i].n > counts[best].n) best = i;
        const Count t = counts[k];
        counts[k] = counts[best], counts[best] = t;
        cmap[ncol++] = counts[k].rgb;
    }
    uint32_t glyph[64] = {};
    for (uint32_t i = 0; i < kCrsSize * kCrsSize; ++i) {
        const uint32_t p = argb[(i / kCrsSize) * 64 + i % kCrsSize];
        if (p >> 24 < 0x80) continue;
        uint32_t code = 0, dmin = ~0u;
        for (uint32_t k = 0; k < ncol; ++k) {
            const uint32_t dist = rgb_dist(p & 0xffffff, cmap[k]);
            if (dist < dmin) dmin = dist, code = k + 1;
        }
        glyph[i / 16] |= code << (30 - 2 * (i % 16));
    }
    for (uint32_t k = 0; k < kCrsColors; ++k) d->crs_cmap[k] = cmap[k] << 8;
    __builtin_memcpy(d->crs_glyph, glyph, sizeof(glyph));
    d->crs_hot_x = static_cast<int32_t>(hot_x), d->crs_hot_y = static_cast<int32_t>(hot_y);
    d->crs_loaded = false;
    return true;
}

bool hw_cursor_move_hook(FbDev* self, int32_t x, int32_t y, bool visible) {
    CrimeDev* d = dev_of(self);
    if (!d->on) return false;
    if (!visible) {
        if (d->crs_on) gbe_w32(d, kGbeCrsCtl, 0);
        d->crs_on = false;
        return true;
    }
    x -= d->crs_hot_x, y -= d->crs_hot_y;
    if (!d->crs_loaded || !d->crs_on) cursor_load(d, x, y);
    else gbe_w32(d, kGbeCrsPos, (static_cast<uint32_t>(y) & 0xfffu) << 16 | (static_cast<uint32_t>(x) & 0xfffu));
    return true;
}

} // namespace

// SGI 1600SW (gbefb default_mode_LCD: pixclock 9353 ps, margins 20/30/37/3, syncs 20/3, low active)
modes::ModeTiming flat_panel_mode() {
    modes::ModeTiming m;
    m.clock = 106918;
    m.hdisplay = 1600, m.hsync_start = 1630, m.hsync_end = 1650, m.htotal = 1670;
    m.vdisplay = 1024, m.vsync_start = 1027, m.vsync_end = 1030, m.vtotal = 1067;
    m.flags = modes::kModeNHSync | modes::kModeNVSync;
    m.preferred = true;
    return m;
}

// gbefb compute_gbe_timing: fvco = m * crystal / n, fout = fvco >> p; the period in ps of the best factors, or -1
int32_t gbe_pll(uint32_t revision, int32_t pixclock, Timing& t) {
    const int32_t rate = revision < 2 ? 20 : 27, fvco_min = 80, fvco_max = 220;
    int32_t best = 0x7fffffff, bm = 0, bn = 0, bp = 0;
    for (int32_t p = 0; p < 4; ++p)
        for (int32_t m = 1; m < 256; ++m)
            for (int32_t n = 1; n < 64; ++n) {
                const int32_t pc = (1000000 / rate) * (n << p) / m;
                const int32_t err = pc > pixclock ? pc - pixclock : pixclock - pc;
                if (err < best && m / n > fvco_min / rate && m / n < fvco_max / rate) best = err, bm = m, bn = n, bp = p;
            }
    if (!bm || !bn) return -1;
    t.pll_m = static_cast<uint32_t>(bm), t.pll_n = static_cast<uint32_t>(bn), t.pll_p = static_cast<uint32_t>(bp);
    return (1000000 / rate) * (bn << bp) / bm;
}

bool timing_of(const CrimeDev* d, const modes::ModeTiming& m, Timing& t) {
    if (!m.clock || (m.flags & modes::kModeInterlace)) return false;
    t = Timing{};
    t.width = m.hdisplay, t.height = m.vdisplay, t.htotal = m.htotal, t.vtotal = m.vtotal;
    t.hblank_start = m.hdisplay, t.hblank_end = m.htotal, t.hsync_start = m.hsync_start + 1u, t.hsync_end = m.hsync_end + 1u;
    t.vblank_start = m.vdisplay, t.vblank_end = m.vtotal, t.vsync_start = m.vsync_start + 1u, t.vsync_end = m.vsync_end + 1u;
    t.flags = m.flags;
    const int32_t want = static_cast<int32_t>((1000000000u + m.clock / 2) / m.clock);
    const int32_t pc = gbe_pll(d->revision, want, t);
    if (pc <= 0) return false;
    t.clock_khz = (1000000000u + static_cast<uint32_t>(pc) / 2) / static_cast<uint32_t>(pc);
    return true;
}

// crime_crtc_mode_valid: 12-bit timing fields, sync edges one beyond the mode, the PLL within 1 %
bool usable(const CrimeDev* d, const modes::ModeTiming& m) {
    if (m.hdisplay > kGbeMaxDim || m.vdisplay > kGbeMaxDim || m.htotal > 4094 || m.vtotal > 4094 || m.clock > kMaxClockKhz) return false;
    Timing t;
    if (!timing_of(d, m, t)) return false;
    const int64_t want = (1000000000ll + m.clock / 2) / m.clock, pc = (1000000000ll + t.clock_khz / 2) / t.clock_khz;
    if ((pc > want ? pc - want : want - pc) * 100 > want) return false;
    return screen_fits(d, m.hdisplay, m.vdisplay, 8) || screen_fits(d, m.hdisplay, m.vdisplay, 32);
}

void gbe_turn_off(CrimeDev* d) {
    if (gbe_r32(d, kGbeVtXy) & kVtXyFreeze) return;
    gbe_w32(d, kGbeOvrControl, gbe_r32(d, kGbeOvrControl) & ~1u);
    sleep_us(d, 1000);
    gbe_w32(d, kGbeFrmControl, gbe_r32(d, kGbeFrmControl) & ~1u);
    sleep_us(d, 1000);
    gbe_w32(d, kGbeDidControl, gbe_r32(d, kGbeDidControl) & ~1u);
    sleep_us(d, 1000);
    // pixel DMA is off for sure only after two vertical retraces
    if (!poll(d, [&] { return !(gbe_r32(d, kGbeFrmInhwctrl) & 1) && !(gbe_r32(d, kGbeOvrInhwctrl) & 1) && !(gbe_r32(d, kGbeDidInhwctrl) & 1); }, 10000, 10))
        note(d, "turn off DMA timed out");
    const uint32_t vpixen_off = gbe_r32(d, kGbeVtVpixen) & 0xfffu;
    if (!poll(d, [&] { return vt_y(gbe_r32(d, kGbeVtXy)) < vpixen_off; }, 100000, 1)) note(d, "wait for vpixen_off timed out");
    if (!poll(d, [&] { return vt_y(gbe_r32(d, kGbeVtXy)) > vpixen_off; }, 10000, 1)) note(d, "wait for vpixen_off timed out");
    gbe_w32(d, kGbeVtXy, kVtXyFreeze);
    sleep_us(d, 10000);
    if (!poll(d, [&] { return (gbe_r32(d, kGbeVtXy) & kVtXyFreeze) != 0; }, 10000, 10)) note(d, "turn off pixel clock timed out");
    gbe_w32(d, kGbeDotClock, gbe_r32(d, kGbeDotClock) & ~kDotClkRun);
    sleep_us(d, 10000);
    if (!poll(d, [&] { return !(gbe_r32(d, kGbeDotClock) & kDotClkRun); }, 10000, 10)) note(d, "turn off dot clock timed out");
    const uint32_t st = gbe_r32(d, kGbeFrmSizeTile);
    gbe_w32(d, kGbeFrmSizeTile, st | kFrmFifoReset);
    gbe_w32(d, kGbeFrmSizeTile, st & ~kFrmFifoReset);
}

void gbe_turn_on(CrimeDev* d) {
    if (d->revision < 2 && !(gbe_r32(d, kGbeVtXy) & kVtXyFreeze)) return;
    gbe_w32(d, kGbeDotClock, gbe_r32(d, kGbeDotClock) | kDotClkRun);
    sleep_us(d, 10000);
    if (!poll(d, [&] { return (gbe_r32(d, kGbeDotClock) & kDotClkRun) != 0; }, 10000, 10)) note(d, "turn on dot clock timed out");
    gbe_w32(d, kGbeVtXy, 0);
    sleep_us(d, 10000);
    if (!poll(d, [&] { return !(gbe_r32(d, kGbeVtXy) & kVtXyFreeze); }, 10000, 10)) note(d, "turn on pixel clock timed out");
    gbe_w32(d, kGbeFrmControl, d->frm_control | kFrmDmaEnable);
    sleep_us(d, 1000);
    if (!poll(d, [&] { return (gbe_r32(d, kGbeFrmInhwctrl) & 1) != 0; }, 10000, 10)) note(d, "turn on DMA timed out");
}

void gbe_set_timing(CrimeDev* d, const Timing& t) {
    gbe_w32(d, kGbeDotClock, dotclk(t.pll_m - 1, t.pll_n - 1, t.pll_p));
    sleep_us(d, 10000);
    gbe_w32(d, kGbeVtXyMax, (t.vtotal & 0xfffu) << 12 | (t.htotal & 0xfffu));
    gbe_w32(d, kGbeVtVsync, on_off(t.vsync_start, t.vsync_end));
    gbe_w32(d, kGbeVtHsync, on_off(t.hsync_start, t.hsync_end));
    gbe_w32(d, kGbeVtVblank, on_off(t.vblank_start, t.vblank_end));
    gbe_w32(d, kGbeVtHblank, on_off(t.hblank_start - 5, t.hblank_end - 3));
    gbe_w32(d, kGbeVtVcmap, on_off(t.vblank_start, t.vblank_end));
    gbe_w32(d, kGbeVtHcmap, on_off(t.hblank_start, t.hblank_end));
    int32_t temp = static_cast<int32_t>(t.vblank_start) - static_cast<int32_t>(t.vblank_end) - 1;
    if (temp > 0) temp = -temp;
    if (d->flat_panel) setup_flatpanel(d, t);
    const uint32_t ty = static_cast<uint32_t>(temp);
    gbe_w32(d, kGbeDidStartXy, on_off(ty, t.hblank_end >= 20 ? t.hblank_end - 20 : t.htotal - (20 - t.hblank_end)));
    gbe_w32(d, kGbeCrsStartXy, on_off(ty + 1, t.hblank_end >= kCrsMagic ? t.hblank_end - kCrsMagic : t.htotal - (kCrsMagic - t.hblank_end)));
    gbe_w32(d, kGbeVcStartXy, on_off(ty, t.hblank_end - 4));
    int32_t on = static_cast<int32_t>(t.hblank_end) - static_cast<int32_t>(kPixenMagicOn);
    if (on < 0) on += static_cast<int32_t>(t.htotal);
    gbe_w32(d, kGbeVtHpixen, on_off(static_cast<uint32_t>(on), (static_cast<uint32_t>(on) + t.width - kPixenMagicOff) % t.htotal));
    gbe_w32(d, kGbeVtVpixen, on_off(t.vblank_end, t.vblank_start));
    // no sync on green
    gbe_w32(d, kGbeVtFlags, kVtFlagsSyncLow);
}

// gbefb's linear trick: one tile wide frame of w * h * cpp / 512 lines over the tiles from off on
bool linear_frame(CrimeDev* d, uint64_t off, uint32_t width, uint32_t height, uint32_t bpp, Frame& f) {
    const uint64_t bytes = uint64_t{width} * height * (bpp / 8);
    const uint32_t tiles = static_cast<uint32_t>((bytes + kTileBytes - 1) >> kTileShift);
    if ((off & (kTileBytes - 1)) || !bytes || bytes % kTileW || bytes / kTileW > 0xffffu || off + uint64_t{tiles} * kTileBytes > d->base.vram_bytes ||
        tiles * 2u > kGbeListAlign)
        return false;
    f = Frame{};
    f.list_slot = list_take(d);
    volatile uint16_t* l = list_cpu(d, f.list_slot);
    for (uint32_t i = 0; i < tiles; ++i) l[i] = abi::cpu_to_be16(tile_id(d, off + uint64_t{i} * kTileBytes));
    const uint32_t depth = bpp == 8 ? kFrmDepth8 : bpp == 16 ? kFrmDepth16 : kFrmDepth32;
    f.size_tile = frm_size_tile(1, 0, depth), f.size_pixel = frm_size_pixel(static_cast<uint32_t>(bytes / kTileW));
    f.wid = wid(bpp == 8 ? kCmodeI8 : bpp == 16 ? kCmodeArgb5 : kCmodeRgb8);
    mb();
    return true;
}

// A tiled frame of cols tile columns from off (IRIX crmLoadGbelists): whole tiles and the rest in 32-byte units
bool tiled_frame(CrimeDev* d, uint64_t off, uint32_t cols, uint32_t width, uint32_t height, uint32_t bpp, Frame& f) {
    const uint32_t cpp = bpp / 8, ppt = kTileW / cpp, whole = width / ppt, rhs = (width % ppt) * cpp / 32;
    const uint32_t used = whole + (rhs ? 1u : 0u), rows = (height + kTileH - 1) / kTileH;
    if ((off & (kTileBytes - 1)) || (width * cpp) % 32 || !used || used > cols || used * rows * 2u > kGbeListAlign ||
        off + uint64_t{cols} * rows * kTileBytes > d->base.vram_bytes)
        return false;
    f = Frame{};
    f.list_slot = list_take(d);
    volatile uint16_t* l = list_cpu(d, f.list_slot);
    for (uint32_t r = 0; r < rows; ++r)
        for (uint32_t c = 0; c < used; ++c) l[r * used + c] = abi::cpu_to_be16(tile_id(d, off + (uint64_t{r} * cols + c) * kTileBytes));
    const uint32_t depth = bpp == 8 ? kFrmDepth8 : bpp == 16 ? kFrmDepth16 : kFrmDepth32;
    f.size_tile = frm_size_tile(whole, rhs, depth), f.size_pixel = frm_size_pixel(height);
    f.wid = wid(bpp == 8 ? kCmodeI8 : bpp == 16 ? kCmodeArgb5 : kCmodeRgb8);
    mb();
    return true;
}

// A flip is one frm_control write, latched at frame start; another geometry goes through the off/on sequence
bool frame_show(CrimeDev* d, const Frame& f, bool vsync) {
    const uint32_t control = (static_cast<uint32_t>(list_addr(d, f.list_slot)) & kFrmTilePtrMask) | kFrmDmaEnable;
    if (f.size_tile != d->frame.size_tile || f.size_pixel != d->frame.size_pixel) {
        gbe_turn_off(d);
        set_wid(d, f.wid);
        gbe_w32(d, kGbeFrmControl, control & ~kFrmDmaEnable);
        gbe_w32(d, kGbeFrmSizeTile, f.size_tile);
        gbe_w32(d, kGbeFrmSizePixel, f.size_pixel);
        d->frm_control = control;
        gbe_turn_on(d);
        d->frame = f;
        return true;
    }
    if (f.wid != d->frame.wid) set_wid(d, f.wid);
    gbe_w32(d, kGbeFrmControl, control);
    d->frm_control = control, d->frame = f;
    // frm_inhwctrl takes the frm_control value when the frame DMA picks it up
    if (vsync && !poll(d, [&] { return gbe_r32(d, kGbeFrmInhwctrl) == control; }, 100, 500)) note(d, "frame DMA did not take the new frame");
    return true;
}

bool display_init(CrimeDev* d) {
    FbDev& b = d->base;
    d->revision = gbe_r32(d, kGbeCtrlStat) & 15u;
    // nothing the driver does not own may stay scanned out
    gbe_turn_off(d);
    gbe_w32(d, kGbeCtrlStat, kGbeCtrlStatReset);
    if (!d->flat_panel) read_edid(d);
    b.depths = kDepth8 | kDepth32;
    b.scanout_align = kTileBytes;
    b.hw_cursor = true;
    b.hw_set_mode = hw_set_mode_hook, b.hw_get_modes = hw_get_modes_hook, b.hw_set_scanout = hw_set_scanout_hook;
    b.hw_cursor_set = hw_cursor_set_hook, b.hw_cursor_move = hw_cursor_move_hook;
    modes::ModeTiming m;
    bool ok = false;
    if (d->flat_panel) m = flat_panel_mode(), ok = usable(d, m);
    else if (edid(d) && modes::mode_preferred(*edid(d), kMaxClockKhz, m) && usable(d, m)) ok = true;
    if (!ok) ok = modes::mode_dmt(1024, 768, 60, false, m) && usable(d, m);
    return ok && set_mode(d, m, 32);
}

} // namespace fb::crime
