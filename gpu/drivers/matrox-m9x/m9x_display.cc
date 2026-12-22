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

    EdidModeInfo parsed{};
    if (edid_read(d.ddc.ad, &parsed) && parsed.valid) {
        d.edid_info = parsed;
        d.base.edid_data = d.edid_info.raw;
        d.base.edid_len = sizeof(d.edid_info.raw);
    }
    hmc_release_ddc(d);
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
