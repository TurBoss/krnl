// via-unichrome: IGA1 on the analog output, its FIFO, LUT, start address and hardware icon, DDC
// (openchrome 0.6.225 via_display.c, via_analog.c, via_ums.h; timing and PLL from via-common)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-unichrome/unichrome_internal.h"
#include "common/klog.h"

namespace fb::unichrome {

namespace {

// IGA1 expire numbers of openchrome: mode, bits per pixel and CR3D memory clock to SR22[4:0]
struct Expire {
    uint16_t x, y;
    uint8_t bpp, mem, value;
};
constexpr Expire kCle266A[] = {{1280, 768, 32, 3, 3},  {1280, 1024, 32, 3, 4}, {1280, 1024, 32, 4, 3}, {1600, 1200, 16, 3, 4},
                               {1600, 1200, 32, 4, 4}, {1024, 768, 32, 3, 10}, {1400, 1050, 16, 3, 3}, {1400, 1050, 32, 3, 4},
                               {1400, 1050, 32, 4, 4}, {800, 600, 32, 3, 10}};
constexpr Expire kCle266C[] = {{1280, 768, 32, 3, 3},  {1280, 1024, 32, 3, 4}, {1280, 1024, 32, 4, 4}, {1600, 1200, 32, 3, 3}, {1600, 1200, 32, 4, 4},
                               {1024, 768, 32, 3, 10}, {1400, 1050, 32, 3, 4}, {1400, 1050, 32, 4, 4}, {800, 600, 32, 3, 10}};
constexpr Expire kKm400[] = {{1280, 1024, 32, 3, 3}, {1280, 1024, 32, 4, 9}, {1280, 768, 32, 3, 3}, {1280, 768, 32, 4, 9},
                             {1400, 1050, 32, 3, 3}, {1400, 1050, 32, 4, 9}, {1600, 1200, 32, 3, 4}, {1600, 1200, 32, 4, 10}};

constexpr uint32_t kSr16 = 0, kSr17 = 1, kSr18 = 2, kSr22 = 3;

bool cle266_ax(const UniDev* d) { return d->info->chip == Chip::kCle266 && d->rev < 0x10; }
bool pro(const UniDev* d) { return d->info->chip != Chip::kCle266 && d->info->chip != Chip::kKm400; }

void set_expire(const UniDev* d, const Expire* t, size_t n, uint32_t x, uint32_t y, uint32_t bpp, uint8_t sr[4], uint8_t mask[4]) {
    for (size_t i = 0; i < n; ++i)
        if (t[i].x == x && t[i].y == y && t[i].bpp == bpp && t[i].mem == d->mem_clk) sr[kSr22] = t[i].value, mask[kSr22] = 0x1f;
}

// openchrome viaIGAInitCommon: VGA basics, the extended sequencer and CRTC registers of all IGAs
void init_common(const UniDev* d) {
    const vga::Io& io = d->vga;
    io.wr(0x03, static_cast<uint8_t>(io.rd(0x03) | 0x01));
    io.misc(static_cast<uint8_t>(io.misc() | 0x23));
    io.sr_rmw(0x00, 0xfc, 0x03);
    io.sr_rmw(0x01, 0xca, 0x01);
    io.sr_rmw(0x02, 0xf0, 0x0f);
    io.sr_rmw(0x03, 0xc0, 0x00);
    io.sr_rmw(0x04, 0xf1, 0x0e);
    static constexpr uint8_t kGr[9] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x0f, 0xff};
    for (uint8_t i = 0; i < 9; ++i) io.gr(i, kGr[i]);
    for (uint8_t i = 0; i < 16; ++i) io.attr(i, i);
    static constexpr uint8_t kAttr[5] = {0x41, 0xff, 0x0f, 0x00, 0x00};
    for (uint8_t i = 0; i < 5; ++i) io.attr(static_cast<uint8_t>(0x10 + i), kAttr[i]);
    io.attr_enable();
    io.sr_rmw(0x10, 0xfe, 0x01);
    io.cr_rmw(0x47, 0xfe, 0x00);
    for (uint8_t i = 0x20; i <= 0x22; ++i) io.gr(i, 0);
    io.sr_rmw(0x15, 0x9d, 0x22);
    io.sr_rmw(0x19, 0x80, 0x7f);
    io.sr_rmw(0x1a, 0x37, 0x88);
    io.sr_rmw(0x1e, 0xf6, 0x01);
    io.sr_rmw(0x2d, 0x3c, 0x03);
    io.sr(0x2e, 0xfb);
    io.sr(0x3f, 0xff);
    io.cr_rmw(0x36, 0xfe, 0x01);
    io.cr_rmw(0x47, 0xdc, 0x00);
    io.cr_rmw(0x6b, 0xf7, 0x00);
    if (d->info->chip == Chip::kCle266) io.cr_rmw(0x6c, 0xfe, 0x00);
}

// openchrome viaIGA1Init and the IGA1 part of viaIGA1SetDisplayRegister outside the timing
void init_iga1(const UniDev* d) {
    const vga::Io& io = d->vga;
    io.sr_rmw(0x1b, 0xce, 0x30);
    io.sr_rmw(0x2d, 0xcf, 0x30);
    io.cr_rmw(0x32, 0x10, 0x04);
    io.cr_rmw(0x33, 0x30, 0x05);
    if (pro(d)) io.cr_rmw(0x47, 0x33, 0x00), io.cr_rmw(0x6c, 0x0f, 0x00), io.cr_rmw(0x43, 0xfb, 0x00);
    io.cr_rmw(0x6b, 0x3f, 0x00);
    io.sr_rmw(0x01, 0xf7, 0x00);
    io.cr_rmw(0x09, 0xe0, 0x00);
    io.cr_rmw(0x14, 0xa0, 0x00);
    // gamma correction off: SR16[7] on CLE266 and KM400, CR33[7] (cleared above) on the others
    if (!pro(d)) io.sr_rmw(0x16, 0x7f, 0x00);
}

// Start address in units of 2 bytes; CR34 latches it (openchrome viaIGA1SetFBStartingAddress)
void write_start(UniDev* d, uint32_t off) {
    const vga::Io& io = d->vga;
    const uint32_t base = off >> 1;
    io.cr(0x0d, static_cast<uint8_t>(base));
    io.cr(0x0c, static_cast<uint8_t>(base >> 8));
    if (!cle266_ax(d)) io.cr_rmw(0x48, 0xe0, static_cast<uint8_t>(base >> 24 & 0x1fu));
    io.cr(0x34, static_cast<uint8_t>(base >> 16));
    d->disp.scanout = off;
}

uint32_t read_start(const UniDev* d) {
    const vga::Io& io = d->vga;
    uint32_t base = io.cr(0x0d) | uint32_t{io.cr(0x0c)} << 8 | uint32_t{io.cr(0x34)} << 16;
    if (!cle266_ax(d)) base |= uint32_t{io.cr(0x48) & 0x1fu} << 24;
    return base << 1;
}

// 8-bit LUT for IGA1: the 3-3-2 palette at 8 bpp, identity ramps otherwise (gamma correction is off)
void load_lut(UniDev* d, uint32_t depth) {
    const vga::Io& io = d->vga;
    io.sr_rmw(0x15, 0x7f, 0x80);
    io.sr_rmw(0x1a, 0xfe, 0x00);
    io.wr(vga::kPelMask, 0xff);
    io.wr(vga::kDacWIdx, 0);
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u;
        io.wr(vga::kDacData, static_cast<uint8_t>(c >> 16));
        io.wr(vga::kDacData, static_cast<uint8_t>(c >> 8));
        io.wr(vga::kDacData, static_cast<uint8_t>(c));
    }
}

