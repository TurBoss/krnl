// Silicon Motion Lynx3D family: DDC, the CRT mode set of xf86-video-siliconmotion (SMILynx_CrtcModeSet_vga), VCLK1,
// the video processor's format, pitch and start address, flips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// One CRT output from the CRT controller; the panel paths (SR40-SR5A, virtual refresh) are not part of it.

#include "drivers/smi-lynx3d/lynx3d.h"

#include "common/klog.h"
#include "drivers/common/edid.h"
#include "drivers/common/vga_crtc.h"

namespace fb::lynx3d {

namespace {

constexpr uint32_t kRefKhz10 = 143182; // 14.31818 MHz in units of 100 Hz
constexpr uint32_t kMinVco = 20000;

// DDC on SR72 (SMI_I2CPutBits / GetBits)
void ddc_set(void* ctx, bool sda, bool scl) {
    auto* d = static_cast<LxDev*>(ctx);
    d->vga.sr(kSrDdc, static_cast<uint8_t>(kDdcOut | (scl ? kDdcSclOut : 0u) | (sda ? kDdcSdaOut : 0u)));
}
bool ddc_sda(void* ctx) { return static_cast<LxDev*>(ctx)->vga.sr(kSrDdc) & kDdcSdaIn; }
bool ddc_scl(void* ctx) { return static_cast<LxDev*>(ctx)->vga.sr(kSrDdc) & kDdcSclIn; }
constexpr i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

void read_edid(LxDev* d) {
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &kDdcOps, d, "lynx3d DDC");
    if (!edid_read_all(ddc.ad, d->edid_raw) || !modes::edid_parse(d->edid_raw.data(), d->edid_raw.size(), d->edid) || !d->edid.valid) return;
    d->base.edid_data = d->edid_raw.data(), d->base.edid_len = d->edid_raw.size();
}

// The CRT RAM of the LUT (SR66 bits 5:4 = 2 while loading): RGB332 ramps at 8 bpp, identity ramps for direct colour
void load_palette(LxDev* d, uint32_t depth) {
    const uint8_t sr66 = d->vga.sr(kSr3d);
    d->vga.sr(kSr3d, static_cast<uint8_t>((sr66 & ~0x30u) | 0x20u));
    d->vga.wr(vga::kPelMask, 0xff);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u;
        const uint8_t rgb[3] = {static_cast<uint8_t>(c >> 16), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c)};
        d->vga.dac(static_cast<uint8_t>(i), rgb, 1);
    }
    d->vga.sr(kSr3d, sr66);
}

uint32_t pitch_of(uint32_t width, uint32_t cpp) { return (width * cpp + 15u) & ~15u; }

} // namespace

// VCLK = 14.31818 MHz * m / n1 >> n2 within 0.5 %, the VCO m / n1 in [20, max_vco] MHz (SMI_CommonCalcClock of the
// Lynx3D series: post divider 0 or 1)
bool pll_values(uint32_t khz, uint32_t max_vco, uint32_t& m, uint32_t& n1, uint32_t& n2, uint32_t& out_khz) {
    if (khz < kMinVco / 2 || khz > max_vco) return false;
    uint64_t best = ~0ull;
    for (uint32_t tn2 = 0; tn2 <= 1; ++tn2)
        for (uint32_t tn1 = 1; tn1 <= 63; ++tn1) {
            const uint32_t tm = static_cast<uint32_t>((uint64_t{khz} * 10u * tn1 * (1u << tn2) + kRefKhz10 / 2) / kRefKhz10);
            if (tm < 1 || tm > 255) continue;
            const uint64_t vco = uint64_t{kRefKhz10} * tm / tn1 / 10u;
            if (vco < kMinVco || vco > max_vco) continue;
            const uint64_t out = vco >> tn2, diff = out > khz ? out - khz : khz - out;
            if (diff < best) best = diff, m = tm, n1 = tn1, n2 = tn2, out_khz = static_cast<uint32_t>(out);
        }
    return best <= khz / 200;
}

