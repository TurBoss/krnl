// Matrox M9x: modesetting, VGA->native handoff, PLL solver, DC0/DCT0 timing, HMC DDC, 64x64 cursor
// Ported from René Rebe's Linux DRM M9x driver (m9_mode.c, m9_ddc.c, m9_kms.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-m9x/m9x_internal.h"
#include "drivers/common/edid.h"

namespace fb::m9x {

namespace {

// ---------------------------------------------------------------------------
// HMC-arbitrated bit-banged DDC over 0x1C48 (head 0 = SCL bit 0, SDA bit 1)
// ---------------------------------------------------------------------------
bool hmc_acquire_ddc(M9xDev& d) {
    w32(d.mmio, kRegHmcRequest, r32(d.mmio, kRegHmcRequest) & ~kHmcDdcRequest);
    for (uint32_t i = 0; i < 2000u; ++i) {
        if ((r32(d.mmio, kRegHmcGrant) & kHmcDdcGrant) != 0u) return true;
        udelay(5);
    }
    return false;
}

void hmc_release_ddc(M9xDev& d) {
    w32(d.mmio, kRegHmcRequest, r32(d.mmio, kRegHmcRequest) | kHmcDdcRequest);
}

void ddc_set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    auto* d = static_cast<M9xDev*>(ctx);
    constexpr uint32_t kMask = (1u << 0) | (1u << 1) | (1u << 16) | (1u << 17);
    uint32_t v = r32(d->mmio, kRegDdc) & ~kMask;
    if (!scl_hi) v |= (1u << 16);
    if (!sda_hi) v |= (1u << 17);
    w32(d->mmio, kRegDdc, v);
}
bool ddc_getsda(void* ctx) { return (r32(static_cast<M9xDev*>(ctx)->mmio, kRegDdc) & (1u << 1)) != 0u; }
bool ddc_getscl(void* ctx) { return (r32(static_cast<M9xDev*>(ctx)->mmio, kRegDdc) & (1u << 0)) != 0u; }
constexpr i2c::BitBangOps kDdcOps{ddc_set_lines, ddc_getsda, ddc_getscl};

// ---------------------------------------------------------------------------
// External DisplayPort transmitter (from git-m9x/driver/gpu/drm/m9x/m9_dp.c)
// ---------------------------------------------------------------------------
bool dp_rd(M9xDev& d, uint8_t page, uint8_t reg, uint8_t& val) {
    const uint16_t addr = (page == 0u) ? kDpI2cAddrPage0 : kDpI2cAddrPage3;
    return i2c::read_reg_block(d.ddc.ad, addr, reg, &val, 1u) == 1;
}

bool dp_wr(M9xDev& d, uint8_t page, uint8_t reg, uint8_t val) {
    const uint16_t addr = (page == 0u) ? kDpI2cAddrPage0 : kDpI2cAddrPage3;
    uint8_t buf[2] = {reg, val};
    i2c::Msg m{};
    m.addr = addr;
    m.flags = 0u;
    m.len = 2u;
    m.buf = buf;
    return i2c::transfer(d.ddc.ad, &m, 1u) == 1;
}

bool dp_rmw(M9xDev& d, uint8_t page, uint8_t reg, uint8_t clear, uint8_t set) {
    uint8_t v = 0;
    if (!dp_rd(d, page, reg, v)) return false;
    return dp_wr(d, page, reg, static_cast<uint8_t>((v & ~clear) | set));
}

bool dp_wait(M9xDev& d, uint8_t mask) {
    for (uint32_t i = 0; i < 4000u; ++i) {
        uint8_t v = 0;
        if (!dp_rd(d, 0u, kDpTxStatus, v)) return false;
        if ((v & mask) != 0u) return true;
        udelay(50);
    }
    return false;
}

bool dp_aux(M9xDev& d, uint32_t addr, uint8_t cmd, uint8_t* buf, uint8_t len) {
    if (addr > 0x7FFFFu || len == 0u || len > 16u) return false;
    if (!dp_wr(d, 0u, kDpAuxAddr0, static_cast<uint8_t>(addr & 0xFFu)) ||
        !dp_wr(d, 0u, kDpAuxAddr1, static_cast<uint8_t>((addr >> 8) & 0xFFu)) ||
        !dp_wr(d, 0u, kDpAuxCmd, static_cast<uint8_t>(cmd | ((addr >> 16) & 0x0Fu))) ||
        !dp_wr(d, 0u, kDpAuxLen, static_cast<uint8_t>(len - 1u))) return false;
    if (cmd == 0x80u) {
        for (uint8_t k = 0; k < len; ++k) {
            if (!dp_wr(d, 0u, kDpAuxWdata, buf[k])) return false;
        }
    }
    if (!dp_wr(d, 0u, kDpTxStatus, 1u << 5) || !dp_wr(d, 0u, kDpAuxGo, 0x01u) ||
        !dp_wait(d, 1u << 5)) return false;
    uint8_t reply = 0;
    const bool ok = dp_rd(d, 0u, kDpAuxReply, reply);
    (void)dp_wr(d, 0u, kDpTxStatus, 1u << 5);
    if (!ok || (reply & 0xE0u) != 0u) return false;
    if (cmd != 0x90u) return true;
    if ((reply & 0x1Fu) != len) return false;
    for (uint8_t k = 0; k < len; ++k) {
        if (!dp_rd(d, 0u, kDpAuxRdata, buf[k])) return false;
    }
    return true;
}

uint8_t dp_pick_rate(uint8_t max_rate, uint8_t lanes, uint32_t pixel_khz) {
    static constexpr uint32_t kMaxRbrKhz[4] = {45000u, 85000u, 125000u, 165000u};
    const uint32_t idx = (lanes < 1u ? 1u : (lanes > 4u ? 4u : lanes)) - 1u;
    if (max_rate < kDpRateHbr) return kDpRateRbr;
    return pixel_khz > kMaxRbrKhz[idx] ? kDpRateHbr : kDpRateRbr;
}

// ---------------------------------------------------------------------------
// M9x 4-field pixel PLL solver (27 MHz reference)
// ---------------------------------------------------------------------------
struct M9Pll {
    uint8_t  b0, b1, b2, b3;
    uint32_t out_khz;
};

bool solve_pll(uint32_t target_khz, M9Pll& out) {
    if (!target_khz) return false;
    uint32_t best = 0xFFFFFFFFu;
    for (uint32_t b0 = 1u; b0 <= 64u; ++b0) {
        const uint32_t vco1 = kFsRefKhz * b0;
        if (vco1 < kVcoMinKhz || vco1 > kVcoMaxKhz) continue;
        for (uint32_t b2 = 1u; b2 <= 32u; ++b2) {
            const uint32_t tap = vco1 / b2;
            if (tap < kFsTapMinKhz || tap > kFsTapMaxKhz) continue;
            for (uint32_t b1 = 1u; b1 <= 32u; ++b1) {
                const uint32_t vco2 = static_cast<uint32_t>((static_cast<uint64_t>(vco1) * b1) / b2);
                if (vco2 < kVcoMinKhz || vco2 > kVcoMaxKhz) continue;
                for (uint32_t b3 = 1u; b3 <= 16u; ++b3) {
                    const uint32_t f = vco2 / (2u * b3);
                    const uint32_t delta = f > target_khz ? f - target_khz : target_khz - f;
                    if (delta >= best) continue;
                    best = delta;
                    out = M9Pll{static_cast<uint8_t>(b0), static_cast<uint8_t>(b1),
                                static_cast<uint8_t>(b2), static_cast<uint8_t>(b3), f};
                }
            }
        }
    }
    return best != 0xFFFFFFFFu;
}

void take_native_from_vga(M9xDev& d) {
    uint32_t flag = r32(d.mmio, kRegVgaFlag);
    const uint8_t misc = r8(d.mmio, kRegVgaMiscRead);
    const bool on_vga = (flag & kVgaFlagVga) != 0u;
    if (!on_vga && (misc & 0x0Cu) == 0x08u) return;

    if (on_vga) {
        flag &= ~kVgaFlagVga;
        w32(d.mmio, kRegVgaFlag, flag);
        w32(d.mmio, kRegVgaMisc, r32(d.mmio, kRegVgaMisc) | (1u << 16));
        udelay(10);
        w32(d.mmio, kRegVgaFlag, flag | kVgaFlagNative);
    }
    w8(d.mmio, kRegVgaMiscWrite, kVgaMiscNative);
    if (on_vga) {
        w32(d.mmio, kClkSel0, r32(d.mmio, kClkSel0) | kClkHandoff | kClkHold);
        w32(d.mmio, kRegSyncArm, r32(d.mmio, kRegSyncArm) | kSyncArmHandoff | kSyncArmRun);
        udelay(10);
    }
}

bool program_clock(M9xDev& d, uint32_t dot_khz) {
    M9Pll pll{};
    if (!solve_pll(dot_khz, pll)) return false;
    const uint32_t word = ((pll.b0 - 1u) & 0x3Fu) |
                          (((pll.b1 - 1u) & 0x1Fu) << 6) |
                          (((pll.b2 - 1u) & 0x1Fu) << 11) |
                          (((pll.b3 - 1u) & 0x0Fu) << 16);

    const uint32_t osc = r32(d.mmio, kFsOsc);
    if (((osc >> 24) & 0xC0u) != 0x40u) {
        w32(d.mmio, kFsOsc, osc & ~(1u << 31));
        udelay(1000);
        w32(d.mmio, kFsOsc, osc | (1u << 30));
        udelay(1000);
    }

    const uint32_t fs_reg = kFsRegBase + kFsPixelFirst * 4u; // FS2 for head 0
    w32(d.mmio, fs_reg, word | kFsLoad | kFsInit);
    w32(d.mmio, fs_reg, word);
    udelay(10);
    for (uint32_t i = 0; i < 100u; ++i) {
        if ((r32(d.mmio, fs_reg) & kFsLock) != 0u) break;
        udelay(10);
    }

    uint32_t sel = r32(d.mmio, kClkSel0);
    if ((sel & kClkHold) || ((sel & kClkSelMask) >> kClkSelShift) != kFsPixelFirst) {
        w32(d.mmio, kClkSel0, sel | kClkHold);
        udelay(10);
        sel = r32(d.mmio, kClkSel0) & ~0x000038E0u;
        w32(d.mmio, kClkSel0, sel);
        sel = (sel & ~kClkSelMask) | (kFsPixelFirst << kClkSelShift);
        w32(d.mmio, kClkSel0, sel);
        w32(d.mmio, kClkSel0, sel & ~kClkHold);
    }
    return true;
}

void apply_vid_reset(M9xDev& d) {
    bool held = false;
    uint32_t v = r32(d.mmio, kClkSel0);
    if (v & kClkHold) {
        w32(d.mmio, kClkSel0, (v & 1u) | 0x2Eu);
        w32(d.mmio, kClkSel0, 0x2Eu);
        held = true;
    }
    w32(d.mmio, kDct0 + kDctCtrl, r32(d.mmio, kDct0 + kDctCtrl) | kDctReset);
    w32(d.mmio, kRegSyncArm, r32(d.mmio, kRegSyncArm) & 0x0Eu);
    v = r32(d.mmio, kRegVgaFlag);
    w32(d.mmio, kRegVgaFlag, v & ~kVidRstStrobe);
    w32(d.mmio, kRegVgaFlag, v | kVidRstStrobe);
    udelay(10);
    w32(d.mmio, kRegVgaFlag, v & ~kVidRstStrobe);
    w32(d.mmio, kRegSyncArm, r32(d.mmio, kRegSyncArm) | 1u);
    w32(d.mmio, kDct0 + kDctCtrl, r32(d.mmio, kDct0 + kDctCtrl) & ~kDctReset);
    if (held) w32(d.mmio, kClkSel0, r32(d.mmio, kClkSel0) | kClkHold);
}

void load_linear_lut(M9xDev& d) {
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t c10 = (i * 257u) & 0xFFC0u;
        w32(d.mmio, kDc0 + kDcLutIndex, i);
        w32(d.mmio, kDc0 + kDcLutRed, c10);
        w32(d.mmio, kDc0 + kDcLutGreen, c10);
        w32(d.mmio, kDc0 + kDcLutBlue, c10 | kDcLutLatch);
    }
}