uint8_t sr15_depth(uint32_t depth) { return depth == 8 ? 0x00 : depth == 15 ? 0x04 : depth == 16 ? 0x14 : 0x1c; }

uint32_t depth_of_sr15(uint8_t v) {
    switch (v & 0x1cu) {
    case 0x00: return 8;
    case 0x04: return 15;
    case 0x14: return 16;
    case 0x1c: return 32;
    default: return 0;
    }
}

void analog_power(const UniDev* d, bool on) {
    d->vga.cr_rmw(0x36, 0xcf, on ? 0x00 : 0x30);
    d->vga.cr_rmw(0x47, 0xfb, on ? 0x00 : 0x04);
}

void apply_screen(UniDev* d, uint32_t w, uint32_t h, uint32_t depth, uint32_t pitch) {
    (void)d->base.set_depth(depth);
    d->base.width = w, d->base.height = h, d->base.pitch = pitch;
    d->base.fb_bytes = static_cast<size_t>(pitch) * h;
    load_lut(d, depth);
    d->ctx_valid = false;
}

} // namespace

uint32_t expand(uint32_t v, uint32_t bits) {
    v <<= 8u - bits;
    return v | v >> bits;
}

// openchrome ViaSetPrimaryFIFO for a single display on IGA1: SR16, SR17, SR18 and SR22 with their masks
void fifo_regs(const UniDev* d, uint32_t hdisplay, uint32_t vdisplay, uint32_t bpp, uint8_t sr[4], uint8_t mask[4]) {
    sr[kSr17] = 0x1f, mask[kSr17] = 0xff, mask[kSr22] = 0;
    sr[kSr16] = hdisplay >= 1600 ? 0x0f : hdisplay >= 1024 ? 0x0c : 0x08, mask[kSr16] = 0xbf;
    sr[kSr18] = hdisplay >= 1600 ? 0x4f : hdisplay >= 1024 ? 0x4c : 0x4e, mask[kSr18] = 0xff;
    sr[kSr22] = 0;
    const bool wide32 = hdisplay >= 1400 && bpp == 32;
    auto set = [&](uint8_t s16, uint8_t m16, uint8_t s17, uint8_t s18, uint8_t m18) {
        sr[kSr16] = s16, mask[kSr16] = m16, sr[kSr17] = s17, sr[kSr18] = s18, mask[kSr18] = m18;
    };
    switch (d->info->chip) {
    case Chip::kCle266:
        if (cle266_ax(d)) set_expire(d, kCle266A, sizeof(kCle266A) / sizeof(kCle266A[0]), hdisplay, vdisplay, bpp, sr, mask);
        else set_expire(d, kCle266C, sizeof(kCle266C) / sizeof(kCle266C[0]), hdisplay, vdisplay, bpp, sr, mask);
        break;
    case Chip::kKm400:
        set(hdisplay > 1280 ? 0x1c : hdisplay > 1024 ? 0x17 : 0x10, 0x3f, 0x3f, 0x57, 0xff);
        set_expire(d, kKm400, sizeof(kKm400) / sizeof(kKm400[0]), hdisplay, vdisplay, bpp, sr, mask);
        break;
    case Chip::kK8m800: set(0x92, 0xbf, 0xbf, 0x8a, 0xbf), sr[kSr22] = wide32 ? 0x10 : 0x00, mask[kSr22] = 0x1f; break;
    case Chip::kPm800: set(0x20, 0xbf, 0x5f, 0x10, 0xbf), sr[kSr22] = wide32 ? 0x10 : 0x1f, mask[kSr22] = 0x1f; break;
    case Chip::kCn700: set(0x14, 0xbf, 0x2f, 0x08, 0xbf), sr[kSr22] = wide32 ? 0x10 : 0x00, mask[kSr22] = 0x1f; break;
    case Chip::kP4m890: set(0x13, 0xbf, 0x2f, 0x10, 0xbf), sr[kSr22] = 0x08, mask[kSr22] = 0x1f; break;
    case Chip::kCx700: set(0x20, 0xbf, 0x5f, 0x20, 0xbf), sr[kSr22] = 0x1f, mask[kSr22] = 0x1f; break;
    }
}

