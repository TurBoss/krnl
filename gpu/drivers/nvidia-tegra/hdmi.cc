// NVIDIA Tegra20/30 HDMI encoder: TMDS setup, SOR power and state, AVI infoframe, hotplug GPIO
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers and the enable sequence documented by Linux drivers/gpu/drm/tegra/hdmi.c and hdmi.h (word offsets, here
// as bytes); TMDS tables copied as data. GPIO layout from Linux drivers/gpio/gpio-tegra.c. No audio, no HDCP.

#include "drivers/nvidia-tegra/hdmi.h"

namespace fb::tegra {
namespace {

constexpr uint32_t reg(uint32_t word) { return word * 4; }

constexpr uint32_t kSorState0 = reg(0x01), kSorState1 = reg(0x02), kSorState2 = reg(0x03);
constexpr uint32_t kAviCtrl = reg(0x23), kAviHeader = reg(0x25);
constexpr uint32_t kHdmiCtrl = reg(0x44), kVsyncWindow = reg(0x46);
constexpr uint32_t kSorPwr = reg(0x55), kSorPll0 = reg(0x57), kSorPll1 = reg(0x58), kSorCstm = reg(0x5a);
constexpr uint32_t kSorSeqCtl = reg(0x5f), kLaneDrive = reg(0x7e), kSorRefclk = reg(0x95);
constexpr uint32_t kInputControl = reg(0x97), kPeCurrent = reg(0x99), kIntMask = reg(0xcd), kIntEnable = reg(0xce);
constexpr uint32_t seq_inst(uint32_t i) { return reg(0x60 + i); }

constexpr uint32_t kStateUpdate = 1u << 0, kStateAwake = 2u << 0, kStateNormal = 1u << 2, kStateAttached = 1u << 3;
constexpr uint32_t kState2Head0 = 1u << 0, kState2SubBoth = 3u << 4, kState2CrcComplete = 1u << 6;
constexpr uint32_t kState2TmdsA = 1u << 8, kState2HsyncNeg = 1u << 12, kState2VsyncNeg = 1u << 13;
constexpr uint32_t kPwrNormalPu = 1u << 0, kPwrTrigger = 1u << 31;
constexpr uint32_t kPllPwr = 1u << 0, kPllPdbg = 1u << 1;
constexpr uint32_t kCstmRotclkMask = 0xfu << 24, kCstmPlldiv = 1u << 21, kCstmLvds = 1u << 16;
constexpr uint32_t kCstmModeMask = 3u << 12, kCstmTmds = 1u << 12;
constexpr uint32_t kHdmiEnable = 1u << 30, kRekey = 56;
constexpr uint32_t kRangeLimited = 1u << 1, kFuseOverride = 1u << 31;

constexpr uint32_t pll0(uint32_t vcocap, uint32_t txload) {
    return (3u << 12) | (1u << 24) | (1u << 4) | (vcocap << 8) | (txload << 28); // BG_V17_S(3) ICHPMP(1) RESISTORSEL
}
constexpr uint32_t lanes(uint32_t v) { return v | v << 8 | v << 16 | v << 24; }
constexpr uint32_t kTerm = 1u << 8, kPeEn = 1u << 28;

struct Tmds {
    uint32_t pclk, pll0, pll1, pe, drive;
};
// Linux hdmi.c:138-169 (Tegra20) and 171-216 (Tegra30); PE 6.0/5.0 mA, drive 7.125/5.25 mA
constexpr Tmds kTmdsT20[] = {
    {27000000u, pll0(0, 3), kTerm, lanes(0x0), lanes(0x0f)},
    {~0u, pll0(1, 3), kTerm | kPeEn, lanes(0xc), lanes(0x0f)},
};
constexpr Tmds kTmdsT30[] = {
    {27000000u, pll0(0, 0), kTerm, lanes(0x0), lanes(0x0a)},
    {74250000u, pll0(1, 0), kTerm | kPeEn, lanes(0xa), lanes(0x0a)},
    {~0u, pll0(3, 0), kTerm | kPeEn, lanes(0xa), lanes(0x0a)},
};

// GPIO: bank = pin / 32, port = pin / 8 % 4; masked writes carry the enable in bits 15:8
uint32_t gpio_reg(const Soc& s, uint32_t pin) { return (pin >> 5) * (s.t30() ? 0x100u : 0x80u) + ((pin >> 3) & 3) * 4; }
uint32_t gpio_msk(const Soc& s) { return s.t30() ? 0x80u : 0x800u; }

} // namespace

void hpd_init(const Soc& s, const HpdGpio& g) {
    if (!g.base) return;
    const uint32_t r = gpio_reg(s, g.pin), bit = 1u << (g.pin & 7);
    wr(g.base + r + gpio_msk(s) + 0x10, bit << 8); // OE = 0
    wr(g.base + r + gpio_msk(s) + 0x00, bit << 8 | bit); // CNF = GPIO
}

bool hpd_asserted(const Soc& s, const HpdGpio& g) {
    if (!g.base) return true; // no HPD line: assume a sink and let DDC decide
    const bool level = rd(g.base + gpio_reg(s, g.pin) + 0x30) & (1u << (g.pin & 7));
    return level != g.active_low;
}

// Fields as Linux drm_edid.c drm_hdmi_avi_infoframe_from_display_mode, packed as video/hdmi.c hdmi_avi_infoframe_pack
void avi_infoframe(const modes::ModeTiming& m, uint8_t out[17]) {
    for (uint32_t i = 0; i < 17; ++i) out[i] = 0;
    uint8_t aspect = 0;
    const uint8_t vic = modes::mode_cea_vic(m, &aspect);
    out[0] = 0x82, out[1] = 2, out[2] = 13;
    out[4] = 0x10 | 2;                          // RGB, active format present, underscan
    out[5] = static_cast<uint8_t>(aspect << 4 | 8); // picture aspect, active aspect = picture
    out[7] = vic;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 17; ++i) sum = static_cast<uint8_t>(sum + out[i]);
    out[3] = static_cast<uint8_t>(0x100 - sum);
}

void hdmi_enable(const Soc& s, uintptr_t hdmi, uint32_t head, const modes::ModeTiming& m, uint32_t hdmi_hz, bool hdmi_sink) {
    const uint32_t hblank = m.htotal - m.hdisplay;
    wr(hdmi + kIntEnable, 0);
    wr(hdmi + kIntMask, 0);
    wr(hdmi + kSorPll0, rd(hdmi + kSorPll0) & ~kPllPdbg);
    delay_us(20);
    wr(hdmi + kSorPll0, rd(hdmi + kSorPll0) & ~kPllPwr);
    wr(hdmi + kVsyncWindow, 0x210u | (0x200u << 16) | (1u << 31));
    // Linux selects full range only for 720x480 and 720x576 (meaning of the bit UNVERIFIED)
    const bool sd = m.hdisplay == 720 && (m.vdisplay == 480 || m.vdisplay == 576);
    wr(hdmi + kInputControl, (head ? 1u : 0u) | (sd ? 0u : kRangeLimited));
    // Linux truncates the module clock to whole MHz, so the fraction stays 0
    const uint32_t div82 = hdmi_hz / 1000000u * 4u;
    wr(hdmi + kSorRefclk, (div82 >> 2) << 8 | (div82 & 3) << 6);
    const uint32_t ac = hblank > kRekey + 18 ? (hblank - kRekey - 18) / 32 : 0;
    wr(hdmi + kHdmiCtrl, kRekey | (ac & 0x1f) << 16 | (hdmi_sink ? kHdmiEnable : 0));
    if (hdmi_sink) {
        uint8_t f[17];
        avi_infoframe(m, f);
        wr(hdmi + kAviHeader, f[0] | uint32_t{f[1]} << 8 | uint32_t{f[2] & 0xfu} << 16);
        // subpacks of 7 bytes: low word bytes 0-3, high word bytes 4-6
        for (uint32_t i = 3, r = kAviHeader + 4; i < 17; i += 7, r += 8) {
            wr(hdmi + r, f[i] | uint32_t{f[i + 1]} << 8 | uint32_t{f[i + 2]} << 16 | uint32_t{f[i + 3]} << 24);
            wr(hdmi + r + 4, f[i + 4] | uint32_t{f[i + 5]} << 8 | uint32_t{f[i + 6]} << 16);
        }
    }
    const Tmds* t = s.t30() ? kTmdsT30 : kTmdsT20;
    while (m.clock * 1000u > t->pclk) ++t;
    wr(hdmi + kSorPll0, t->pll0);
    wr(hdmi + kSorPll1, t->pll1);
    wr(hdmi + kPeCurrent, t->pe);
    wr(hdmi + kLaneDrive, t->drive);
    wr(hdmi + kLaneDrive, rd(hdmi + kLaneDrive) | kFuseOverride);
    wr(hdmi + kSorSeqCtl, (8u << 8) | (8u << 12));
    const uint32_t inst = 1u | (2u << 12) | (1u << 15) | (1u << 23); // 1 vsync, halt, pins A/B low, PWM low
    wr(hdmi + seq_inst(0), inst);
    wr(hdmi + seq_inst(8), inst);
    uint32_t c = rd(hdmi + kSorCstm) & ~(kCstmRotclkMask | kCstmLvds | kCstmModeMask);
    wr(hdmi + kSorCstm, c | (2u << 24) | kCstmPlldiv | kCstmTmds);
    wr(hdmi + kSorPwr, kPwrNormalPu | kPwrTrigger);
    wr(hdmi + kSorPwr, kPwrNormalPu);
    for (uint32_t i = 0; i < 1000 && (rd(hdmi + kSorPwr) & kPwrTrigger); ++i) delay_us(1);
    uint32_t st2 = kState2CrcComplete | kState2Head0 | kState2SubBoth | kState2TmdsA;
    if (m.flags & modes::kModeNHSync) st2 |= kState2HsyncNeg;
    if (m.flags & modes::kModeNVSync) st2 |= kState2VsyncNeg;
    wr(hdmi + kSorState2, st2);
    wr(hdmi + kSorState1, kStateAwake | kStateNormal);
    wr(hdmi + kSorState0, 0);
    wr(hdmi + kSorState0, kStateUpdate);
    wr(hdmi + kSorState1, kStateAwake | kStateNormal | kStateAttached);
    wr(hdmi + kSorState0, 0);
}

void hdmi_post_enable(uintptr_t hdmi, bool hdmi_sink) {
    if (hdmi_sink) wr(hdmi + kAviCtrl, rd(hdmi + kAviCtrl) | 1u);
}

void hdmi_disable(uintptr_t hdmi) {
    wr(hdmi + kAviCtrl, rd(hdmi + kAviCtrl) & ~1u);
    wr(hdmi + kIntEnable, 0);
    wr(hdmi + kIntMask, 0);
}

// A running HDMI output: SOR attached and awake, powered up; the head from INPUT_CONTROL (bootloader state UNVERIFIED)
int32_t hdmi_active_head(uintptr_t hdmi) {
    const uint32_t st1 = rd(hdmi + kSorState1), pwr = rd(hdmi + kSorPwr);
    if (!(st1 & kStateAttached) || (st1 & 3u) != kStateAwake || !(pwr & kPwrNormalPu)) return -1;
    return static_cast<int32_t>(rd(hdmi + kInputControl) & 1u);
}

} // namespace fb::tegra