bool lx_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    LxDev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth))) return false;
    const uint32_t cpp = depth_bpp(depth) / 8, pitch = pitch_of(width, cpp);
    if (uint64_t{pitch} * height > self->vram_bytes || pitch / cpp > kMax2d || (pitch >> 3) > 0xffff) return false;
    modes::ModeTiming m;
    if (!modes::mode_pick(d->edid.valid ? &d->edid : nullptr, width, height, d->chip->max_clock, m) || (m.flags & modes::kModeInterlace) ||
        m.htotal > 4096 || m.vtotal > 2048)
        return false;
    uint32_t pm, pn1, pn2, got;
    vga::Crtc c;
    if (!pll_values(m.clock, d->chip->max_clock, pm, pn1, pn2, got) || !vga::crtc_from_mode(m, pitch / 8, c)) return false;
    lx_wait_idle(self);
    const vga::Io& io = d->vga;

    // SMILynx_HWInit without the panel: DAC and CRT on, LCD frame buffer access off, VCLK1, no expansion
    if (d->c0720()) io.sr_rmw(kSr3d, 0x33, cpp == 1 ? 0x00 : 0x04);
    io.sr_rmw(kSrPower, static_cast<uint8_t>(~0xb0u), 0x10);
    io.sr_rmw(kSrDisable, static_cast<uint8_t>(~(kSr21Dac | kSr21Regs)), 0x30);
    io.sr_rmw(kSrDpms, static_cast<uint8_t>(~0x30u), 0);
    io.sr_rmw(kSrDisplay, static_cast<uint8_t>(~0x87u), 0x02);
    io.sr_rmw(kSrExpand, static_cast<uint8_t>(~0x07u), d->c0720() ? 0x04 : 0x00);
    io.sr_rmw(kSrPanel, 0xff, 0x80);
    io.cr_rmw(0x9e, static_cast<uint8_t>(~7u), 0);
    io.sr(kSrClkSel, 0x54), io.sr(kSrPanelVideo, 0);
    io.cr(0x3a, 0);
    io.sr(kSrVclkNum, static_cast<uint8_t>(pm));
    io.sr(kSrVclkDen, static_cast<uint8_t>(pn1 | pn2 << 7 | (m.clock > 120000 ? 0x40u : 0u)));

    // the standard registers of a graphics mode (vgaHWInit, vgaHWRestore)
    uint8_t misc = static_cast<uint8_t>(c.misc | 0x0cu | 0x20u);
    if (width == 640 && d->c0720()) misc = static_cast<uint8_t>(misc & ~0x0cu);
    io.seq_reset(true);
    io.misc(misc);
    static constexpr uint8_t kSeq[] = {0x01, 0x0f, 0x00, 0x0e};
    for (uint8_t i = 0; i < 4; ++i) io.sr(static_cast<uint8_t>(i + 1), kSeq[i]);
    io.seq_reset(false);
    static constexpr uint8_t kGr[] = {0, 0, 0, 0, 0, 0x40, 0x05, 0x0f, 0xff};
    for (uint8_t i = 0; i < 9; ++i) io.gr(i, kGr[i]);
    for (uint8_t i = 0; i < 16; ++i) io.attr(i, i);
    io.attr(0x10, 0x41), io.attr(0x11, 0), io.attr(0x12, 0x0f), io.attr(0x13, 0), io.attr(0x14, 0);
    io.attr_enable();
    // blanking ends at the total: 0 in the end fields (the X driver's fix)
    c.r[0x03] = static_cast<uint8_t>((c.r[0x03] & ~0x1fu)), c.r[0x05] = static_cast<uint8_t>(c.r[0x05] & 0x7fu), c.r[0x16] = 0;
    io.unlock_crtc();
    for (uint8_t i = 0; i < 0x19; ++i)
        if (i != 0x11) io.cr(i, c.r[i]);
    io.cr(0x11, c.r[0x11] & 0x7fu);
    uint8_t cr30 = static_cast<uint8_t>((c.vtotal >> 10 & 1u) << 3 | (c.vdisplay >> 10 & 1u) << 2 | (c.vblank_start >> 10 & 1u) << 1 | (c.vsync_start >> 10 & 1u));
    if (d->c0720()) cr30 = static_cast<uint8_t>(cr30 | (c.htotal >> 8 & 1u) << 6);
    io.cr(0x30, cr30), io.cr(0x33, 0);

    // the video processor reads the frame buffer: format, fetch and pitch in 8 byte units, start
    w32(d->regs, kVprFmt, cpp == 1 ? kVpr8 : cpp == 2 ? kVpr16 : cpp == 3 ? kVpr24 : kVpr32);
    w32(d->regs, kVprPitch, (width * cpp >> 3) << 16 | pitch >> 3);
    if (d->scan_off + uint64_t{pitch} * height > self->vram_bytes) d->scan_off = 0;
    w32(d->regs, kVprBase, (r32(d->regs, kVprBase) & ~d->chip->flip_mask & ~d->chip->flip_pending) | (d->scan_off >> 3));
    load_palette(d, depth);
    io.screen_off(false);

    d->cpp = cpp;
    self->width = width, self->height = height, self->pitch = pitch;
    self->set_depth(depth);
    self->fb_bytes = size_t{pitch} * height;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[lynx3d] mode ").u(width).s("x").u(height).s(" ").u(depth).s(" bpp, pitch ").u(pitch).s(", ").u(got).s(" kHz");
    return true;
}

// VPR0C: the start in 8 byte units with the pending flag, latched at the vertical retrace (INFERRED)
bool lx_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    LxDev* d = dev_of(self);
    const Chip& c = *d->chip;
    if ((vram_off & 15u) || (d->cpp && vram_off % d->cpp) || uint64_t{vram_off} + self->fb_bytes > self->vram_bytes) return false;
    auto pending = [&] { return (r32(d->regs, kVprBase) & c.flip_pending) != 0; };
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; pending(); ++polls) {
        if (!d->ring ? polls > 64 : now_us(d) - start > 100000) break; // display off: the flag stays
        sleep_ms(d, 1);
    }
    w32(d->regs, kVprBase, (r32(d->regs, kVprBase) & ~c.flip_mask) | (vram_off >> 3) | c.flip_pending);
    d->scan_off = vram_off, ++d->flips;
    if (vsync)
        for (uint32_t polls = 0; pending(); ++polls) {
            if (!d->ring ? polls > 64 : now_us(d) - start > 100000) break;
            sleep_ms(d, 1);
        }
    return true;
}

bool lx_display_init(LxDev* d) {
    read_edid(d);
    modes::ModeTiming pref;
    uint32_t w = 1024, h = 768;
    if (d->edid.valid && modes::mode_preferred(d->edid, d->chip->max_clock, pref)) w = pref.hdisplay, h = pref.vdisplay;
    // 16 bpp, the depth of the 3D engine, where front, back and depth buffer leave a quarter for textures
    if (uint64_t{pitch_of(w, 2)} * h * 3 <= d->base.vram_bytes * 3 / 4 && lx_hw_set_mode(&d->base, w, h, 16)) return true;
    static constexpr uint32_t kSizes[][2] = {{1024, 768}, {800, 600}, {640, 480}};
    for (const auto& s : kSizes)
        if (uint64_t{s[0]} * 2 * s[1] * 3 <= d->base.vram_bytes && lx_hw_set_mode(&d->base, s[0], s[1], 16)) return true;
    return lx_hw_set_mode(&d->base, 640, 480, 8);
}

} // namespace fb::lynx3d