// Timing and PLL of a mode; the PLL tables of viafb are off by up to 0.73 %, 1 % is accepted
bool mode_regs(const UniDev* d, const modes::ModeTiming& t, uint32_t pitch, uint32_t bytes_pp, Display& out) {
    if (t.clock < kMinDotClockKhz || t.clock > kMaxDotClockKhz || (t.flags & modes::kModeInterlace)) return false;
    if (!via::iga1_timing(t, pitch, bytes_pp, false, out.timing)) return false;
    const uint32_t hz = t.clock * 1000u;
    out.pll = via::pll_find(d->info->pll, hz);
    const uint32_t got = via::pll_rate(out.pll);
    if ((got > hz ? got - hz : hz - got) > hz / 100u) return false;
    out.mode = t;
    return true;
}

namespace {

// openchrome ViaGetMemoryBandwidth by CR3D[7:4], VIA_MEM_SDR66 to VIA_MEM_DDR1066; later types as the last
uint64_t bandwidth(const UniDev* d) {
    static constexpr uint32_t kBw[] = {74000000, 74000000, 74000000, 394000000, 553000000, 553000000, 553000000, 922000000, 922000000, 922000000, 922000000};
    return kBw[d->mem_clk < sizeof(kBw) / sizeof(kBw[0]) ? d->mem_clk : sizeof(kBw) / sizeof(kBw[0]) - 1u];
}

// The scanout of a mode within the memory bandwidth (openchrome viaIGA1ModeValid callers)
bool bandwidth_ok(const UniDev* d, const modes::ModeTiming& t, uint32_t bytes) {
    if (!t.htotal || !t.vtotal) return false;
    const uint64_t refresh = (uint64_t{t.clock} * 1000u + uint64_t{t.htotal} * t.vtotal / 2u) / (uint64_t{t.htotal} * t.vtotal);
    return uint64_t{t.hdisplay} * t.vdisplay * refresh * bytes <= bandwidth(d);
}

} // namespace

bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    UniDev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth)) || !width || !height || d->base.hw_lost) return false;
    const uint32_t bpp = depth_bpp(depth), bytes = bpp / 8u;
    const uint32_t pitch = (width * bytes + 31u) & ~31u;
    if (uint64_t{pitch} * height > d->base.vram_bytes || pitch > kMaxPitch) return false;
    modes::ModeTiming t;
    const modes::EdidInfo* e = d->edid_info.valid ? &d->edid_info : nullptr;
    if (!modes::mode_pick(e, width, height, kMaxDotClockKhz, t) || t.hdisplay != width || t.vdisplay != height) return false;
    if (!bandwidth_ok(d, t, bytes)) {
        if (d->ring) usr::KlogLine(*d->ring).s("[unichrome] ").u(width).s("x").u(height).s(" depth ").u(depth).s(" exceeds the memory bandwidth");
        return false;
    }
    Display disp;
    if (!mode_regs(d, t, pitch, bytes, disp)) return false;
    uint8_t fifo[4], fifo_mask[4];
    fifo_regs(d, t.hdisplay, t.vdisplay, bpp, fifo, fifo_mask);
    (void)wait_idle(d);

    // openchrome: output and IGA1 off, the registers, IGA1 out of reset, the analog output on
    const vga::Io& io = d->vga;
    if (d->cursor_ready) (void)hw_cursor_move(self, 0, 0, false);
    analog_power(d, false);
    io.cr_rmw(0x17, 0x7f, 0x00);
    init_common(d);
    io.screen_off(true);
    init_iga1(d);
    io.sr_rmw(0x15, 0xe3, sr15_depth(depth));
    via::iga1_apply(io, disp.timing, false);
    static constexpr uint8_t kFifoSr[4] = {0x16, 0x17, 0x18, 0x22};
    for (uint32_t i = 0; i < 4; ++i)
        if (fifo_mask[i]) io.sr_rmw(kFifoSr[i], static_cast<uint8_t>(~fifo_mask[i]), static_cast<uint8_t>(fifo[i] & fifo_mask[i]));
    via::pll_apply(io, d->info->pll, disp.pll);
    io.cr_rmw(0x6b, 0xfe, 0x00);
    write_start(d, 0);
    io.cr_rmw(0x17, 0x7f, 0x80);
    io.cr(0x37, 0x04);
    if (d->info->chip == Chip::kCx700) io.sr_rmw(0x5e, 0xfe, 0x00);
    io.sr_rmw(0x16, 0xbf, 0x00);
    io.screen_off(false);
    analog_power(d, true);

    disp.valid = true, disp.scanout = 0;
    d->disp = disp;
    apply_screen(d, width, height, depth, pitch);
    (void)hw_fill_rect(self, 0, pitch / bytes, 0, 0, width, height, 0);
    (void)wait_idle(d);
    if (d->ring)
        usr::KlogLine(*d->ring).s("[unichrome] mode ").u(width).s("x").u(height).s(" depth ").u(depth).s(", ").u(t.clock).s(" kHz, PLL ")
            .u(via::pll_rate(disp.pll) / 1000u).s(" kHz");
    return true;
}

bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    UniDev* d = dev_of(self);
    if ((vram_off & 1u) || uint64_t{vram_off} + d->base.fb_bytes > d->base.vram_bytes) return false;
    if (vsync && d->ring) {
        const uint64_t start = usr::clock_us(*d->ring);
        while (!d->vga.in_vretrace() && usr::clock_us(*d->ring) - start < 50000u) {
        }
    }
    write_start(d, vram_off);
    return true;
}

// The hardware icon: 64x64 ARGB8888 in the reserved memory (openchrome iga_crtc_load_cursor_argb, viaIGA1InitHI)
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    UniDev* d = dev_of(self);
    (void)wait_idle(d);
    auto* dst = reinterpret_cast<volatile uint8_t*>(d->base.pixels) + d->reserved;
    for (uint32_t i = 0; i < 64u * 64u; ++i) {
        uint8_t b[4];
        abi::wr_le32(b, argb64x64[i]);
        for (uint32_t k = 0; k < 4; ++k) dst[i * 4u + k] = b[k];
    }
    uc_mb();
    const uintptr_t m = d->mmio;
    if (d->info->chip == Chip::kCx700 || d->info->chip == Chip::kP4m890) {
        w32(m, kRegPrimHiTransColor, 0), w32(m, kRegPrimHiInvColor327, 0x00ffffff), w32(m, kRegPrimHiFifo, 0x0d000d0f);
        w32(m, kRegPrimHiCtrl, kPrimHiCtrlArgb), w32(m, kRegPrimHiFbOffset, d->reserved);
    } else {
        w32(m, kRegHiTransColor, 0), w32(m, kRegHiInvColor, 0x00ffffff), w32(m, kRegAlphaV3PreFifo, 0x000e0000);
        w32(m, kRegAlphaV3Fifo, 0x0e0f0000), w32(m, kRegHiControl, kHiControlArgb), w32(m, kRegHiFbOffset, d->reserved);
    }
    d->cursor_hot_x = hot_x, d->cursor_hot_y = hot_y, d->cursor_ready = true;
    return true;
}

// Off-screen parts in even pixels of the icon (openchrome iga_crtc_set_cursor_position)
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    UniDev* d = dev_of(self);
    const bool prim = d->info->chip == Chip::kCx700 || d->info->chip == Chip::kP4m890;
    const uintptr_t m = d->mmio;
    const uint32_t ctrl_reg = prim ? kRegPrimHiCtrl : kRegHiControl, ctrl = r32(m, ctrl_reg);
    x -= static_cast<int32_t>(d->cursor_hot_x), y -= static_cast<int32_t>(d->cursor_hot_y);
    if (!visible || !d->cursor_ready || x <= -64 || y <= -64) {
        w32(m, ctrl_reg, ctrl & ~kHiEnable);
        return true;
    }
    const uint32_t xoff = x < 0 ? static_cast<uint32_t>(-x) & 0xfeu : 0u, yoff = y < 0 ? static_cast<uint32_t>(-y) & 0xfeu : 0u;
    const uint32_t px = x < 0 ? 0u : static_cast<uint32_t>(x), py = y < 0 ? 0u : static_cast<uint32_t>(y);
    w32(m, prim ? kRegPrimHiPosStart : kRegHiPosStart, px << 16 | (py & 0x7ffu));
    w32(m, prim ? kRegPrimHiCenterOffset : kRegHiCenterOffset, xoff << 16 | (yoff & 0x7ffu));
    w32(m, ctrl_reg, ctrl | kHiEnable);
    return true;
}

