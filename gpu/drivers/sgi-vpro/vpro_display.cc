// SGI VPro (Odyssey) display: DBE I2C (DDC, pixel PLL), video timing loads, modes, blanking, cursor
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-vpro/vpro.h"

#include "common/klog.h"
#include "drivers/common/mode.h"

namespace fb::vpro {

namespace {

constexpr uint32_t kI2cPollUs = 20000; // odsy_i2c_xfer_done_loop: 400 polls of 50 us
modes::EdidInfo g_edid;

// The two DBE I2C controllers: port 0 the monitor DDC, port 1 the board bus (Linux odyssey_i2c.c)
struct I2c {
    VproDev* d;
    uint32_t port;
    uint32_t reg() const { return port ? kDbeI2c1 : kDbeI2c0; }
    void ctl(uint32_t w) {
        (void)dbe_write(d, reg(), w);
        d->i2c_shadow[port] = w;
    }
    uint32_t shadow() const { return d->i2c_shadow[port]; }
    uint32_t ctl_read() { return rd(d, dbe_rdhi(reg())); }
    uint32_t st_read() { return rd(d, dbe_rdhi(reg() + 1)); }
    bool wait(uint32_t mask, uint32_t val, uint32_t& st) {
        const uint64_t start = now_us(d);
        for (uint32_t i = 0;; ++i) {
            st = st_read();
            if ((st & mask) == val) return true;
            if (d->dead || (i > 64 && now_us(d) - start > kI2cPollUs) || (!d->ring && i > 400)) return false;
        }
    }
    bool start(uint8_t abyte) {
        uint32_t st;
        ctl(shadow() | 0x4000);
        ctl(shadow() & ~0x6000u);
        const uint32_t c = ctl_read();
        (void)st_read();
        ctl((c & 0xffffd700u) | 0x1300 | abyte);
        return wait(kI2cDone, kI2cDone, st) && wait(kI2cNack, 0, st) && wait(kI2cIdle, kI2cIdle, st);
    }
    bool send(uint8_t b, bool stop) {
        const uint32_t w = (shadow() & 0xffff9600u) | 0x1200 | b;
        uint32_t st;
        ctl(w);
        if (!wait(kI2cDone, kI2cDone, st) || !wait(kI2cNack, 0, st)) return false;
        if (!stop) return wait(kI2cIdle, kI2cIdle, st);
        ctl((w & ~0x200u) | 0x800);
        return wait(kI2cDone, kI2cDone, st);
    }
    bool recv_long(bool ack, bool stop, uint8_t& b) {
        uint32_t w = ctl_read() & ~(0x1000u | 0x100u), st;
        w = ack ? w & ~0x400u : w | 0x400;
        ctl(w);
        if (!wait(kI2cDone, kI2cDone, st) || !(st & kI2cIdle)) return false;
        b = static_cast<uint8_t>(st & kI2cByte);
        w = stop ? w | 0x800 : w & ~0x800u;
        if (!ack) w &= ~0x400u;
        ctl(w);
        return true;
    }
    bool recv_short(uint8_t& b) {
        uint32_t st;
        const bool ok = wait(kI2cDone, kI2cDone, st);
        b = static_cast<uint8_t>(st & kI2cByte);
        return ok;
    }
    void stop() {
        uint32_t st;
        ctl((shadow() | 0x2000) & ~(0x4000u | 0x800u | 0x200u | 0x100u));
        (void)wait(kI2cDone, kI2cDone, st);
    }
    void reset() {
        ctl(shadow() | 0x4000);
        (void)st_read();
        ctl(shadow() & ~0x6000u);
        stop();
    }
    // odsy_i2cProbe2b step 2: nine SCL pulses through bits 15 and 16, DBE 0x2700 restored without bits 10 and 11
    void ddc_recover() {
        const uint32_t c = dbe_read(d, kDbeControl);
        (void)dbe_write(d, kDbeControl, ((c | 0x800) & ~0x38000u) | 0x28180);
        ctl(0x8000);
        for (int i = 0; i < 9; ++i) ctl(0x18000), ctl(0x8000);
        ctl(0x18000);
        (void)dbe_write(d, kDbeControl, c & ~0xc00u);
    }
};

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

// IRIX fallback format 1280x1024_60 and its VOF frequency (Linux odsy_preset_hz)
uint32_t preset_hz(const modes::ModeTiming& m) {
    if (m.hdisplay == 1280 && m.vdisplay == 1024 && m.htotal == 1688 && m.vtotal == 1066 && m.clock == 108000) return 107964480;
    return m.clock * 1000;
}

void timing_of(const modes::ModeTiming& m, Timing& t) {
    t = Timing{};
    t.hact = m.hdisplay, t.hfp = m.hsync_start - m.hdisplay, t.hs = m.hsync_end - m.hsync_start, t.hbp = m.htotal - m.hsync_end;
    t.vact = m.vdisplay, t.vfp = m.vsync_start - m.vdisplay, t.vs = m.vsync_end - m.vsync_start, t.vbp = m.vtotal - m.vsync_end;
    t.clock_hz = preset_hz(m);
    t.ttl_sync = (m.flags & modes::kModeNHSync) && (m.flags & modes::kModeNVSync) ? 3 : 1;
}

// The display set holds the mode: its pitch and rows (no ConfigFb)
bool fits(const VproDev* d, uint32_t w, uint32_t h) { return w <= d->scan_pitch16 * kTilePx && h <= ((d->prom_h + 15) & ~15u) && h <= d->objs[0].h; }

bool usable(const VproDev* d, const modes::ModeTiming& m) {
    if (!fits(d, m.hdisplay, m.vdisplay) || m.flags & modes::kModeInterlace) return false;
    Timing t;
    timing_of(m, t);
    return vtg_check(t) == 0;
}

// odsyLoadTimingTable stream and BRDMGRVTGcontrol {1, 0} (Linux odsy_load_timing)
bool load_timing(VproDev* d, const Vtg& v) {
    static const uint8_t ics_order[8] = {5, 4, 2, 3, 0, 1, 7, 6};
    const uint32_t c = dbe_read(d, kDbeControl);
    (void)dbe_write(d, kDbeDcbClock, v.dcb & 7);
    const uint32_t c3 = (c & ~(0x7000u | 0x38000u | 0x40000u)) | (v.ddc & 7) << 12 | (v.i2c & 7) << 15;
    (void)dbe_write(d, kDbeControl, c3);
    (void)dbe_write(d, kDbe27cc, 0);
    bool ok = true;
    for (uint32_t i = 0; i < 8 && ok; ++i) {
        const uint8_t w[2] = {static_cast<uint8_t>(d->rev ? i : ics_order[i]), d->rev ? v.ami[i] : v.ics[i]};
        ok = i2c_xfer(d, 1, d->rev ? kPllAmi : kPllIcs, w, 2, nullptr, 0);
    }
    if (ok && !d->rev) {
        const uint8_t w[2] = {8, 0x5a};
        ok = i2c_xfer(d, 1, kPllIcs, w, 2, nullptr, 0);
    }
    if (!ok && d->ring) usr::KlogLine(*d->ring).s("[vpro] pixel PLL write failed");
    sleep_us(d, 100000);
    (void)dbe_write(d, kDbeControl, c3 | 0x40000);
    (void)dbe_write(d, kDbeVtgControl, 1);
    gpu::Vec<uint32_t> w;
    const uint32_t nf = static_cast<uint32_t>(v.frame.size()), nl = static_cast<uint32_t>(v.line.size());
    const uint32_t nfw = (nf + 1) / 2, nlw = (nl + 1) / 2;
    if (!w.reserve(4 + 128 + 1024 + nfw + nlw + 1)) return false;
    // clear 256 frame and 2048 line halfwords, then the tables
    (void)w.push(dbe_hdr(kDbeWrite, kDbeFrameTab, 128));
    for (int i = 0; i < 128; ++i) (void)w.push(0);
    (void)w.push(dbe_hdr(kDbeWrite, kDbeLineSeq, 1024));
    for (int i = 0; i < 1024; ++i) (void)w.push(0);
    (void)w.push(dbe_hdr(kDbeWrite, kDbeFrameTab, nfw));
    for (uint32_t i = 0; i < nfw; ++i) (void)w.push(uint32_t{2 * i + 1 < nf ? v.frame[2 * i + 1] : uint16_t{0}} << 16 | v.frame[2 * i]);
    (void)w.push(dbe_hdr(kDbeWrite, kDbeLineSeq, nlw));
    for (uint32_t i = 0; i < nlw; ++i) (void)w.push(uint32_t{2 * i + 1 < nl ? v.line[2 * i + 1] : uint16_t{0}} << 16 | v.line[2 * i]);
    if (w.size() & 1) (void)w.push(dbe_hdr(kDbeWrite, kDbeLineSeq, 0));
    ok = !w.failed() && dbe_stream(d, w.data(), static_cast<uint32_t>(w.size())) && ok;
    (void)dbe_write(d, kDbeWidth, v.width);
    (void)dbe_write(d, kDbeHeight, v.height);
    (void)dbe_write(d, kDbeInterlace, 0);
    (void)dbe_write(d, kDbe2805, 0);
    (void)dbe_write(d, kDbe2806, 0);
    (void)dbe_write(d, kDbe2929, 0);
    (void)dbe_write(d, kDbeCursorEnable, 0);
    (void)dbe_write(d, kDbeDacCntrl, v.dac);
    // stereo enable 0x40 also sets 0x80 (kernel 0x45f4)
    (void)dbe_write(d, kDbeDpCntrl, v.dp | (v.dp & 0x40 ? 0x80 : 0));
    (void)dbe_write(d, kDbeSmCntrl, v.sm);
    for (uint32_t i = 0; i < 12; ++i) (void)dbe_write(d, kDbeGenlock + i, v.gen[i]);
    (void)dbe_write(d, kDbeVtgControl, v.vtg_control);
    (void)dbe_write(d, kDbeVtgInit, v.vtg_init);
    (void)dbe_write(d, kDbeVtgChanEn, v.vtg_chanen);
    // BRDMGRVTGcontrol {1}
    (void)dbe_write(d, kDbeVtgControl, v.vtg_control & ~1u);
    (void)dbe_write(d, kDbeVtgChanEn, v.vtg_chanen | 0x20000);
    d->cur_loaded = false;
    return ok && !d->dead;
}

void cursor_load(VproDev* d, int32_t x, int32_t y) {
    uint32_t w[1 + 128 + 1 + 64], col[1 + kCursorColors] = {};
    uint32_t n = 0;
    w[n++] = dbe_hdr(kDbeWrite, kDbeCursorImage, 128);
    for (uint32_t v : d->cur_image) w[n++] = v;
    w[n++] = dbe_hdr(kDbeWrite, kDbeCursorMask, 64);
    for (uint32_t v : d->cur_mask) w[n++] = v;
    col[0] = dbe_hdr(kDbeWrite, kDbeCursorColor, kCursorColors);
    for (uint32_t i = 0; i < kCursorColors; ++i) col[1 + i] = d->cur_color[i];
    (void)dbe_op7(d, kDbeCursorEnable, 0);
    (void)dbe_stream(d, w, n);
    (void)dbe_op7(d, kDbeCursorEnable, d->cur_once ? 3 : 1);
    (void)dbe_write(d, kDbeCursorPos, (static_cast<uint32_t>(x) & 0xffff) << 16 | (static_cast<uint32_t>(y) & 0xffff));
    (void)dbe_stream(d, col, 1 + kCursorColors);
    d->cur_once = d->cur_loaded = d->cur_on = true;
}

} // namespace

bool i2c_xfer(VproDev* d, uint32_t port, uint8_t addr, const uint8_t* wr_buf, uint32_t nw, uint8_t* rd_buf, uint32_t nr) {
    I2c p{d, port};
    if (!port) p.ddc_recover();
    bool ok = true;
    if (nw) {
        ok = p.start(static_cast<uint8_t>(addr << 1));
        for (uint32_t j = 0; ok && j < nw; ++j) ok = p.send(wr_buf[j], !nr && j == nw - 1);
    }
    if (ok && nr) {
        ok = p.start(static_cast<uint8_t>(addr << 1 | 1));
        if (ok && nr == 1) {
            ok = p.recv_long(false, true, rd_buf[0]);
        } else if (ok) {
            ok = p.recv_long(true, false, rd_buf[0]);
            for (uint32_t j = 1; ok && j + 1 < nr; ++j) ok = p.recv_short(rd_buf[j]);
            if (ok) ok = p.recv_long(false, true, rd_buf[nr - 1]);
        }
    }
    if (!ok) p.reset();
    return ok;
}

bool ddc_read_edid(VproDev* d, gpu::Vec<uint8_t>& out) {
    out.clear();
    uint8_t blk[128];
    for (uint32_t b = 0; b < 4; ++b) {
        const uint8_t off = static_cast<uint8_t>(b * 128);
        if (b >= 2 || !i2c_xfer(d, 0, kDdcAddr, &off, 1, blk, 128)) return b > 0;
        uint8_t sum = 0;
        for (uint8_t v : blk) sum = static_cast<uint8_t>(sum + v);
        if (sum || !out.append(blk, 128)) return b > 0;
        if (b == 0 && (blk[0] != 0 || blk[1] != 0xff || !blk[126])) return true;
    }
    return true;
}

// The TrueColor ramp of exponent 1.0 at LUT 0x1a00: entry i stands for the 12-bit channel value c(i) (odsyInitGammaMap)
void load_gamma(VproDev* d) {
    gpu::Vec<uint32_t> w;
    if (!w.reserve(kDbeGammaSize + 2)) return;
    (void)w.push(dbe_hdr(kDbeOp7, kDbeGamma, kDbeGammaSize));
    for (uint32_t i = 0; i < kDbeGammaSize; ++i) {
        const uint32_t c = (i < 0x200 ? i : i < 0x300 ? 2 * (i - 0x100) : 4 * (i - 0x200)) >> 2;
        (void)w.push(c << 20 | c << 10 | c);
    }
    if (w.size() & 1) (void)w.push(dbe_hdr(kDbeOp7, 0, 0));
    (void)dbe_stream(d, w.data(), static_cast<uint32_t>(w.size()));
}

// BRDMGRsetBlanking (X SaveScreen)
void set_blank(VproDev* d, bool blank) {
    if (blank) {
        (void)dbe_write(d, kDbeVtgInit, 0);
        (void)dbe_write(d, kDbeVtgChanEn, 0x3fffdf);
    } else {
        (void)dbe_write(d, kDbeDacCntrl, d->dac_valid ? d->dac : dbe_read(d, kDbeDacCntrl));
        (void)dbe_write(d, kDbeVtgChanEn, 0x3fffff);
    }
    d->blanked = blank;
}

void hw_get_modes_hook(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    VproDev* d = dev_of(self);
    abi::DrmModeInfo cur{};
    cur.width = d->prom_w, cur.height = d->prom_h, cur.refresh_hz = 60;
    cur.flags = abi::kDrmModeFlagPreferred | (d->keep_prom ? abi::kDrmModeFlagCurrent : 0);
    (void)out.push(cur);
    if (g_edid.valid)
        for (const modes::ModeTiming& m : g_edid.modes)
            if (usable(d, m)) push_mode(out, m, 0);
    static constexpr uint16_t kSizes[][2] = {{1920, 1200}, {1920, 1080}, {1600, 1200}, {1680, 1050}, {1280, 1024},
                                             {1280, 960}, {1280, 720}, {1024, 768}, {800, 600}, {640, 480}};
    static constexpr uint8_t kHz[] = {60, 72, 75, 85};
    for (const auto& z : kSizes)
        for (uint8_t hz : kHz) {
            modes::ModeTiming m;
            if (!modes::mode_dmt(z[0], z[1], hz, false, m) || (g_edid.valid && !modes::mode_in_range(g_edid, m)) || !usable(d, m)) continue;
            push_mode(out, m, 0);
        }
}

bool hw_set_mode_hook(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    VproDev* d = dev_of(self);
    if (depth != 32 || d->dead || !fits(d, width, height)) return false;
    hw_wait_idle_hook(self);
    if (!(d->keep_prom && width == d->prom_w && height == d->prom_h)) {
        modes::ModeTiming m;
        if (!modes::mode_pick(g_edid.valid ? &g_edid : nullptr, width, height, 202600, m) || m.hdisplay != width || m.vdisplay != height || !usable(d, m))
            return false;
        Timing t;
        timing_of(m, t);
        Vtg v;
        if (vtg_build(t, v) != 0 || !load_timing(d, v)) return false;
        d->keep_prom = false, d->dac = v.dac, d->dac_valid = true, d->blanked = false;
        load_gamma(d);
        if (d->ring) usr::KlogLine(*d->ring).s("[vpro] mode ").u(width).s("x").u(height).s(", pixel clock ").u(d->rev ? v.ami_khz : v.ics_khz).s(" kHz");
    } else if (d->blanked) {
        set_blank(d, false);
    }
    // the shown surface had the old size
    (void)flush_obj(d, 0);
    d->objs[0].color = Cache{};
    d->cur_w = width, d->cur_h = height;
    self->width = width, self->height = height, self->pitch = width * 4;
    self->set_depth(32);
    self->fb_bytes = size_t{self->pitch} * height;
    return true;
}

// 32x32 cursor of up to 15 colours: 4-bit image and 2-bit mask words (Linux odsy_cursor_convert)
bool hw_cursor_set_hook(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    VproDev* d = dev_of(self);
    uint32_t image[128] = {}, mask[64] = {}, rgb[kCursorColors] = {}, ncol = 0;
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x) {
            const uint32_t p = argb[y * 64 + x], a = p >> 24;
            if (!a) continue;
            if (a != 0xff || x >= kCursorPx || y >= kCursorPx) return false;
            const uint32_t c = p & 0xffffff;
            uint32_t i = 0;
            while (i < ncol && rgb[i] != c) ++i;
            if (i == ncol) {
                if (ncol == kCursorColors) return false;
                rgb[ncol++] = c;
            }
            image[y * 4 + x / 8] |= i << (4 * (x % 8));
            mask[y * 2 + x / 16] |= 3u << (2 * (x % 16));
        }
    for (uint32_t i = 0; i < kCursorColors; ++i) {
        const uint32_t r = rgb[i] >> 16 & 0xff, g = rgb[i] >> 8 & 0xff, b = rgb[i] & 0xff;
        d->cur_color[i] = (r << 2 | r >> 6) << 20 | (g << 2 | g >> 6) << 10 | (b << 2 | b >> 6);
    }
    __builtin_memcpy(d->cur_image, image, sizeof(image));
    __builtin_memcpy(d->cur_mask, mask, sizeof(mask));
    d->cur_hot_x = static_cast<int32_t>(hot_x), d->cur_hot_y = static_cast<int32_t>(hot_y);
    d->cur_loaded = false;
    return true;
}

