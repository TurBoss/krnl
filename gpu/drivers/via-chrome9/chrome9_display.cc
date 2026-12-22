// VIA Chrome9 HD (VX900): IGA1 modesetting, PLL, DVP1/DVI, HDMI PHY/DDC, EDID, hardware cursor
// Ported from René Rebe's Linux DRM Chrome9 driver (chrome9_vx900_display.c, chrome9_hdmi.c, chrome9_kms.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-chrome9/chrome9_internal.h"

namespace fb::chrome9 {

namespace {

// ---------------------------------------------------------------------------
// VX900 PLL limits & search (chrome9_vx900_display.c)
// ---------------------------------------------------------------------------
struct PllLimit {
    uint16_t mul_min;
    uint16_t mul_max;
    uint8_t  div;
    uint8_t  rshift;
};

struct Pll {
    uint16_t mul = 86;
    uint8_t  div = 4;
    uint8_t  rshift = 1;
};

constexpr PllLimit kPllLimits[] = {
    { 86,  86, 4, 1},
    {108, 208, 5, 1},
    {110, 208, 5, 2},
    { 83, 112, 3, 3},
    {103, 161, 4, 3},
    {112, 209, 5, 3},
    {142, 161, 4, 4},
    {141, 176, 5, 4},
};

uint32_t pll_rate(const Pll& p) {
    const uint64_t rate = 14318180ULL * p.mul;
    return static_cast<uint32_t>(rate / (static_cast<uint32_t>(p.div) << p.rshift));
}

Pll find_pll(uint32_t clock_hz) {
    Pll best{86, 4, 1};
    uint32_t best_err = 0xFFFFFFFFu;
    for (const auto& lim : kPllLimits) {
        Pll p{0, lim.div, lim.rshift};
        const uint64_t num = (static_cast<uint64_t>(clock_hz) * p.div) << p.rshift;
        uint64_t m = (num + 14318180ULL / 2u) / 14318180ULL;
        if (m < lim.mul_min) m = lim.mul_min;
        if (m > lim.mul_max) m = lim.mul_max;
        p.mul = static_cast<uint16_t>(m);
        const uint32_t rate = pll_rate(p);
        const uint32_t err = (rate > clock_hz) ? (rate - clock_hz) : (clock_hz - rate);
        if (err < best_err) {
            best = p;
            best_err = err;
        }
    }
    return best;
}

struct Iga1ModeState {
    uint8_t cr00, cr01, cr02, cr03, cr04, cr05, cr06, cr07;
    uint8_t cr09, cr10, cr11, cr12, cr13, cr15, cr16;
    uint8_t cr33, cr35_timing, cr35_pitch, cr36, cr45;
    uint8_t sr1c, sr1d, sr16, sr17, sr18, sr22;
    uint8_t sr44, sr45, sr46;
    uint8_t misc;
};

bool build_iga1_mode(const ModeTiming& m, uint32_t pitch, Iga1ModeState& s) {
    if (m.clock_khz < 20000u || m.clock_khz > 230000u) return false;
    if (m.hdisplay < 320u || m.hdisplay > 2048u || m.vdisplay < 200u || m.vdisplay > 2048u) return false;
    if ((m.hdisplay & 7u) != 0u) return false;
    if (m.htotal < m.hsync_end || m.hsync_end <= m.hsync_start || m.hsync_start < m.hdisplay) return false;
    if (m.vtotal < m.vsync_end || m.vsync_end <= m.vsync_start || m.vsync_start < m.vdisplay) return false;
    if (m.hsync_end / 8u - 1u <= m.hsync_start / 8u) return false;
    if (m.htotal - m.hdisplay > 127u * 8u || m.hsync_end - m.hsync_start > 31u * 8u) return false;
    if (m.vtotal - m.vdisplay > 255u || m.vsync_end - m.vsync_start > 15u) return false;
    if ((pitch & 7u) != 0u || pitch < m.hdisplay * 4u || (pitch / 8u) > 0x7FFu) return false;

    const uint32_t htotal       = m.htotal / 8u - 5u;
    const uint32_t hdisplay     = m.hdisplay / 8u - 1u;
    const uint32_t hblank_start = m.hdisplay / 8u;
    const uint32_t hblank_end   = m.htotal / 8u - 1u;
    const uint32_t hsync_start  = m.hsync_start / 8u;
    const uint32_t hsync_end    = m.hsync_end / 8u - 1u;
    const uint32_t vtotal       = m.vtotal - 2u;
    const uint32_t vdisplay     = m.vdisplay - 1u;
    const uint32_t vblank_start = m.vdisplay;
    const uint32_t vblank_end   = m.vtotal - 1u;
    const uint32_t vsync_start  = m.vsync_start;
    const uint32_t vsync_end    = m.vsync_end - 1u;

    if (htotal > 0x1FFu || hdisplay > 0xFFu || hblank_start > 0x1FFu || hsync_start > 0x1FFu ||
        vtotal > 0x7FFu || vdisplay > 0x7FFu || vblank_start > 0x7FFu || vsync_start > 0x7FFu) {
        return false;
    }

    const uint32_t clock_hz = m.clock_khz * 1000u;
    const Pll pll = find_pll(clock_hz);
    const uint32_t rate = pll_rate(pll);
    const uint32_t err = (rate > clock_hz) ? (rate - clock_hz) : (clock_hz - rate);
    const uint32_t tol = (clock_hz / 200u > 100000u) ? (clock_hz / 200u) : 100000u;
    if (err > tol) return false;

    const uint32_t fetch = m.hdisplay / 4u + 4u;
    if (fetch > 0x3FFu) return false;

    s = Iga1ModeState{};
    s.cr00 = static_cast<uint8_t>(htotal);
    s.cr01 = static_cast<uint8_t>(hdisplay);
    s.cr02 = static_cast<uint8_t>(hblank_start);
    s.cr45 = ((hblank_start >> 8) & 1u) ? (1u << 2) : 0u;
    s.cr03 = static_cast<uint8_t>(0x80u | (hblank_end & 0x1Fu));
    s.cr04 = static_cast<uint8_t>(hsync_start);
    s.cr05 = static_cast<uint8_t>((hsync_end & 0x1Fu) | ((hblank_end << 2) & 0x80u));
    s.cr06 = static_cast<uint8_t>(vtotal);
    s.cr07 = static_cast<uint8_t>(
        (1u << 4) |
        (((vtotal >> 8) & 1u) << 0) |
        (((vdisplay >> 8) & 1u) << 1) |
        (((vsync_start >> 8) & 1u) << 2) |
        (((vblank_start >> 8) & 1u) << 3) |
        (((vtotal >> 9) & 1u) << 5) |
        (((vdisplay >> 9) & 1u) << 6) |
        (((vsync_start >> 9) & 1u) << 7));
    s.cr09 = ((vblank_start >> 9) & 1u) ? (1u << 5) : 0u;
    s.cr10 = static_cast<uint8_t>(vsync_start);
    s.cr11 = static_cast<uint8_t>(vsync_end & 0x0Fu);
    s.cr12 = static_cast<uint8_t>(vdisplay);
    s.cr13 = static_cast<uint8_t>(pitch >> 3);
    s.cr15 = static_cast<uint8_t>(vblank_start);
    s.cr16 = static_cast<uint8_t>(vblank_end);
    s.cr33 = static_cast<uint8_t>(((hsync_start >> 4) & (1u << 4)) | ((hblank_end >> 1) & (1u << 5)));
    s.cr35_timing = static_cast<uint8_t>(
        ((vtotal >> 10) & 1u) |
        (((vsync_start >> 10) & 1u) << 1) |
        (((vdisplay >> 10) & 1u) << 2) |
        (((vblank_start >> 10) & 1u) << 3) |
        (1u << 4)); // Line compare bit 10: no split screen past line 1023
    s.cr35_pitch = static_cast<uint8_t>((pitch >> 6) & 0xE0u);
    s.cr36 = ((htotal >> 8) & 1u) ? (1u << 3) : 0u;
    s.sr1c = static_cast<uint8_t>(fetch);
    s.sr1d = static_cast<uint8_t>(fetch >> 8);
    s.sr17 = 0xC7u;
    s.sr16 = 0x90u;
    s.sr18 = 0x90u;
    s.sr22 = 0x08u;
    s.sr44 = static_cast<uint8_t>(pll.mul);
    s.sr45 = static_cast<uint8_t>(pll.rshift << 2);
    s.sr46 = pll.div;
    s.misc = 0x0Cu;
    if (m.nhsync) s.misc |= (1u << 6);
    if (m.nvsync) s.misc |= (1u << 7);
    return true;
}

// Standard VESA/CEA mode table
constexpr ModeTiming kStdModes[] = {
    { 25175,  640,  656,  752,  800,  480,  490,  492,  525, false, true,  false, true },
    { 40000,  800,  840,  968, 1056,  600,  601,  605,  628, true,  false, true,  false},
    { 65000, 1024, 1048, 1184, 1344,  768,  771,  777,  806, false, true,  false, true },
    { 74250, 1280, 1390, 1430, 1650,  720,  725,  730,  750, true,  false, true,  false},
    { 83500, 1280, 1352, 1480, 1680,  800,  803,  809,  831, false, true,  true,  false},
    {108000, 1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066, true,  false, true,  false},
    {106500, 1440, 1520, 1672, 1904,  900,  903,  909,  934, false, true,  true,  false},
    {119000, 1680, 1728, 1760, 1840, 1050, 1053, 1059, 1080, true,  false, false, true },
    {162000, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, true,  false, true,  false},
    {148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, true,  false, true,  false},
    {154000, 1920, 1968, 2000, 2080, 1200, 1203, 1209, 1235, true,  false, false, true },
};

bool find_timing(const Chrome9Dev& d, uint32_t w, uint32_t h, ModeTiming& out) {
    if (d.edid.valid && d.edid.width == w && d.edid.height == h && d.edid.dotclk_khz >= 20000u) {
        const uint8_t* raw = d.edid.raw;
        const uint32_t hs_off = static_cast<uint32_t>(raw[62]) | ((static_cast<uint32_t>(raw[65]) & 0xC0u) << 2);
        const uint32_t hs_pw  = static_cast<uint32_t>(raw[63]) | ((static_cast<uint32_t>(raw[65]) & 0x30u) << 4);
        const uint32_t vs_off = ((static_cast<uint32_t>(raw[64]) >> 4) & 0xFu) | ((static_cast<uint32_t>(raw[65]) & 0x0Cu) << 2);
        const uint32_t vs_pw  = (static_cast<uint32_t>(raw[64]) & 0xFu) | ((static_cast<uint32_t>(raw[65]) & 0x03u) << 4);
        const bool hs_pos = (raw[71] & 0x02u) != 0u;
        const bool vs_pos = (raw[71] & 0x04u) != 0u;
        ModeTiming m{};
        m.clock_khz   = d.edid.dotclk_khz;
        m.hdisplay    = d.edid.width;
        m.hsync_start = d.edid.width + hs_off;
        m.hsync_end   = m.hsync_start + hs_pw;
        m.htotal      = d.edid.width + d.edid.h_blank;
        m.vdisplay    = d.edid.height;
        m.vsync_start = d.edid.height + vs_off;
        m.vsync_end   = m.vsync_start + vs_pw;
        m.vtotal      = d.edid.height + d.edid.v_blank;
        m.phsync      = hs_pos;
        m.nhsync      = !hs_pos;
        m.pvsync      = vs_pos;
        m.nvsync      = !vs_pos;
        Iga1ModeState tmp{};
        if (build_iga1_mode(m, (w * 4u + 31u) & ~31u, tmp)) {
            out = m;
            return true;
        }
    }
    for (const auto& m : kStdModes) {
        if (m.hdisplay == w && m.vdisplay == h) {
            out = m;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Hardware delay helper (spin / yield)
// ---------------------------------------------------------------------------
void delay_us(const Chrome9Dev& d, uint32_t us) {
    if (d.sim_mode) return;
    for (uint32_t i = 0; i < us * 20u; ++i) {
        (void)r32(d.mmio, kRegDisplayStatus);
    }
}

// ---------------------------------------------------------------------------
// Integrated HDMI PHY & Hardware DDC master (chrome9_hdmi.c)
// ---------------------------------------------------------------------------
constexpr uint32_t kHdmiCtrlEn        = (1u << 1) | (1u << 6);
constexpr uint32_t kHdmiPhyCfgKeep    = 0x3FFC0001u;
constexpr uint32_t kHdmiPllAuxEn      = 0x09u;
constexpr uint32_t kHdmiClkRange      = 0xC0000000u;
constexpr uint32_t kHdmiClkPllEn      = 1u << 0;
constexpr uint32_t kHdmiClkLockKeep   = 0xF9FFFFF9u;
constexpr uint32_t kHdmiClkLockEn     = 0x06000006u;
constexpr uint32_t kHdmiClkPllRun     = 0x06000000u;
constexpr uint32_t kHdmiClkDdcKeep    = 0xFFF800E7u;
constexpr uint32_t kHdmiClkDdcDiv     = 0x00029E18u;
constexpr uint32_t kHdmiPatKeep       = 0x00FFFFFFu;
constexpr uint32_t kHdmiPatCalib      = 0x55000000u;
constexpr uint32_t kHdmiBiasKeep      = 0x00003FFFu;
constexpr uint32_t kHdmiOutEn         = 1u << 6;

constexpr uint32_t kDdcCmdInit        = 0x01u;
constexpr uint32_t kDdcCmdStartPrep   = 0x11u;
constexpr uint32_t kDdcCmdStart       = 0x19u;
constexpr uint32_t kDdcCmdXfer        = 0x09u;
constexpr uint32_t kDdcCmdStopPrep    = 0x21u;
constexpr uint32_t kDdcCmdStop        = 0x29u;
constexpr uint32_t kDdcBusyByte       = 0x08u;
constexpr uint32_t kDdcBusyStart      = 0x18u;
constexpr uint32_t kDdcBusyStop       = 0x828u;
constexpr uint32_t kDdcRxReady        = 0x80u;

void hdmi_pll_enable(Chrome9Dev& d) {
    rmw32(d.mmio, kRegHdmiClock, kHdmiClkPllEn, kHdmiClkPllEn);
    delay_us(d, 1u);
    const uint32_t clk = r32(d.mmio, kRegHdmiClock);
    if ((clk & kHdmiClkLockEn) == kHdmiClkLockEn) return;
    w32(d.mmio, kRegHdmiClock, (clk & kHdmiClkLockKeep) | kHdmiClkLockEn);
    rmw32(d.mmio, kRegHdmiBias, ~kHdmiBiasKeep, 1u << 14);
    rmw32(d.mmio, kRegHdmiBias, ~kHdmiBiasKeep, 1u << 15);
}

bool hdmi_ddc_wait(const Chrome9Dev& d, uint32_t mask, bool set) {
    if (d.sim_mode) return true;
    for (uint32_t i = 0; i < 4000u; ++i) {
        const uint32_t st = r32(d.mmio, kRegDdcCmd);
        if (set ? ((st & mask) != 0u) : ((st & mask) == 0u)) return true;
        delay_us(d, 1u);
    }
    return false;
}

bool hdmi_ddc_send(const Chrome9Dev& d, uint8_t byte) {
    rmw32(d.mmio, kRegDdcData, 0x00FF0000u, static_cast<uint32_t>(byte) << 16);
    w32(d.mmio, kRegDdcCmd, kDdcCmdXfer);
    return hdmi_ddc_wait(d, kDdcBusyByte, false);
}

bool hdmi_ddc_start(const Chrome9Dev& d) {
    w32(d.mmio, kRegDdcCmd, kDdcCmdStartPrep);
    w32(d.mmio, kRegDdcCmd, kDdcCmdStart);
    return hdmi_ddc_wait(d, kDdcBusyStart, false);
}

bool hdmi_read_edid(Chrome9Dev& d, uint8_t out[128]) {
    const uint32_t saved_clk  = r32(d.mmio, kRegHdmiClock);
    const uint32_t saved_bias = r32(d.mmio, kRegHdmiBias);
    const bool pll_off = (saved_clk & kHdmiClkPllEn) == 0u;
    if (pll_off) {
        hdmi_pll_enable(d);
        rmw32(d.mmio, kRegHdmiClock, ~kHdmiClkDdcKeep, kHdmiClkDdcDiv);
        delay_us(d, 1u);
    }
    const uint32_t saved_en = r32(d.mmio, kRegDdcEnable);
    rmw32(d.mmio, kRegDdcEnable, 1u, 1u);
    rmw32(d.mmio, kRegDdcCfg, 0x03800000u, 1u << 23);
    w32(d.mmio, kRegDdcCmd, kDdcCmdInit);

    // Write offset 0x00 to 0x50, then repeated-start read 128 bytes.
    bool ok = hdmi_ddc_start(d) && hdmi_ddc_send(d, 0xA0u) && hdmi_ddc_send(d, 0x00u);
    if (ok) ok = hdmi_ddc_start(d) && hdmi_ddc_send(d, 0xA1u);
    for (uint32_t i = 0; ok && i < 128u; ++i) {
        w32(d.mmio, kRegDdcCmd, kDdcCmdXfer);
        ok = hdmi_ddc_wait(d, kDdcBusyByte, false) && hdmi_ddc_wait(d, kDdcRxReady, true);
        if (!ok) break;
        out[i] = static_cast<uint8_t>((r32(d.mmio, kRegDdcData) >> 8) & 0xFFu);
        if (i + 1u < 128u) rmw32(d.mmio, kRegDdcCmd, kDdcRxReady, 0u);
    }

    rmw32(d.mmio, kRegDdcCmd, kDdcRxReady, 0u);
    w32(d.mmio, kRegDdcCmd, kDdcCmdStopPrep);
    w32(d.mmio, kRegDdcCmd, kDdcCmdStop);
    (void)hdmi_ddc_wait(d, kDdcBusyStop, false);
    rmw32(d.mmio, kRegDdcEnable, 1u, saved_en);
    if (pll_off) {
        w32(d.mmio, kRegHdmiBias, saved_bias);
        w32(d.mmio, kRegHdmiClock, saved_clk);
    }
    return ok;
}

uint32_t hdmi_clock_range(uint32_t clock_khz) {
    if (clock_khz > 135000u) return 0u;
    if (clock_khz > 67500u)  return 1u;
    if (clock_khz > 33750u)  return 2u;
    return 3u;
}

void hdmi_pads(uintptr_t mmio, bool on) {
    const uint8_t sr5a = seq_r(mmio, 0x5Au);
    seq_w(mmio, 0x5Au, static_cast<uint8_t>(sr5a & ~1u));
    if ((seq_r(mmio, 0x13u) & (1u << 6)) == 0u) {
        seq_mask(mmio, 0x1Eu, 0x30u, on ? 0x30u : 0u);
    }
    seq_w(mmio, 0x5Au, sr5a);
}

void hdmi_enable(Chrome9Dev& d, const ModeTiming& m) {
    if (m.clock_khz > 165000u) return;
    const uint8_t sr5a = seq_r(d.mmio, 0x5Au);
    seq_w(d.mmio, 0x5Au, static_cast<uint8_t>(sr5a & ~1u));
    if ((seq_r(d.mmio, 0x13u) & (1u << 6)) == 0u) {
        crt_mask(d.mmio, 0x9Bu, 1u << 4, 0u);
        seq_mask(d.mmio, 0x65u, 0x0Fu, 0x0Fu);
    }
    seq_w(d.mmio, 0x5Au, sr5a);
    crt_mask(d.mmio, 0x99u, 1u << 4, 0u);
    uint8_t pol = 0;
    if (m.nhsync) pol |= (1u << 5);
    if (m.nvsync) pol |= (1u << 6);
    crt_mask(d.mmio, 0x97u, (1u << 6) | (1u << 5), pol);
    seq_mask(d.mmio, 0x2Bu, 1u << 6, 1u << 6);

    // PHY power up (VBIOS 0xAD06, 0x98FD, 0x996E, 0x9D36)
    hdmi_pll_enable(d);
    rmw32(d.mmio, kRegHdmiControl, kHdmiCtrlEn, kHdmiCtrlEn);
    w32(d.mmio, kRegHdmiPhyCfg, r32(d.mmio, kRegHdmiPhyCfg) & kHdmiPhyCfgKeep);
    rmw32(d.mmio, kRegHdmiOutput, kHdmiOutEn, kHdmiOutEn);
    rmw32(d.mmio, kRegHdmiClock, kHdmiClkPllRun, 0u);
    delay_us(d, 1u);
    rmw32(d.mmio, kRegHdmiClock, kHdmiClkRange, hdmi_clock_range(m.clock_khz) << 30);
    rmw32(d.mmio, kRegHdmiClock, kHdmiClkPllRun, kHdmiClkPllRun);
    delay_us(d, 1u);
    rmw32(d.mmio, kRegHdmiPattern, ~kHdmiPatKeep, kHdmiPatCalib);
    delay_us(d, 5u);
    rmw32(d.mmio, kRegHdmiPattern, ~kHdmiPatKeep, 0u);
    rmw32(d.mmio, kRegHdmiPllAux, kHdmiPllAuxEn, kHdmiPllAuxEn);
    hdmi_pads(d.mmio, true);
    d.hdmi_enabled = true;
}

// ---------------------------------------------------------------------------
// DVP1 / VGA SR31 bit-banged DDC (chrome9_kms.c)
// ---------------------------------------------------------------------------
void ddc_set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    auto* d = static_cast<Chrome9Dev*>(ctx);
    uint8_t v = static_cast<uint8_t>(seq_r(d->mmio, 0x31u) & 0xC0u);
    if (scl_hi) v |= (1u << 5);
    if (sda_hi) v |= (1u << 4);
    seq_w(d->mmio, 0x31u, static_cast<uint8_t>(v | 1u));
}
bool ddc_getsda(void* ctx) { return (seq_r(static_cast<Chrome9Dev*>(ctx)->mmio, 0x31u) & (1u << 2)) != 0u; }
bool ddc_getscl(void* ctx) { return (seq_r(static_cast<Chrome9Dev*>(ctx)->mmio, 0x31u) & (1u << 3)) != 0u; }
constexpr i2c::BitBangOps kDdcOps{ddc_set_lines, ddc_getsda, ddc_getscl};

// ---------------------------------------------------------------------------
// IGA1 VGA & VX900 common register programming (chrome9_kms.c)
// ---------------------------------------------------------------------------
constexpr uint8_t kVpitGfx[9] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0F, 0xFF};
constexpr uint8_t kVpitAttr[20] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
    0x01, 0x00, 0x0F, 0x00,
};

void lut_program_identity(uintptr_t mmio) {
    const uint8_t sr1a = seq_r(mmio, 0x1Au);
    const uint8_t sr1b = seq_r(mmio, 0x1Bu);
    seq_w(mmio, 0x1Au, static_cast<uint8_t>(sr1a & ~1u));
    seq_w(mmio, 0x1Bu, static_cast<uint8_t>(sr1b & ~0xC0u));
    w8(mmio, kRegVgaPelMsk, 0xFFu);
    w8(mmio, kRegVgaPelIw, 0u);
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint8_t v = static_cast<uint8_t>(i);
        w8(mmio, kRegVgaPelD, v);
        w8(mmio, kRegVgaPelD, v);
        w8(mmio, kRegVgaPelD, v);
    }
    seq_w(mmio, 0x1Bu, sr1b);
    seq_w(mmio, 0x1Au, sr1a);
}

void vpit_program(uintptr_t mmio) {
    seq_w(mmio, 0x01u, 0x21u);
    seq_w(mmio, 0x02u, 0x0Fu);
    seq_w(mmio, 0x03u, 0x00u);
    seq_w(mmio, 0x04u, 0x0Eu);
    for (uint8_t i = 0; i < 9u; ++i) gfx_w(mmio, i, kVpitGfx[i]);
    for (uint8_t i = 0; i < 20u; ++i) attr_w(mmio, i, kVpitAttr[i]);
    attr_enable(mmio);
}

void vx900_common_program(uintptr_t mmio) {
    seq_w(mmio, 0x10u, 0x01u);
    seq_mask(mmio, 0x15u, 0x02u, 0x02u);
    seq_mask(mmio, 0x16u, 0xBFu, 0x08u);
    seq_w(mmio, 0x17u, 0x1Fu);
    seq_mask(mmio, 0x18u, 0xBFu, 0x4Eu);
    seq_mask(mmio, 0x1Au, 0xFBu, 0x08u);
    seq_w(mmio, 0x1Bu, 0xF0u);
    seq_mask(mmio, 0x1Eu, 0x07u, 0x01u);
    seq_mask(mmio, 0x2Au, 0xF0u, 0x00u);
    seq_w(mmio, 0x58u, 0x00u);
    seq_w(mmio, 0x59u, 0x00u);
    seq_mask(mmio, 0x2Du, 0xC0u, 0xC0u);

    crt_w(mmio, 0x32u, 0x00u);
    crt_mask(mmio, 0x33u, 0x7Fu, 0x00u);
    crt_w(mmio, 0x35u, 0x00u);
    crt_mask(mmio, 0x36u, 1u << 3, 0u);
    crt_w(mmio, 0x69u, 0x00u);
    crt_mask(mmio, 0x6Au, 0xFDu, 0x60u);
    crt_w(mmio, 0x6Bu, 0x00u);
    crt_w(mmio, 0x88u, 0x40u);
    crt_w(mmio, 0x89u, 0x00u);
    crt_w(mmio, 0x8Au, 0x88u);
    crt_w(mmio, 0xD4u, 0x81u);
    crt_w(mmio, 0x91u, 0x80u);
    crt_w(mmio, 0x96u, 0x00u);
    crt_w(mmio, 0x97u, 0x00u);
    crt_w(mmio, 0x99u, 0x00u);
    crt_w(mmio, 0x9Bu, 0x00u);
    crt_w(mmio, 0xD2u, 0xFFu);
}

bool wait_vblank(const Chrome9Dev& d) {
    if (d.sim_mode) return true;
    if ((r32(d.mmio, kRegDisplayStatus) & kDisplayIga1Blank) != 0u) {
        for (uint32_t i = 0; i < 100000u; ++i) {
            if ((r32(d.mmio, kRegDisplayStatus) & kDisplayIga1Blank) == 0u) break;
        }
    }
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((r32(d.mmio, kRegDisplayStatus) & kDisplayIga1Blank) != 0u) return true;
    }
    return false;
}