// EDID on the CRT bus (SR26), then the second bus (SR31)
bool read_edid(UniDev* d) {
    static constexpr uint8_t kBuses[2] = {0x26, 0x31};
    for (const uint8_t sr : kBuses) {
        d->ddc_port = via::DdcPort{d->vga, sr};
        i2c::BitBang bb;
        edid_ddc_init(bb, &via::kDdcOps, &d->ddc_port, sr == 0x26 ? "unichrome-ddc-crt" : "unichrome-ddc-2");
        if (!edid_read_all(bb.ad, d->edid) || d->edid.size() < 128u) continue;
        d->edid_info.valid = modes::edid_parse(d->edid.data(), d->edid.size(), d->edid_info) && d->edid_info.valid;
        if (d->ring) usr::KlogLine(*d->ring).s("[unichrome] EDID ").u(static_cast<uint32_t>(d->edid.size())).s(" bytes on SR").x(sr);
        return true;
    }
    d->edid.clear();
    if (d->ring) usr::KlogLine(*d->ring).s("[unichrome] no EDID on SR26 or SR31");
    return false;
}

// The firmware's mode stays when the CRTC shows the boot framebuffer; scanout moves to offset 0
bool adopt_boot_mode(UniDev* d) {
    const vga::Io& io = d->vga;
    abi::FbBootInfo bi{};
    const bool boot = d->ring &&
                      usr::ring_call(*d->ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&bi), sizeof(bi), 6, 111)) == 0 &&
                      bi.present && bi.width && bi.height;
    const uint32_t depth = depth_of_sr15(io.sr(0x15));
    if (!boot || !depth) return false;
    const uint8_t cr07 = io.cr(0x07), cr35 = io.cr(0x35);
    const uint32_t hdisplay = (io.cr(0x01) + 1u) * 8u;
    const uint32_t vdisplay = (io.cr(0x12) | (cr07 & 0x02u) << 7 | (cr07 & 0x40u) << 3 | (cr35 & 0x04u) << 8) + 1u;
    const uint32_t pitch = (io.cr(0x13) | (cr35 >> 5 & 7u) << 8) * 8u, bpp = depth_bpp(depth);
    const uint32_t start = read_start(d);
    if (bi.width != hdisplay || bi.height != vdisplay || bi.bpp != bpp || !pitch || pitch < hdisplay * bpp / 8u) return false;
    if (uint64_t{pitch} * vdisplay + start > d->base.vram_bytes || pitch % (bpp / 8u)) return false;
    // the screen content moves along with the scanout
    if (start) {
        auto* p = reinterpret_cast<volatile uint8_t*>(d->base.pixels);
        for (uint64_t i = 0; i < uint64_t{pitch} * vdisplay; ++i) p[i] = p[start + i];
    }
    d->disp = Display{};
    d->disp.mode.hdisplay = static_cast<uint16_t>(hdisplay), d->disp.mode.vdisplay = static_cast<uint16_t>(vdisplay);
    d->disp.valid = true;
    apply_screen(d, hdisplay, vdisplay, depth, pitch);
    write_start(d, 0);
    if (d->ring) usr::KlogLine(*d->ring).s("[unichrome] boot mode ").u(hdisplay).s("x").u(vdisplay).s(" depth ").u(depth);
    return true;
}

} // namespace fb::unichrome