bool hw_cursor_move_hook(FbDev* self, int32_t x, int32_t y, bool visible) {
    VproDev* d = dev_of(self);
    if (d->dead) return false;
    if (!visible) {
        if (d->cur_on) (void)dbe_op7(d, kDbeCursorEnable, 0);
        d->cur_on = false;
        return true;
    }
    x -= d->cur_hot_x, y -= d->cur_hot_y;
    if (!d->cur_loaded || !d->cur_on) cursor_load(d, x, y);
    else (void)dbe_write(d, kDbeCursorPos, (static_cast<uint32_t>(x) & 0xffff) << 16 | (static_cast<uint32_t>(y) & 0xffff));
    return true;
}

bool display_init(VproDev* d) {
    g_edid = modes::EdidInfo{};
    if (ddc_read_edid(d, d->edid) && modes::edid_parse(d->edid.data(), d->edid.size(), g_edid) && g_edid.valid)
        d->base.edid_data = d->edid.data(), d->base.edid_len = d->edid.size();
    (void)dbe_op7(d, kDbeCursorEnable, 0);
    FbDev& b = d->base;
    b.hw_set_mode = hw_set_mode_hook, b.hw_get_modes = hw_get_modes_hook;
    b.hw_cursor_set = hw_cursor_set_hook, b.hw_cursor_move = hw_cursor_move_hook;
    return !d->dead;
}

} // namespace fb::vpro
