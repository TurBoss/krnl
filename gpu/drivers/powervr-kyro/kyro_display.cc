// STMicro KYRO / KYRO II display: VTG, pixel PLL, DAC and LUT, DPMS, DDC and EDID, the CH7009 DVI encoder, the 32 x 32
// cursor and scanout flips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The STG4000 has its own timing generator of six absolute positions per axis (KYRO-Architecture-Notes §22.3), not VGA
// CRTC registers: the shared vga_crtc/vga_io helpers do not apply. DDC uses the shared bit-bang master and EDID parser.

#include "drivers/powervr-kyro/kyro_internal.h"

#include "common/klog.h"
#include "drivers/common/edid.h"

namespace fb::kyro {

namespace {

// --- I2C: one 16-bit port per bus, writing 1 releases a line ---

void i2c_set(void* ctx, bool sda, bool scl) {
    auto* b = static_cast<I2cBus*>(ctx);
    const uint16_t v = r16(b->d->regs, b->port);
    w16(b->d->regs, b->port, static_cast<uint16_t>((v & kI2cPreserve) | (sda ? kI2cSdaOut : 0) | (scl ? kI2cSclOut : 0)));
}
bool i2c_sda(void* ctx) {
    auto* b = static_cast<I2cBus*>(ctx);
    return r16(b->d->regs, b->port) & kI2cSdaIn;
}
bool i2c_scl(void* ctx) {
    auto* b = static_cast<I2cBus*>(ctx);
    return r16(b->d->regs, b->port) & kI2cSclIn;
}
constexpr i2c::BitBangOps kI2cOps = {i2c_set, i2c_sda, i2c_scl};

void bus_init(KyroDev* d, I2cBus& b, uint32_t port, const char* name) {
    b.d = d, b.port = port;
    edid_ddc_init(b.bb, &kI2cOps, &b, name);
    b.bb.ad.detect = false;
    i2c_set(&b, true, true); // a bus left mid-transfer idles before probing
}

// --- timing ---

uint32_t cpp_of(uint32_t depth) { return (depth_bpp(depth) + 7) / 8; }
uint32_t format_code(uint32_t depth) { return depth == 8 ? 0 : depth == 15 ? 1 : depth == 16 ? 2 : depth == 24 ? 3 : 4; }
uint32_t pitch_of(uint32_t width, uint32_t depth) { return (width * cpp_of(depth) + 127u) & ~127u; } // ISP loads read 128 byte rows

void log_line(KyroDev* d, const char* a, uint32_t v = ~0u, const char* b = nullptr) {
    if (!d->ring) return;
    usr::KlogLine l(*d->ring);
    l.s("[kyro] ").s(a);
    if (v != ~0u) l.u(v);
    if (b) l.s(b);
}

// The LUT index is written before every data word, as every vendor writer does (§22.8)
void load_lut(KyroDev* d, uint32_t depth) {
    for (uint32_t i = 0; i < 256; ++i) {
        wr(d, kLutIndex, i);
        wr(d, kLutData, dac_ramp(depth, i));
    }
}

// crt2.o:DacReset: 5 ms, then SoftwareReset bit 0 low for 10 us, the old value restored
void dac_reset(KyroDev* d) {
    sleep_ms(d->ring, 5);
    const uint32_t s = rd(d, kSoftReset);
    wr(d, kSoftReset, s & ~kRstDac);
    delay_us(d->ring, 10);
    wr(d, kSoftReset, s);
}

// Within the vertical blanking, at most 25 ms: the scanout and cursor registers are not latched (§22.6, §22.9)
void wait_vblank(KyroDev* d) {
    const modes::ModeTiming& m = d->disp.mode;
    if (!m.vtotal || d->disp.dpms) return;
    const uint64_t end = now_us(d->ring) + 25000;
    for (uint32_t polls = 0;; ++polls) {
        const uint32_t line = rd(d, kLineCount) & 0xffffu;
        if (line >= m.vdisplay && line < m.vtotal) return;
        if (!d->ring ? polls > 4096 : now_us(d->ring) > end) return;
        delay_us(d->ring, 20);
    }
}

// --- CH7009 / CH7010 on the 0x064 bus (kyro_output.c, notes 28, 34) ---

bool ch7009_detect(KyroDev* d) {
    uint8_t id = 0;
    if (!ch7009_read(d, kCh7009RegId, id) || !id || id == 0xff) return false;
    log_line(d, "CH7009/CH7010 encoder, id ", id, " on the 0x064 bus");
    return true;
}

// ch7009.o:CH7009LCDGo in the recovered order with the DigVidPortCtrl writes of PMX2DLDisplayMode around it; the
// clock-banded 0x31-0x37 blocks are the default block (kyro_output.c ch7009_enable)
bool ch7009_enable(KyroDev* d) {
    static constexpr uint8_t kSeq[][2] = {{0x48, 0x18}, {0x49, 0xff}};
    static constexpr uint8_t kTail[][2] = {{0x49, 0xde}, {0x1c, 0x04}, {0x1d, 0xc6}, {0x1e, 0x30}, {0x1f, 0x98}};
    static constexpr uint8_t kPll[][2] = {{0x15, 0x00}, {0x31, 0x00}, {0x32, 0x2d}, {0x33, 0x07}, {0x34, 0x26},
                                          {0x35, 0x30}, {0x36, 0xe0}, {0x37, 0x00}, {0x00, 0x00}};
    wr(d, kDigVidPort, 0x0002);
    if (!ch7009_write(d, 0x48, 0x00)) return false;
    for (const auto& w : kSeq) (void)ch7009_write(d, w[0], w[1]);
    wr(d, kDigVidPort, 0x0c02);
    for (const auto& w : kTail) (void)ch7009_write(d, w[0], w[1]);
    wr(d, kSyncCtl, 0x8000000au); // the sync control the board was seen to give a picture with (notes 34.1)
    for (const auto& w : kPll) (void)ch7009_write(d, w[0], w[1]);
    return true;
}

// ch7009.o:CH7009LCDOff
void ch7009_disable(KyroDev* d) {
    (void)ch7009_write(d, 0x21, 0x00);
    (void)ch7009_write(d, 0x1c, 0x00);
    (void)ch7009_write(d, 0x49, 0x01);
}

void mux_crt(KyroDev* d) {
    wr(d, kOutputMux, rd(d, kOutputMux) & ~kMuxCrtClear);
    wr(d, kDigVidPort, 0);
}
void mux_lcd(KyroDev* d) { wr(d, kOutputMux, (rd(d, kOutputMux) & ~kMuxLcdClear) | kMuxLcdSet); }

bool read_edid(KyroDev* d, I2cBus& b) {
    d->edid.clear();
    d->edid_info = modes::EdidInfo{};
    if (!edid_read_all(b.bb.ad, d->edid) || !modes::edid_parse(d->edid.data(), d->edid.size(), d->edid_info) || !d->edid_info.valid) {
        d->edid.clear();
        d->base.edid_data = nullptr, d->base.edid_len = 0;
        return false;
    }
    d->base.edid_data = d->edid.data(), d->base.edid_len = d->edid.size();
    return true;
}

// Cursor image of a slot shifted left and up, the rest transparent
void cursor_write(KyroDev* d, uint32_t slot, uint32_t sx, uint32_t sy) {
    volatile uint8_t* p = reinterpret_cast<volatile uint8_t*>(d->base.pixels) + d->cursor_off + slot * kCursorSlot;
    for (uint32_t y = 0; y < kCursorSize; ++y)
        for (uint32_t x = 0; x < kCursorSize; x += 4) {
            uint32_t w = 0;
            for (uint32_t i = 0; i < 4; ++i) {
                const uint32_t ix = x + i + sx, iy = y + sy;
                w |= uint32_t{ix < kCursorSize && iy < kCursorSize ? d->cursor.image[iy * kCursorSize + ix] : kCursorClear} << (8 * i);
            }
            *reinterpret_cast<volatile uint32_t*>(p + y * kCursorSize + x) = abi::cpu_to_le32(w);
        }
    (void)rd(d, kCursorAddr); // posted writes before the DAC fetches the slot
}

} // namespace

bool ch7009_write(KyroDev* d, uint8_t reg, uint8_t v) {
    uint8_t buf[2] = {reg, v};
    i2c::Msg m{kCh7009Addr, 0, 2, buf};
    return i2c::transfer(d->enc.bb.ad, &m, 1) == 1;
}
bool ch7009_read(KyroDev* d, uint8_t reg, uint8_t& v) {
    i2c::Msg m[2] = {{kCh7009Addr, 0, 1, &reg}, {kCh7009Addr, abi::kI2cMsgRead, 1, &v}};
    return i2c::transfer(d->enc.bb.ad, m, 2) == 2;
}

// PMX2ClockToRFOD (§22.5): output dividers in the order /2, /4, /1; R 2..33, F from its estimate upwards; VCO 100-500 MHz;
// within f/256. A divider of 1 is only taken as the first hit; the phase and VCO scores of the vendor pick among the rest.
bool pll_search(uint32_t hz, PllWord& out) {
    static constexpr uint32_t kOd[3] = {1, 2, 0};
    const uint32_t lo = hz - (hz >> 8), hi = hz + (hz >> 8);
    uint32_t best_score = 0;
    bool found = false;
    for (const uint32_t od : kOd)
        for (uint32_t r = 2; r <= 33; ++r) {
            uint32_t f = static_cast<uint32_t>((uint64_t{hz >> 8} << od) * r / (kRefHz >> 8));
            if (f > 2) --f;
            for (; f >= 2 && f <= 513; ++f) {
                const uint64_t vco = uint64_t{kRefHz} * f / r;
                if (vco < kVcoMinHz || vco > kVcoMaxHz) continue;
                const uint32_t clk = static_cast<uint32_t>(vco >> od);
                if (clk < lo || clk > hi) continue;
                const uint32_t phase = (kRefHz / r - kRefHz / 33) / ((kRefHz - kRefHz / 33) >> 10);
                const uint32_t vscore = static_cast<uint32_t>((vco - kVcoMinHz) / ((kVcoMaxHz - kVcoMinHz) >> 10));
                const uint32_t score = phase + vscore;
                if (!found || (score >= best_score && od > 0)) {
                    out.word = (r - 2) << 11 | (f - 2) << 2 | (od == 2 ? 3u : od);
                    out.hz = clk, best_score = score, found = true;
                }
            }
        }
    return found;
}

// Counter zero at the leading edge of sync; borders zero for modelines (§22.3)
uint32_t vtg_h0(const modes::ModeTiming& m) { return uint32_t(m.hsync_end - m.hsync_start) << 16 | m.htotal; }
uint32_t vtg_h1(const modes::ModeTiming& m) {
    const uint32_t s = m.htotal - m.hsync_start; // sync and back porch
    return s << 16 | s;
}
uint32_t vtg_h2(const modes::ModeTiming& m) {
    const uint32_t s = m.htotal - m.hsync_start + m.hdisplay;
    return s << 16 | s;
}
uint32_t vtg_v0(const modes::ModeTiming& m) { return uint32_t(m.vsync_end - m.vsync_start) << 16 | m.vtotal; }
uint32_t vtg_v1(const modes::ModeTiming& m) {
    const uint32_t s = m.vtotal - m.vsync_start;
    return s << 16 | s;
}
uint32_t vtg_v2(const modes::ModeTiming& m) {
    const uint32_t s = m.vtotal - m.vsync_start + m.vdisplay;
    return s << 16 | s;
}

// 12-bit timing fields, the 350 MHz DAC and 650 MB/s of scanout (dlboot.o, §22.5), the 11-bit stride and size fields
bool mode_fits(const KyroDev* d, const modes::ModeTiming& m, uint32_t depth) {
    if (m.flags & modes::kModeInterlace || !m.clock || m.clock > kMaxPixelKhz) return false;
    if (uint64_t{m.clock} * 1000 * cpp_of(depth) > kMaxScanBytesPerS) return false;
    if (m.htotal > 4095 || m.vtotal > 4095 || m.hdisplay < 320 || m.vdisplay < 200 || m.hdisplay > 2048 || m.vdisplay > 2048) return false;
    if (!(m.hdisplay < m.hsync_start && m.hsync_start < m.hsync_end && m.hsync_end <= m.htotal)) return false;
    if (!(m.vdisplay < m.vsync_start && m.vsync_start < m.vsync_end && m.vsync_end <= m.vtotal)) return false;
    const uint32_t pitch = pitch_of(m.hdisplay, depth);
    return pitch / 16 < 2048 && uint64_t{pitch} * m.vdisplay <= d->base.vram_low_end;
}

bool kyro_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    KyroDev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth))) return false;
    modes::ModeTiming m;
    const uint32_t max_khz = static_cast<uint32_t>(kMaxScanBytesPerS / 1000 / cpp_of(depth));
    if (!modes::mode_pick(d->edid_info.valid ? &d->edid_info : nullptr, width, height, max_khz < kMaxPixelKhz ? max_khz : kMaxPixelKhz, m) ||
        !mode_fits(d, m, depth))
        return false;
    PllWord pll;
    if (!pll_search(m.clock * 1000, pll)) return false;
    if (self->hw_wait_idle) self->hw_wait_idle(self);
    const uint32_t cpp = cpp_of(depth), pitch = pitch_of(width, depth);
    const bool dvi = d->disp.out == Output::kDvi;
    if (d->disp.lcd) ch7009_disable(d), d->disp.lcd = false;

    // Generator off for the change: the timing registers have no latch
    wr(d, kStreamCtl, rd(d, kStreamCtl) & ~kStreamGraphics);
    wr(d, kSyncCtl, (rd(d, kSyncCtl) & ~kSyncVtg) | kSyncBlank);
    // crt2.o:WriteCRT2ModeRegs order: DAC reset, scanout, cursor, format, timing, PLL, burst, stream, sync last
    dac_reset(d);
    wr(d, kScanBase, 0);
    wr(d, kScanSize, (width * cpp / 16 - 1) << 23 | (height - 1) << 12 | pitch / 16);
    wr(d, kCursorCtl, 0);
    wr(d, kCursorAddr, d->cursor_off >> 4);
    wr(d, kDacFormat, format_code(depth) | kLutGraphics);
    wr(d, kDac145c, 0);
    wr(d, kVtgH0, vtg_h0(m)), wr(d, kVtgH1, vtg_h1(m)), wr(d, kVtgH2, vtg_h2(m));
    wr(d, kVtgV0, vtg_v0(m)), wr(d, kVtgV1, vtg_v1(m)), wr(d, kVtgV2, vtg_v2(m));
    wr(d, kBorder, 0);
    wr(d, kDacPll, pll.word);
    load_lut(d, depth);
    wr(d, kBurstCtl, kBurstKyro);
    wr(d, kStreamCtl, kStreamGraphics);
    // Vendor polarity: bit 1 VSync negative, bit 3 HSync negative (§22.8)
    d->disp.sync = kSyncVtg | (m.flags & modes::kModeNVSync ? kSyncVNeg : 0u) | (m.flags & modes::kModeNHSync ? kSyncHNeg : 0u);
    wr(d, kSyncCtl, d->disp.sync);
    if (dvi && ch7009_enable(d)) {
        mux_lcd(d), d->disp.lcd = true;
        d->disp.sync = rd(d, kSyncCtl);
    } else {
        mux_crt(d);
    }

    d->disp.mode = m, d->disp.depth = depth, d->disp.pll = pll.word, d->disp.pll_khz = pll.hz / 1000;
    d->disp.dpms = 0, d->disp.scan_off = 0;
    d->cursor.on = false, d->cursor.shift_x = d->cursor.shift_y = -1;
    ++d->modesets;
    self->width = width, self->height = height, self->pitch = pitch;
    (void)self->set_depth(depth);
    self->fb_bytes = size_t{pitch} * height;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[kyro] mode ").u(width).s("x").u(height).s(" ").u(depth).s(" bpp, ").u(pll.hz / 1000).s(" kHz, PLL ")
            .x(pll.word, 4).s(dvi ? ", DVI" : ", CRT");
    return true;
}