void cursor_hide(Chrome9Dev& d) {
    const uint32_t ctl = r32(d.mmio, kRegCursorControl);
    w32(d.mmio, kRegCursorControl, ctl & ~((1u << 2) | 1u));
    (void)r32(d.mmio, kRegCursorControl);
    d.cursor_visible = false;
}

} // namespace

bool mode_valid(const ModeTiming& m, uint32_t pitch) {
    Iga1ModeState s{};
    return build_iga1_mode(m, pitch, s);
}

void display_init(Chrome9Dev& d) {
    i2c::bit_init(d.ddc_i2c, &kDdcOps, &d, "chrome9-ddc");

    // 1. Try HDMI hardware DDC first to detect integrated HDMI sink & EDID.
    uint8_t raw[128]{};
    if (hdmi_read_edid(d, raw) && edid_parse_block(raw, &d.edid)) {
        d.hdmi_present = true;
        d.base.edid_data = d.edid.raw;
        d.base.edid_len  = sizeof(d.edid.raw);
        return;
    }

    // 2. Fallback to DVP1 / VGA SR31 bit-banged DDC.
    if (i2c::read_reg_block(d.ddc_i2c.ad, kEdidI2cAddr, 0u, raw, 128u) == 128 &&
        edid_parse_block(raw, &d.edid)) {
        d.base.edid_data = d.edid.raw;
        d.base.edid_len  = sizeof(d.edid.raw);
    }
}