void wait_vblank(M9xDev& d) {
    w32(d.mmio, kRegIrqLowAck, kIrqLowVblank0);
    for (uint32_t i = 0; i < 200000u; ++i) {
        if ((r32(d.mmio, kRegIrqLowRaw) & kIrqLowVblank0) != 0u) break;
    }
    w32(d.mmio, kRegIrqLowAck, kIrqLowVblank0);
}

} // namespace

void display_init(M9xDev& d) {
    if (!hmc_acquire_ddc(d)) return;
    w32(d.mmio, kRegDdc, r32(d.mmio, kRegDdc) & ~(0x3u << 16));
    d.ddc = i2c::BitBang{};
    i2c::bit_init(d.ddc, &kDdcOps, &d, "m9x-ddc");

    // Probe external DisplayPort transmitter on I2C page 0 (0x39).
    uint8_t tx_main = 0;
    d.dp_present = dp_rd(d, 0u, kDpTxMain, tx_main);

    EdidModeInfo parsed{};
    if (edid_read(d.ddc.ad, &parsed) && parsed.valid) {
        d.edid_info = parsed;
        d.base.edid_data = d.edid_info.raw;
        d.base.edid_len = sizeof(d.edid_info.raw);
    }
    hmc_release_ddc(d);
}

bool dp_train(M9xDev& d, uint32_t pixel_khz) {
    if (!d.dp_present) return false;
    if (!hmc_acquire_ddc(d)) return false;

    static constexpr uint8_t kMainTab[][2] = {
        {0x2C, 0x00}, {0x2D, 0x00}, {0x2E, 0x0C}, {0x76, 0xFF},
        {0x78, 0x33}, {0x75, 0xF8}, {0x75, 0x00}, {0x87, 0x70},
        {0x5F, 0x0C}, {0x71, 0x20}, {0x5E, 0x04}, {0x87, 0x74},
    };
    static constexpr uint8_t kPage3Tab[][2] = {
        {0x00, 0x18}, {0x03, 0x06}, {0x24, 0x10}, {0x25, 0x04}, {0x26, 0x04},
    };

    (void)dp_wr(d, 0u, kDpTxEvent, 0xB2u);
    bool trained = false;
    for (uint32_t attempt = 0; attempt < 2u && !trained; ++attempt) {
        bool ok = true;
        for (const auto& rv : kMainTab) ok = ok && dp_wr(d, 0u, rv[0], rv[1]);
        ok = ok && dp_rmw(d, 0u, kDpTxMain, 1u << 3, 0u);
        for (const auto& rv : kPage3Tab) ok = ok && dp_wr(d, 2u, rv[0], rv[1]);
        ok = ok && dp_wr(d, 0u, kDpTxGate, kDpTxGateOn);
        if (!ok) break;

        // Settle bridge + arm capability mirror (0xAA/0xAC).
        (void)dp_wait(d, 1u << 0);
        (void)dp_wr(d, 0u, kDpTxStatus, 1u << 0);
        (void)dp_wr(d, 0u, kDpArmB, 0xE4u);
        uint8_t arm_a = 0;
        if (dp_rd(d, 0u, kDpArmA, arm_a)) (void)dp_wr(d, 0u, kDpArmA, arm_a & 0xF0u);

        // Read sink capabilities from mirror or DPCD 0x00001..0x00002.
        uint8_t max_rate = 0, lanes = 0;
        (void)dp_rd(d, 0u, kDpCapMaxRate, max_rate);
        (void)dp_rd(d, 0u, kDpCapMaxLanes, lanes);
        if ((lanes & 0x1Fu) == 0u) {
            uint8_t cap[2]{};
            if (!dp_aux(d, 0x00001u, 0x90u, cap, 2u)) continue;
            max_rate = cap[0];
            lanes = cap[1];
        }
        if ((lanes & 0x1Fu) == 0u) continue;

        const uint8_t rate = dp_pick_rate(max_rate, lanes & 0x1Fu, pixel_khz);
        (void)dp_wr(d, 0u, kDpDongle, 0x00u);
        (void)dp_wr(d, 0u, kDpLinkBw, rate);
        (void)dp_wr(d, 0u, kDpLaneCount, lanes);
        (void)dp_wr(d, 0u, kDpPattern, 0x00u);
        (void)dp_wr(d, 0u, kDpTxStatus, 1u << 1);
        uint8_t tv = 0;
        if (!dp_rd(d, 0u, kDpTrain, tv)) continue;
        (void)dp_wr(d, 0u, kDpTrain, tv & ~1u);
        if (!dp_wr(d, 0u, kDpTrain, tv | 1u)) continue;
        if (!dp_wait(d, 1u << 1)) continue;

        (void)dp_wr(d, 0u, kDpStatusSel, 0x04u);
        uint8_t st = 0;
        (void)dp_rd(d, 0u, kDpStatus, st);
        (void)dp_wr(d, 0u, kDpTxStatus, 1u << 1);
        if (st && (st & 0x70u) != 0x40u) continue;

        d.dp_trained = true;
        d.dp_rate = rate;
        d.dp_lanes = lanes & 0x1Fu;
        trained = true;
    }

    hmc_release_ddc(d);
    return trained;
}

bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->mmio || depth != 32u) return false;
    if (width < 320u || height < 200u || width > 2560u || height > 2048u) return false;

    const uint32_t pitch_px = (width + 63u) & ~63u;
    const uint32_t pitch_bytes = pitch_px * 4u;
    if (static_cast<size_t>(pitch_bytes) * height > d->base.vram_bytes) return false;

    const uint32_t hdisplay = width;
    const uint32_t hsync_start = width + width / 16u;
    const uint32_t hsync_end = hsync_start + 96u;
    const uint32_t htotal = (d->edid_info.valid && d->edid_info.width == width && d->edid_info.h_blank)
        ? (width + d->edid_info.h_blank) : (hsync_end + width / 8u);
    const uint32_t vdisplay = height;
    const uint32_t vsync_start = height + 3u;
    const uint32_t vsync_end = vsync_start + 6u;
    const uint32_t vtotal = (d->edid_info.valid && d->edid_info.height == height && d->edid_info.v_blank)
        ? (height + d->edid_info.v_blank) : (vsync_end + 25u);
    const uint32_t clock_khz = (d->edid_info.valid && d->edid_info.width == width &&
                                d->edid_info.height == height && d->edid_info.dotclk_khz)
        ? d->edid_info.dotclk_khz
        : static_cast<uint32_t>((static_cast<uint64_t>(htotal) * vtotal * 60ULL) / 1000ULL);

    take_native_from_vga(*d);
    if (!program_clock(*d, clock_khz)) return false;

    w32(d->mmio, kDcWatermark0, kDcWatermarkVal);

    // Bracket timing updates with DC0 hold bits.
    w32(d->mmio, kDc0 + kDcHold, r32(d->mmio, kDc0 + kDcHold) | 0x00000001u);
    w32(d->mmio, kDc0 + kDcHold2, r32(d->mmio, kDc0 + kDcHold2) & 0x00FFFFFFu);

    w32(d->mmio, kDct0 + kDctHblank,   ((hdisplay - 1u) & 0x1FFFu) | (((htotal - 1u) & 0x1FFFu) << 16));
    w32(d->mmio, kDct0 + kDctHtotal,   ((htotal - 1u) & 0x1FFFu) | (((hdisplay - 1u) & 0x1FFFu) << 16));
    w32(d->mmio, kDct0 + kDctHsync,    ((hsync_start - 1u) & 0x1FFFu) | (((hsync_end - 1u) & 0x1FFFu) << 16));
    w32(d->mmio, kDct0 + kDctVblank,   ((vdisplay - 1u) & 0x0FFFu) | (((vtotal - 1u) & 0x0FFFu) << 16));
    w32(d->mmio, kDct0 + kDctVtotal,   ((vtotal - 1u) & 0x0FFFu) | (((vdisplay - 1u) & 0x0FFFu) << 16));
    w32(d->mmio, kDct0 + kDctVsync,    ((vsync_start - 1u) & 0x0FFFu) | (((vsync_end - 1u) & 0x0FFFu) << 16));
    w32(d->mmio, kDct0 + kDctVsyncEnd, vsync_end & 0x0FFFu);

    w32(d->mmio, kDc0 + kDcMisc, 0u);
    w32(d->mmio, kDc0 + kDcXstart, 0u);
    w32(d->mmio, kDc0 + kDcXend, (hdisplay - 1u) << 16);
    w32(d->mmio, kDc0 + kDcYstart, 0u);
    w32(d->mmio, kDc0 + kDcYend, vdisplay - 1u);
    w32(d->mmio, kDc0 + kDcStart, 0u);
    w32(d->mmio, kDc0 + kDcPitch, (pitch_px & 0x3FFFu) | (kDcFormatXrgb8888 << kDcPitchFmtShift));

    uint32_t ctrl = r32(d->mmio, kDc0 + kDcCtrl);
    ctrl &= ~(0xFFu << kDcFormatShift);
    ctrl |= (kDcFormatXrgb8888 << kDcFormatShift) | kDcEnable;
    w32(d->mmio, kDc0 + kDcCtrl, ctrl);

    w32(d->mmio, kDc0 + kDcHold, r32(d->mmio, kDc0 + kDcHold) & ~0x00000001u);
    w32(d->mmio, kDc0 + kDcHold2, r32(d->mmio, kDc0 + kDcHold2) | 0xFF000000u);

    load_linear_lut(*d);
    apply_vid_reset(*d);
    if (d->dp_present) (void)dp_train(*d, clock_khz);

    d->base.width = width;
    d->base.height = height;
    d->base.pitch = pitch_bytes;
    d->base.set_depth(32u);
    d->base.fb_bytes = static_cast<size_t>(pitch_bytes) * height;
    return true;
}

bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->mmio || (vram_off & 0x7Fu) != 0u) return false;
    mb();
    w32(d->mmio, kDc0 + kDcStart, vram_off & 0xFFFFFF80u);
    if (vsync) wait_vblank(*d);
    return true;
}

bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->mmio || !d->cursor_vram || !argb64x64) return false;
    d->cursor_hot_x = hot_x < kCursorSize ? hot_x : 0u;
    d->cursor_hot_y = hot_y < kCursorSize ? hot_y : 0u;

    volatile uint32_t* dst = d->base.pixels + (d->cursor_vram >> 2);
    for (uint32_t i = 0; i < kCursorSize * kCursorSize; ++i) {
        // Vendor M9x cursor upload clears bit 24 of every ARGB dword.
        dst[i] = abi::cpu_to_le32(argb64x64[i] & 0xFEFFFFFFu);
    }
    mb();
    w32(d->mmio, kCursor0 + kCursorAddr, d->cursor_vram);
    w32(d->mmio, kCursor0 + kCursorCfg, kCursorCfgColor);
    return true;
}

bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->mmio || !d->cursor_vram) return false;
    if (!visible) {
        w32(d->mmio, kCursor0 + kCursorCtrl, kCursorOff);
        return true;
    }
    const int32_t px = x - static_cast<int32_t>(d->cursor_hot_x) + static_cast<int32_t>(kCursorSize);
    const int32_t py = y - static_cast<int32_t>(d->cursor_hot_y) + static_cast<int32_t>(kCursorSize);
    const uint32_t ox = px < 0 ? 0u : (static_cast<uint32_t>(px) & 0x7FFFu);
    const uint32_t oy = py < 0 ? 0u : (static_cast<uint32_t>(py) & 0x7FFFu);
    w32(d->mmio, kCursor0 + kCursorPos, (oy << 16) | ox);
    w32(d->mmio, kCursor0 + kCursorCtrl, kCursorColor);
    return true;
}

} // namespace fb::m9x