// 0x1400 is not latched (§22.6): written inside the blanking interval, then a read flushes it
bool kyro_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    KyroDev* d = dev_of(self);
    if ((vram_off & 15u) || uint64_t{vram_off} + self->fb_bytes > d->base.vram_bytes || (vram_off >> 4) > 0x1fffffu) return false;
    if (vsync) wait_vblank(d);
    wr(d, kScanBase, vram_off >> 4);
    (void)rd(d, kScanBase);
    d->disp.scan_off = vram_off;
    ++d->flips;
    return true;
}

// PMX2DLDpms (§22.8): standby stops HSync, suspend VSync, off both and the generator; all blank
void set_dpms(KyroDev* d, uint32_t state) {
    const uint32_t s = d->disp.sync;
    if (state == 0) wr(d, kSyncCtl, s);
    else if (state == 1) wr(d, kSyncCtl, s | kSyncBlank | kSyncHStop);
    else if (state == 2) sleep_ms(d->ring, 5), wr(d, kSyncCtl, s | kSyncBlank | kSyncVStop);
    else wr(d, kSyncCtl, (s & ~kSyncVtg) | kSyncBlank | kSyncHStop | kSyncVStop);
    d->disp.dpms = state > 3 ? 3 : state;
}

// The 64 x 64 shape as 32 x 32 RGB 3:3:2: the part around its pixels, else the part from the hot spot; alpha below one half
// is the transparent code, colours on the reserved codes move to the vendor's substitutes (kyro_drv.c cursor update)
bool kyro_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    KyroDev* d = dev_of(self);
    if (!argb) return false;
    uint32_t x0 = 64, y0 = 64, x1 = 0, y1 = 0;
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x)
            if (argb[y * 64 + x] >> 24 >= 0x80) x0 = x < x0 ? x : x0, y0 = y < y0 ? y : y0, x1 = x > x1 ? x : x1, y1 = y > y1 ? y : y1;
    if (x0 > x1) x0 = y0 = 0;
    auto origin = [](uint32_t lo, uint32_t hi, uint32_t hot) {
        if (hi - lo < kCursorSize) return lo;
        const uint32_t o = hot >= lo ? hot : lo; // too large: the part that holds the hot spot
        return o + kCursorSize > 64 ? 64 - kCursorSize : o;
    };
    const uint32_t ox = origin(x0, x1, hot_x), oy = origin(y0, y1, hot_y);
    for (uint32_t y = 0; y < kCursorSize; ++y)
        for (uint32_t x = 0; x < kCursorSize; ++x) {
            const uint32_t px = argb[(oy + y) * 64 + ox + x];
            uint8_t c = static_cast<uint8_t>((px >> 16 & 0xe0u) | (px >> 11 & 0x1cu) | (px >> 6 & 0x03u));
            if (px >> 24 < 0x80) c = kCursorClear;
            else if (c == kCursorClear) c = 0x08;
            else if (c == kCursorInvert) c = 0x40;
            d->cursor.image[y * kCursorSize + x] = c;
        }
    d->cursor.hot_x = hot_x - ox, d->cursor.hot_y = hot_y - oy; // may wrap: positions use the difference
    d->cursor.loaded = true, d->cursor.shift_x = d->cursor.shift_y = -1;
    return true;
}