bool hw_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t bpp) {
    Chrome9Dev* d = dev_of(self);
    if (bpp != 32u) return false;
    ModeTiming m{};
    if (!find_timing(*d, w, h, m)) return false;

    const uint32_t pitch = (w * 4u + 31u) & ~31u;
    Iga1ModeState s{};
    if (!build_iga1_mode(m, pitch, s)) return false;

    const uintptr_t mmio = d->mmio;
    const uint8_t saved_sr10 = seq_r(mmio, 0x10u);

    // Blank, unlock CRTC, disable IGA2, program VX900 common + VPIT + identity LUT.
    seq_mask(mmio, 0x01u, 1u << 5, 1u << 5);
    seq_w(mmio, 0x10u, 0x01u);
    crt_mask(mmio, 0x11u, 1u << 7, 0u);
    crt_mask(mmio, 0x47u, (1u << 4) | 1u, 0u);
    crt_mask(mmio, 0x36u, 0x30u, 0x30u);
    crt_mask(mmio, 0x17u, 1u << 7, 0u);
    seq_mask(mmio, 0x16u, 1u << 6, 0u);
    crt_mask(mmio, 0x6Au, 1u << 6, 0u);
    crt_mask(mmio, 0x6Au, 1u << 7, 0u);
    crt_mask(mmio, 0x6Au, 1u << 6, 1u << 6);
    vx900_common_program(mmio);
    vpit_program(mmio);
    crt_mask(mmio, 0x45u, 1u, 0u);

    // 32bpp XRGB8888 (viafb depth-24 selector) + linear 8-bit LUT.
    seq_mask(mmio, 0x15u, 0xFEu, 0xAEu);
    lut_program_identity(mmio);

    // Scanout base in local SL memory (CR48[7:6] = 00).
    const uint32_t base = d->scanout_off >> 1;
    crt_mask(mmio, 0x48u, 0xC0u, 0u);
    crt_w(mmio, 0x0Du, static_cast<uint8_t>(base));
    crt_w(mmio, 0x0Cu, static_cast<uint8_t>(base >> 8));
    crt_w(mmio, 0x34u, static_cast<uint8_t>(base >> 16));
    crt_mask(mmio, 0x48u, 0x1Fu, static_cast<uint8_t>(base >> 24));

    crt_w(mmio, 0x08u, 0x00u);
    crt_mask(mmio, 0x09u, 0xDFu, 0x40u);
    crt_w(mmio, 0x0Au, 0x1Eu);
    crt_w(mmio, 0x0Bu, 0x00u);
    crt_w(mmio, 0x0Eu, 0x00u);
    crt_w(mmio, 0x0Fu, 0x00u);
    crt_w(mmio, 0x14u, 0x00u);
    crt_w(mmio, 0x18u, 0xFFu);
    crt_mask(mmio, 0x33u, 0x07u, 0x06u);
    crt_mask(mmio, 0x79u, 1u, 0u); // disable VBIOS LCD scaling
    crt_mask(mmio, 0x32u, 1u, 0u); // direct 0214 flip by frame

    // Program IGA1 timing, pitch, fetch count, FIFO tuple, and PLL.
    crt_mask(mmio, 0x11u, 1u << 7, 0u);
    crt_w(mmio, 0x00u, s.cr00);
    crt_w(mmio, 0x01u, s.cr01);
    crt_w(mmio, 0x02u, s.cr02);
    crt_mask(mmio, 0x03u, 0x9Fu, s.cr03);
    crt_w(mmio, 0x04u, s.cr04);
    crt_mask(mmio, 0x05u, 0x9Fu, s.cr05);
    crt_w(mmio, 0x06u, s.cr06);
    crt_w(mmio, 0x07u, s.cr07);
    crt_mask(mmio, 0x09u, 1u << 5, s.cr09);
    crt_w(mmio, 0x10u, s.cr10);
    crt_mask(mmio, 0x11u, 0x0Fu, s.cr11);
    crt_w(mmio, 0x12u, s.cr12);
    crt_w(mmio, 0x15u, s.cr15);
    crt_w(mmio, 0x16u, s.cr16);
    crt_mask(mmio, 0x33u, 0x30u, s.cr33);
    crt_mask(mmio, 0x35u, 0x1Fu, s.cr35_timing);
    crt_mask(mmio, 0x36u, 1u << 3, s.cr36);
    crt_mask(mmio, 0x45u, 1u << 2, s.cr45);
    crt_mask(mmio, 0x11u, 1u << 7, 1u << 7);
    crt_w(mmio, 0x17u, 0x63u);
    crt_w(mmio, 0x17u, 0xE3u);

    crt_w(mmio, 0x13u, s.cr13);
    crt_mask(mmio, 0x35u, 0xE0u, s.cr35_pitch);
    seq_w(mmio, 0x1Cu, s.sr1c);
    seq_mask(mmio, 0x1Du, 0x03u, s.sr1d);

    seq_w(mmio, 0x17u, s.sr17);
    seq_mask(mmio, 0x16u, 0xBFu, s.sr16);
    seq_mask(mmio, 0x18u, 0xBFu, s.sr18);
    seq_mask(mmio, 0x22u, 0x1Fu, s.sr22);

    seq_mask(mmio, 0x40u, 1u << 1, 1u << 1);
    seq_w(mmio, 0x44u, s.sr44);
    seq_w(mmio, 0x45u, s.sr45);
    seq_w(mmio, 0x46u, s.sr46);
    seq_mask(mmio, 0x40u, 1u << 1, 0u);

    const uint8_t misc = static_cast<uint8_t>((r8(mmio, kRegVgaMisR) & ~0xCCu) | s.misc);
    w8(mmio, kRegVgaMisW, misc);
    crt_mask(mmio, 0x6Cu, 0xF0u, 0x00u);
    seq_mask(mmio, 0x2Du, 0x30u, 0x20u);
    seq_mask(mmio, 0x1Bu, 0x30u, 0x20u);

    // DVP1 routing + skew patch (CR9B[3:0] = 0x0A) + enable CRT DAC if no HDMI.
    crt_mask(mmio, 0x91u, 0xE0u, 0x80u);
    crt_mask(mmio, 0x9Bu, 0x7Fu,
             static_cast<uint8_t>((m.phsync ? 0u : (1u << 5)) |
                                  (m.pvsync ? 0u : (1u << 6)) | 0x0Au));
    seq_mask(mmio, 0x1Eu, 0x30u, 0x30u);
    crt_mask(mmio, 0x36u, 0x30u, d->hdmi_present ? 0x30u : 0x00u);

    seq_w(mmio, 0x10u, saved_sr10);
    seq_mask(mmio, 0x01u, 1u << 5, 0u);

    if (d->hdmi_present) hdmi_enable(*d, m);

    d->iga1_enabled = true;
    d->base.width    = w;
    d->base.height   = h;
    d->base.pitch    = pitch;
    d->base.set_depth(32u);
    d->base.fb_bytes = static_cast<size_t>(pitch) * h;
    return true;
}