// No hot spot and no clipping in the DAC: off the top or left edge the shape itself moves in the other slot, and the slot
// changes in the blanking with the control register before the address (crt2.o:SetMouseRegisters)
bool kyro_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    KyroDev* d = dev_of(self);
    CursorState& c = d->cursor;
    const int32_t px = x - static_cast<int32_t>(c.hot_x), py = y - static_cast<int32_t>(c.hot_y);
    const int32_t sx = px < 0 ? -px : 0, sy = py < 0 ? -py : 0;
    if (!visible || !c.loaded || sx >= int32_t(kCursorSize) || sy >= int32_t(kCursorSize) || px >= int32_t(self->width) || py >= int32_t(self->height)) {
        if (c.on) wr(d, kCursorCtl, 0);
        c.on = false;
        return true;
    }
    const bool shape = sx != c.shift_x || sy != c.shift_y;
    if (shape) {
        c.slot ^= 1u;
        cursor_write(d, c.slot, static_cast<uint32_t>(sx), static_cast<uint32_t>(sy));
        c.shift_x = sx, c.shift_y = sy;
        wait_vblank(d);
    }
    wr(d, kCursorCtl, kCursorOn | (static_cast<uint32_t>(px + sx) & 0xfffu) << 16 | (static_cast<uint32_t>(py + sy) & 0xfffu));
    if (shape) wr(d, kCursorAddr, (d->cursor_off + c.slot * kCursorSlot) >> 4);
    c.on = true;
    return true;
}

// Buses, encoder, EDID of the output in use, first mode: 32 bpp when front, back and depth buffer leave half of the
// memory to textures
bool display_init(KyroDev* d) {
    bus_init(d, d->ddc, kI2cDdc, "kyro DDC");
    bus_init(d, d->enc, kI2cEncoder, "kyro encoder");
    d->ch7009 = ch7009_detect(d);
    // A digital panel's EDID is on the encoder's bus (§22.12); the CRT's on 0x084
    if (d->ch7009 && read_edid(d, d->enc)) d->disp.out = Output::kDvi;
    else (void)read_edid(d, d->ddc), d->disp.out = Output::kCrt;
    mux_crt(d);
    modes::ModeTiming pref;
    uint32_t w = 1024, h = 768;
    if (d->edid_info.valid && modes::mode_preferred(d->edid_info, kMaxPixelKhz, pref) && pref.hdisplay <= 1600 && pref.vdisplay <= 1200)
        w = pref.hdisplay, h = pref.vdisplay;
    const bool deep = (uint64_t{pitch_of(w, 32)} * h * 3) * 2 <= d->vram;
    if (deep && kyro_hw_set_mode(&d->base, w, h, 32)) return true;
    return kyro_hw_set_mode(&d->base, w, h, 16) || kyro_hw_set_mode(&d->base, 1024, 768, 16) || kyro_hw_set_mode(&d->base, 640, 480, 16);
}

} // namespace fb::kyro