bool hw_set_scanout(FbDev* self, uint32_t off, bool wait_vsync) {
    Chrome9Dev* d = dev_of(self);
    if ((off & 1u) != 0u || off >= (1u << 30) || off >= d->base.vram_bytes) return false;
    d->scanout_off = off;

    // Disable IGA1 T11 automatic swapping, then publish direct IGA1 base (0x0214).
    w32(d->mmio, kRegCrTransset, 0x00110000u);
    w32(d->mmio, kRegCrTranspace, 0x12000000u);
    const uint32_t old = r32(d->mmio, kRegIga1Base);
    const uint32_t next = (old & kIga1BaseKeepMask) | ((off >> 1) & kIga1BaseAddrMask);
    w32(d->mmio, kRegIga1Base, next);

    // Also update CRTC start address registers so legacy reads stay coherent.
    const uint32_t base = off >> 1;
    crt_w(d->mmio, 0x0Du, static_cast<uint8_t>(base));
    crt_w(d->mmio, 0x0Cu, static_cast<uint8_t>(base >> 8));
    crt_w(d->mmio, 0x34u, static_cast<uint8_t>(base >> 16));
    crt_mask(d->mmio, 0x48u, 0x1Fu, static_cast<uint8_t>(base >> 24));
    if (wait_vsync) (void)wait_vblank(*d);
    return true;
}

bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    Chrome9Dev* d = dev_of(self);
    if (!argb64x64) {
        cursor_hide(*d);
        return true;
    }

    const uint32_t next = d->cursor_active ^ 1u;
    auto* dst = reinterpret_cast<volatile uint32_t*>(d->vram + d->cursor_vram[next]);
    for (uint32_t i = 0; i < kCursorSize * kCursorSize; ++i) {
        dst[i] = abi::cpu_to_le32(argb64x64[i]);
    }
    io_barrier();

    cursor_hide(*d);
    (void)wait_vblank(*d);
    w32(d->mmio, kRegCursorBase, d->cursor_vram[next]);
    d->cursor_active = next;
    d->cursor_w = kCursorSize;
    d->cursor_h = kCursorSize;
    d->cursor_hot_x = static_cast<int32_t>(hot_x);
    d->cursor_hot_y = static_cast<int32_t>(hot_y);
    return hw_cursor_move(self, d->cursor_x, d->cursor_y, true);
}

bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    Chrome9Dev* d = dev_of(self);
    d->cursor_x = x;
    d->cursor_y = y;
    const int32_t cx = x - d->cursor_hot_x;
    const int32_t cy = y - d->cursor_hot_y;
    if (!visible || !d->iga1_enabled || d->cursor_w == 0u ||
        cx <= -static_cast<int32_t>(kCursorSize) || cy <= -static_cast<int32_t>(kCursorSize) ||
        cx >= static_cast<int32_t>(d->base.width) || cy >= static_cast<int32_t>(d->base.height)) {
        cursor_hide(*d);
        return true;
    }

    const uint32_t px = (cx > 0) ? static_cast<uint32_t>(cx) : 0u;
    const uint32_t py = (cy > 0) ? static_cast<uint32_t>(cy) : 0u;
    const uint32_t ox = (cx < 0) ? static_cast<uint32_t>(-cx) : 0u;
    const uint32_t oy = (cy < 0) ? static_cast<uint32_t>(-cy) : 0u;
    w32(d->mmio, kRegCursorPos, (px << 16) | py);
    w32(d->mmio, kRegCursorOrigin, (ox << 16) | oy);
    io_barrier();
    w32(d->mmio, kRegCursorControl, kCursorVisible);
    d->cursor_visible = true;
    return true;
}

} // namespace fb::chrome9
