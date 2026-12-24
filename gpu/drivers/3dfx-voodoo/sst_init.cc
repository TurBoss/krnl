// 3dfx Voodoo Graphics (SST-1) and Voodoo2 (CVG) chip setup: initialization, DAC and PLLs, memory sizing, video
// modes, the VGA pass through relay and the Voodoo2 command FIFO
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Ported from the mesa-remeber tdfx kernel driver (tdfx_cvg.c), which follows Glide 2 cvg/init for the order and the
// register values and linux sstfb for the DAC. The Voodoo Graphics differences follow Glide 2 sst1/init (sst1init.c,
// video.c, util.c): no fbiInit5 to 7, its own TMU reset, a fixed graphics clock.

#include "drivers/3dfx-voodoo/voodoo_internal.h"

namespace fb::voodoo {

namespace {

constexpr uint32_t kIdleLoops = 10000000;
constexpr uint32_t kRingMin = 64u << 10; // the command FIFO takes what the buffers leave, up to kCvgFifoMax

uint32_t R(VoodooDev* d, uint32_t off) { return r32(d->mmio, off); }
void W(VoodooDev* d, uint32_t off, uint32_t v) { w32(d->mmio, off, v); }
void set_bits(VoodooDev* d, uint32_t off, uint32_t b) { W(d, off, R(d, off) | b); }
void clr_bits(VoodooDev* d, uint32_t off, uint32_t b) { W(d, off, R(d, off) & ~b); }
void cfg_wr(VoodooDev* d, uint16_t off, uint32_t v) { cfg_w32(d->ring, d->sst.bdf, off, v); }
uint32_t cfg_rd(VoodooDev* d, uint16_t off) { return cfg_r32(d->ring, d->sst.bdf, off); }
constexpr uint32_t tmu_reg(uint32_t t, uint32_t off) { return (kSstChipTmu0 << t) | off; }

void stall(VoodooDev* d, uint32_t n) {
    while (n--) (void)R(d, kSstStatus);
}

// Glide sst1InitIdleFBINoNOP: FBI not busy six times in a row
bool idle_fbi(VoodooDev* d) {
    for (uint32_t cnt = 0, loops = 0; cnt <= 5;) {
        if (++loops > kIdleLoops) return false;
        cnt = R(d, kSstStatus) & kSstStFbiBusy ? 0 : cnt + 1;
    }
    return true;
}

// Glide sst1InitIdle: a NOP, then the whole chip idle three times in a row; the NOP write only works without the
// command FIFO
bool idle(VoodooDev* d, bool nop) {
    if (nop) W(d, kSstNopCmd, 0);
    for (uint32_t cnt = 0, loops = 0; cnt < 3;) {
        if (++loops > kIdleLoops) return false;
        cnt = R(d, kSstStatus) & kSstStBusy ? 0 : cnt + 1;
    }
    return true;
}

// --- DAC (sstfb) ---

uint8_t dac_rd(VoodooDev* d, uint8_t reg) {
    W(d, kSstDacData, uint32_t{reg & 7u} << 8 | kSstDacRd);
    (void)idle_fbi(d);
    return static_cast<uint8_t>(R(d, kSstDacRead));
}

void dac_wr(VoodooDev* d, uint8_t reg, uint8_t val) {
    W(d, kSstDacData, uint32_t{reg & 7u} << 8 | val);
    (void)idle_fbi(d);
}

uint8_t dac_i_rd(VoodooDev* d, uint8_t reg) {
    dac_wr(d, kDacAddrI, reg);
    return dac_rd(d, kDacDataI);
}

void dac_i_wr(VoodooDev* d, uint8_t reg, uint8_t val) {
    dac_wr(d, kDacAddrI, reg);
    dac_wr(d, kDacDataI, val);
}

// Backdoor to CR0: four reads of the pixel mask register, the fifth is CR0
uint8_t dac_backdoor(VoodooDev* d) {
    dac_wr(d, kDacWma, 0);
    for (int i = 0; i < 4; ++i) (void)dac_rd(d, kDacRmr);
    return dac_rd(d, kDacRmr);
}

bool detect_att_ti(VoodooDev* d, uint8_t mir_want, uint8_t dir_want) {
    for (int i = 0; i < 3; ++i) {
        (void)dac_backdoor(d);
        const uint8_t mir = dac_rd(d, kDacRmr), dir = dac_rd(d, kDacRmr);
        if (mir == mir_want && dir == dir_want) return true;
    }
    return false;
}

// The power on M values of the ICS5342 PLL frequencies f1, f7 and fB
bool detect_ics(VoodooDev* d) {
    static constexpr uint8_t kRegs[3] = {0x1, 0x7, 0xb};
    static constexpr uint8_t kInit[3] = {kIcsClk0f1Init, kIcsClk0f7Init, kIcsClk1fBInit};
    for (int i = 0; i < 5; ++i) {
        int j = 0;
        for (; j < 3; ++j) {
            dac_wr(d, kIcsPllRma, kRegs[j]);
            const uint8_t m = dac_rd(d, kIcsPllData);
            (void)dac_rd(d, kIcsPllData);
            if (m != kInit[j]) break;
        }
        if (j == 3) return true;
    }
    return false;
}

// Glide sst1InitDacDetect: video reset, no refresh, fbiInit2/3 remapped
bool dac_detect(VoodooDev* d) {
    const uint32_t i1 = R(d, kSstFbiInit1), i2 = R(d, kSstFbiInit2);
    SstState& s = d->sst;
    (void)idle_fbi(d);
    W(d, kSstFbiInit1, i1 | kSstI1VideoReset);
    W(d, kSstFbiInit2, i2 & ~kSstI2Refresh);
    (void)idle_fbi(d);
    cfg_wr(d, kSstCfgInitEnable, kSstInitWrEn | kSstInitRemap);
    (void)idle_fbi(d);
    if (detect_ics(d)) s.dac = SstDac::kIcs5342;
    else if (detect_att_ti(d, kDacMirAtt, kDacDirAtt)) s.dac = SstDac::kAtt20c409;
    else if (detect_att_ti(d, kDacMirTi, kDacDirTi)) s.dac = SstDac::kTvp3409;
    else s.dac = SstDac::kNone;
    cfg_wr(d, kSstCfgInitEnable, kSstInitWrEn | kSstInitFifoWrEn);
    (void)idle_fbi(d);
    W(d, kSstFbiInit1, i1);
    W(d, kSstFbiInit2, i2);
    (void)idle_fbi(d);
    return s.dac != SstDac::kNone;
}

enum class Clk : uint8_t { kVideo, kGfx };

void set_pll_att_ti(VoodooDev* d, Clk clk, uint32_t m, uint32_t n, uint32_t p) {
    const uint8_t cr0 = dac_backdoor(d);
    dac_wr(d, kDacWma, 0);
    for (int i = 0; i < 4; ++i) (void)dac_rd(d, kDacRmr);
    dac_wr(d, kDacRmr, static_cast<uint8_t>((cr0 & 0xf0u) | kDacCr0Indexed | kDacCr0Bits8 | kDacCr0PowerDown));
    delay_us(300);
    const uint8_t cc = dac_i_rd(d, kDacCc);
    if (clk == Clk::kVideo) {
        dac_i_wr(d, kDacAc0, static_cast<uint8_t>(m));
        dac_i_wr(d, kDacAc1, static_cast<uint8_t>(p << 6 | n));
        dac_i_wr(d, kDacCc, static_cast<uint8_t>((cc & 0x0fu) | kDacCcClkA | kDacCcClkAC));
    } else {
        dac_i_wr(d, kDacBd0, static_cast<uint8_t>(m));
        dac_i_wr(d, kDacBd1, static_cast<uint8_t>(p << 6 | n));
        dac_i_wr(d, kDacCc, static_cast<uint8_t>((cc & 0xf0u) | kDacCcClkB | kDacCcClkBD));
    }
    delay_us(300);
    // power up, back to direct mode
    dac_i_wr(d, kDacCr0, static_cast<uint8_t>(cr0 & ~kDacCr0PowerDown & ~kDacCr0Indexed));
}

void set_pll_ics(VoodooDev* d, Clk clk, uint32_t m, uint32_t n, uint32_t p) {
    dac_wr(d, kIcsPllRma, kIcsPllCtrl);
    const uint8_t ctrl = dac_rd(d, kIcsPllData);
    dac_wr(d, kIcsPllWma, clk == Clk::kVideo ? 0x0 : 0xa);
    dac_wr(d, kIcsPllData, static_cast<uint8_t>(m));
    dac_wr(d, kIcsPllData, static_cast<uint8_t>(p << 5 | n));
    dac_wr(d, kIcsPllWma, kIcsPllCtrl);
    dac_wr(d, kIcsPllData, clk == Clk::kVideo ? static_cast<uint8_t>((ctrl & 0xd8u) | kIcsClk0) : static_cast<uint8_t>(ctrl & 0xefu));
    delay_us(300);
}

// Video mode bits or a PLL are written with video reset, no refresh and the DAC read remap (Glide sst1InitSetGrxClkICS)
struct DacScope {
    VoodooDev* d;
    uint32_t i1, i2, ie;
    explicit DacScope(VoodooDev* dev) : d(dev), i1(R(dev, kSstFbiInit1)), i2(R(dev, kSstFbiInit2)), ie(cfg_rd(dev, kSstCfgInitEnable)) {
        W(d, kSstFbiInit1, i1 | kSstI1VideoReset);
        W(d, kSstFbiInit2, i2 & ~kSstI2Refresh);
        (void)idle_fbi(d);
        cfg_wr(d, kSstCfgInitEnable, ie | kSstInitRemap);
        (void)idle_fbi(d);
    }
    ~DacScope() {
        (void)idle_fbi(d);
        cfg_wr(d, kSstCfgInitEnable, ie);
        (void)idle_fbi(d);
        W(d, kSstFbiInit1, i1);
        W(d, kSstFbiInit2, i2);
        (void)idle_fbi(d);
    }
};

void reset_tmus_sst1(VoodooDev* d);

// The graphics clock also resets the graphics unit
bool set_clock(VoodooDev* d, Clk clk, uint32_t khz) {
    uint32_t m, n, p;
    if (sst_calc_pll(khz, m, n, p) < 0) return false;
    if (clk == Clk::kGfx) {
        set_bits(d, kSstFbiInit0, kSstI0GrxReset | kSstI0FifoReset);
        (void)idle_fbi(d);
    }
    {
        const DacScope scope(d);
        if (d->sst.dac == SstDac::kIcs5342) set_pll_ics(d, clk, m, n, p);
        else set_pll_att_ti(d, clk, m, n, p);
    }
    if (clk == Clk::kGfx) {
        stall(d, 200000);
        clr_bits(d, kSstFbiInit0, kSstI0FifoReset);
        (void)idle_fbi(d);
        clr_bits(d, kSstFbiInit0, kSstI0GrxReset);
        (void)idle_fbi(d);
    }
    return true;
}

void dac_16bpp(VoodooDev* d) {
    const DacScope scope(d);
    if (d->sst.dac == SstDac::kIcs5342) {
        dac_wr(d, kIcsCmd, kIcsCmd16bpp);
        return;
    }
    const uint8_t cr0 = dac_backdoor(d);
    dac_wr(d, kDacWma, 0);
    for (int i = 0; i < 4; ++i) (void)dac_rd(d, kDacRmr);
    dac_wr(d, kDacRmr, static_cast<uint8_t>((cr0 & 0x0fu) | kDacCr016bpp));
}

// --- resets ---

// Glide sst1InitResetFbi
void reset_fbi(VoodooDev* d) {
    uint32_t i0 = R(d, kSstFbiInit0) | kSstI0GrxReset | kSstI0FifoReset;
    W(d, kSstFbiInit0, i0);
    delay_us(20);
    i0 &= ~kSstI0FifoReset;
    W(d, kSstFbiInit0, i0);
    delay_us(20);
    i0 &= ~kSstI0GrxReset;
    W(d, kSstFbiInit0, i0);
    delay_us(20);
}

// Glide cvg sst1InitResetTmus: configuration words, TMU resets, FBI reset
bool reset_tmus_cvg(VoodooDev* d) {
    SstState& s = d->sst;
    set_bits(d, kSstFbiInit3, kSstI3TexmapDisable);
    delay_us(20);
    int tries = 0;
    for (; tries < 10; ++tries) {
        W(d, tmu_reg(0, kSstTrexInit0), s.tmuinit0[0]);
        W(d, tmu_reg(1, kSstTrexInit0), s.tmuinit0[1]);
        delay_us(20);
        W(d, tmu_reg(0, kSstTrexInit1), s.tmuinit1[0]);
        W(d, tmu_reg(1, kSstTrexInit1), s.tmuinit1[1]);
        delay_us(20);
        W(d, tmu_reg(0, kSstTrexInit1), s.tmuinit1[0] | kSstT1ResetFifo | kSstT1ResetGrx);
        W(d, tmu_reg(1, kSstTrexInit1), s.tmuinit1[1] | kSstT1ResetFifo | kSstT1ResetGrx);
        delay_us(20);
        W(d, tmu_reg(1, kSstTrexInit1), s.tmuinit1[1]);
        delay_us(20);
        W(d, tmu_reg(0, kSstTrexInit1), s.tmuinit1[0]);
        delay_us(20);
        reset_fbi(d);
        clr_bits(d, kSstFbiInit3, kSstI3TexmapDisable);
        delay_us(20);
        uint32_t n = 0;
        while (n < 50000 && (R(d, kSstStatus) & (kSstStTmuBusy | kSstStFbiBusy))) ++n;
        if (n < 50000) break;
    }
    if (tries == 10) return false;
    W(d, kSstTex + 0x700000, 0xdeadbeef); // Glide writes a texture word after the reset
    return idle(d, true);
}

constexpr uint32_t kXyOne = 1u << 4, kStOne = 1u << 18;
constexpr uint32_t kCpRgbSelTmu = 1, kCpRgbSelC1 = 2;
constexpr uint32_t kTmRgb565 = 10u << 8, kTmAi88 = 13u << 8;
constexpr uint32_t kTmReplace = (1u << 12) | (1u << 18) | (1u << 21) | (1u << 27); // textureMode 0 passes the upstream TMU

// A right triangle of size pixels whose s and t step one texel per pixel, by the standard register map
void draw_tri(VoodooDev* d, uint32_t size) {
    W(d, kSstVertexAx, 0);
    W(d, kSstVertexAx + 4, 0);
    W(d, kSstVertexAx + 8, kXyOne * size);
    W(d, kSstVertexAx + 12, 0);
    W(d, kSstVertexAx + 16, 0);
    W(d, kSstVertexAx + 20, kXyOne * size);
    W(d, kSstStartR + 4 * kSstParS, 0);
    W(d, kSstStartR + 4 * kSstParT, 0);
    W(d, kSstStartR + 4 * kSstParW, 0);
    W(d, kSstDrDx + 4 * kSstParS, kStOne);
    W(d, kSstDrDx + 4 * kSstParT, 0);
    W(d, kSstDrDx + 4 * kSstParW, 0);
    W(d, kSstDrDy + 4 * kSstParS, 0);
    W(d, kSstDrDy + 4 * kSstParT, kStOne);
    W(d, kSstDrDy + 4 * kSstParW, 0);
    W(d, kSstTriangleCmd, 0);
}

// Glide sst1 sst1InitResetTmus: a textured triangle overflows the TT FIFO of the downstream TMU, then it accepts all
void reset_tmus_sst1(VoodooDev* d) {
    SstState& s = d->sst;
    static constexpr uint32_t kCleared[] = {kSstFbzColorPath, kSstFogMode,     kSstAlphaMode,    kSstFbzMode,      kSstLfbMode,     kSstFogColor,
                                            kSstZaColor,      kSstChromaKey,   kSstStipple,      kSstColor0,       kSstColor1,      kSstTextureMode,
                                            kSstTLod,         kSstTDetail,     kSstTexBaseAddr,  kSstTexBaseAddr1, kSstTexBaseAddr2, kSstTexBaseAddr38};
    for (uint32_t r : kCleared) W(d, r, 0);
    W(d, tmu_reg(0, kSstTrexInit1), s.tmuinit1[0] & ~(0xfu << 7));
    (void)idle_fbi(d);
    W(d, kSstFbzColorPath, kCpTexture);
    W(d, kSstFbzMode, 0);
    W(d, kSstVertexAx, 0);
    W(d, kSstVertexAx + 4, 0);
    W(d, kSstVertexAx + 8, 25u << 4);
    W(d, kSstVertexAx + 12, 0);
    W(d, kSstVertexAx + 16, 0);
    W(d, kSstVertexAx + 20, 25u << 4);
    W(d, kSstStartR + 4 * kSstParS, 0);
    W(d, kSstStartR + 4 * kSstParT, 0);
    W(d, kSstStartR + 4 * kSstParW, 0);
    W(d, kSstDrDx + 4 * kSstParW, 0);
    W(d, kSstDrDy + 4 * kSstParW, 0);
    W(d, tmu_reg(0, kSstDrDx + 4 * kSstParS), 69u << 18);
    W(d, tmu_reg(0, kSstDrDy + 4 * kSstParS), 69u << 18);
    W(d, tmu_reg(1, kSstDrDx + 4 * kSstParS), 0);
    W(d, tmu_reg(1, kSstDrDy + 4 * kSstParS), 0);
    W(d, kSstTriangleCmd, 0);
    W(d, kSstNopCmd, 1);
    stall(d, 25000);
    W(d, tmu_reg(0, kSstTrexInit1), s.tmuinit1[0] | 1u << 16 | 1u << 17);
    stall(d, 25100);
    W(d, tmu_reg(0, kSstTrexInit1), s.tmuinit1[0]);
    W(d, kSstFbzColorPath, 0);
    W(d, kSstFbzMode, 0);
    stall(d, 100);
}

bool reset_tmus(VoodooDev* d) {
    if (is_cvg(d)) return reset_tmus_cvg(d);
    reset_tmus_sst1(d);
    return !(R(d, kSstStatus) & kSstStTmuBusy);
}

// Glide sst1InitSetResolution: buffer offset in pages, tiles in x
void set_resolution(VoodooDev* d, uint32_t mem_offset, uint32_t tiles, bool banked) {
    SstState& s = d->sst;
    uint32_t i2 = (R(d, kSstFbiInit2) & ~kSstI2BufOffset) | mem_offset << kSstI2BufOffsetShift;
    if (banked) i2 |= kSstI2BankingCfg | kSstI2DramBanked;
    W(d, kSstFbiInit2, i2);
    uint32_t i1 = (R(d, kSstFbiInit1) & ~kSstI1TilesMask) | (tiles >> 1 & 0xfu) << kSstI1TilesShift;
    if (is_cvg(d)) i1 |= (tiles >> 5 & 1u) << kSstI1TilesMsbShift;
    W(d, kSstFbiInit1, i1);
    if (!is_cvg(d)) return;
    s.fbiinit6 = (s.fbiinit6 & ~(1u << kSstI6TilesLsbShift)) | (tiles & 1u) << kSstI6TilesLsbShift;
    W(d, kSstFbiInit6, s.fbiinit6);
}

// --- memory and TMU sensing (Glide info.c) ---

uint16_t lfb_pixel(VoodooDev* d, uint32_t x, uint32_t y) {
    const uint32_t v = R(d, kSstLfb + y * kSstLfbStride + (x & ~1u) * 2u);
    return static_cast<uint16_t>(x & 1 ? v >> 16 : v);
}

// Dithered 4x4 sums of the rendered colours 0..255 map back to the colour
struct Sums {
    gpu::Vec<int16_t> rb, g;
};

void sum4x4(VoodooDev* d, uint32_t& r, uint32_t& g, uint32_t& b) {
    W(d, kSstLfbMode, kSstLfb565);
    (void)idle(d, true);
    r = g = b = 0;
    for (uint32_t j = 0; j < 4; ++j)
        for (uint32_t i = 0; i < 4; ++i) {
            const uint16_t c = lfb_pixel(d, i, j);
            r += uint32_t{c >> 11 & 0x1fu} << 3;
            g += uint32_t{c >> 5 & 0x3fu} << 2;
            b += uint32_t{c & 0x1fu} << 3;
        }
}

bool init_sums(VoodooDev* d, Sums& t) {
    if (!t.rb.resize(0x1000) || !t.g.resize(0x1000)) return false;
    for (uint32_t i = 0; i < 0x1000; ++i) t.rb[i] = t.g[i] = -1;
    W(d, kSstFbzColorPath, kCpRgbSelC1);
    W(d, kSstFbzMode, kFbzRgbMask | kFbzDither);
    for (uint32_t c = 0; c <= 255; ++c) {
        uint32_t r, g, b;
        W(d, kSstColor1, c << 16 | c << 8 | c);
        draw_tri(d, 36);
        sum4x4(d, r, g, b);
        if (r != b || r >= 0x1000 || g >= 0x1000 || t.rb[r] >= 0 || t.g[g] >= 0) return false;
        t.rb[r] = static_cast<int16_t>(c), t.g[g] = static_cast<int16_t>(c);
    }
    return true;
}

bool undither(const Sums& t, uint32_t r, uint32_t g, uint32_t b, uint32_t& out) {
    if (r >= 0x1000 || g >= 0x1000 || b >= 0x1000 || t.rb[r] < 0 || t.g[g] < 0 || t.rb[b] < 0) return false;
    out = static_cast<uint32_t>(t.rb[r]) << 16 | static_cast<uint32_t>(t.g[g]) << 8 | static_cast<uint32_t>(t.rb[b]);
    return true;
}

// Glide getTmuConfigData: the TMUs send their configuration as texels
bool tmu_config(VoodooDev* d, const Sums& t) {
    SstState& s = d->sst;
    uint32_t r, g, b, config, rev;
    W(d, tmu_reg(0, kSstTrexInit1), s.tmuinit1[0] | kSstT1SendConfig);
    W(d, tmu_reg(1, kSstTrexInit1), s.tmuinit1[1] | kSstT1SendConfig);
    W(d, kSstFbzColorPath, kCpRgbSelTmu | kCpTexture);
    W(d, kSstTexBaseAddr, 0);
    W(d, kSstTextureMode, kTmAi88);
    W(d, kSstTLod, 0);
    draw_tri(d, 36);
    sum4x4(d, r, g, b);
    if (!undither(t, r, g, b, config)) return false;
    if (is_cvg(d)) { // the revisions of the TMUs with configuration select 5
        W(d, tmu_reg(0, kSstTrexInit1), s.tmuinit1[0] | kSstT1SendConfig | 5u << kSstT1ConfigSelShift);
        W(d, tmu_reg(1, kSstTrexInit1), s.tmuinit1[1] | kSstT1SendConfig);
        draw_tri(d, 36);
        sum4x4(d, r, g, b);
        if (!undither(t, r, g, b, rev)) return false;
        config &= ~(0x7u | 0x7u << 7 | 0x7u << 14);
        config |= ((rev & 0x7u) + 3u) | ((rev >> 8 & 0x7u) + 3u) << 7;
    }
    W(d, tmu_reg(0, kSstTrexInit1), s.tmuinit1[0]);
    W(d, tmu_reg(1, kSstTrexInit1), s.tmuinit1[1]);
    s.tmu_config = config;
    return true;
}

constexpr uint32_t kSense2 = 0x92f56eb0, kSense1 = 0xf2a916b5, kSense0 = 0xbadbeef1;

// Glide sense(): texels at 2, 1 and 0 MiB, the one at mem rendered
uint32_t sense(VoodooDev* d, uint32_t t, uint32_t mem, uint32_t init) {
    SstState& s = d->sst;
    const uint32_t tex = kSstTex + (t << 21);
    (void)idle(d, true);
    W(d, tmu_reg(t, kSstTrexInit0), init | (s.tmuinit0[t] & ~kSstT0MemMask));
    (void)idle(d, true);
    W(d, kSstTexBaseAddr, 0x200000 >> 3);
    W(d, tex, kSense2);
    W(d, kSstTexBaseAddr, 0x100000 >> 3);
    W(d, tex, kSense1);
    W(d, kSstTexBaseAddr, 0);
    W(d, tex, kSense0);
    W(d, kSstTexBaseAddr, mem >> 3);
    draw_tri(d, 4);
    (void)idle(d, true);
    const uint32_t v = R(d, kSstLfb);
    (void)idle(d, true);
    W(d, tmu_reg(t, kSstTrexInit0), s.tmuinit0[t]);
    (void)idle(d, true);
    return v;
}

uint32_t tmu_memory(VoodooDev* d, uint32_t t) {
    W(d, kSstLfbMode, kSstLfb565);
    W(d, kSstFbzMode, kFbzRgbMask);
    W(d, kSstFbzColorPath, kCpRgbSelTmu | kCpTexture);
    W(d, kSstTextureMode, kTmRgb565 | kTmReplace);
    W(d, kSstTLod, 0);
    for (uint32_t i = 0; i < t; ++i) W(d, tmu_reg(i, kSstTextureMode), 0);
    if (sense(d, t, 0x200000, 0x5000) == kSense2) return 4u << 20;
    if (sense(d, t, 0x100000, 0x2000) == kSense1) return 2u << 20;
    if (sense(d, t, 0, 0x2000) == kSense0) return 1u << 20;
    return 0;
}

// Glide fbiMemSize: depth plane pixels of 800x600 land in the upper 2 MiB
uint32_t fbi_memory(VoodooDev* d) {
    const uint32_t i0 = R(d, kSstFbiInit0), i1 = R(d, kSstFbiInit1), i2 = R(d, kSstFbiInit2);
    uint32_t size = 1u << 20;
    auto put = [d](uint32_t x, uint32_t y, uint16_t v) { w16(d->mmio, kSstLfb + y * kSstLfbStride + x * 2, v); };
    auto get = [d](uint32_t x, uint32_t y) { return r16(d->mmio, kSstLfb + y * kSstLfbStride + x * 2); };
    W(d, kSstFbiInit0, i0 & ~kSstI0MemFifo);
    W(d, kSstFbiInit2, i2 | kSstI2Refresh);
    (void)idle(d, true);
    W(d, kSstFbzColorPath, 0);
    W(d, kSstFogMode, 0);
    W(d, kSstFbzMode, kFbzRgbMask | kFbzAuxMask);
    (void)idle(d, true);
    set_resolution(d, 247, 26, true);
    (void)idle(d, true);
    W(d, kSstLfbMode, kSstLfbZZ | kSstBufAux << kSstLfbRdBufShift);
    (void)idle(d, true);
    put(128, 100, 0xdead), put(0, 0, 0), put(798, 599, 0xffff), put(200, 200, 0x55aa), put(20, 20, 0xffff), put(400, 400, 0);
    (void)idle(d, true);
    if (get(128, 100) == 0xdead && get(200, 200) == 0x55aa) {
        size = 4u << 20;
    } else {
        set_resolution(d, 150, 20, false);
        W(d, kSstLfbMode, kSstLfb565);
        (void)idle(d, true);
        put(50, 100, 0xdead), put(0, 0, 0), put(638, 479, 0xffff);
        W(d, kSstLfbMode, kSstLfb565 | kSstBufBack << kSstLfbWrBufShift);
        (void)idle(d, true);
        put(178, 436, 0xaa55), put(20, 20, 0), put(400, 400, 0xffff);
        (void)idle(d, true);
        if (get(50, 100) == 0xdead) {
            W(d, kSstLfbMode, kSstLfb565 | kSstBufBack << kSstLfbRdBufShift);
            (void)idle(d, true);
            if (get(178, 436) == 0xaa55) size = 2u << 20;
        }
    }
    W(d, kSstLfbMode, kSstLfb565);
    W(d, kSstFbiInit0, i0);
    W(d, kSstFbiInit1, i1);
    W(d, kSstFbiInit2, i2);
    (void)idle(d, true);
    return size;
}

// --- initialization ---

// Glide sst1InitRegisters
bool init_registers(VoodooDev* d) {
    SstState& s = d->sst;
    const bool cvg = is_cvg(d);
    const uint32_t ft = cvg ? 8u : d->rev == 2 ? 8u : 0xau; // SST-1: .5 or .6 micron FBI
    const uint32_t i3 = ((cvg ? kCvgFbiInit3Default : kSstFbiInit3Default) & ~(kSstI3FtClkDel | kSstI3TfFifo)) | ft << kSstI3FtClkDelShift |
                        8u << kSstI3TfFifoShift;
    cfg_wr(d, kSstCfgVclkDisable, 0);
    cfg_wr(d, kSstCfgInitEnable, kSstInitWrEn);
    cfg_wr(d, kSstCfgBusSnoop0, 0);
    cfg_wr(d, kSstCfgBusSnoop1, 0);
    stall(d, 3);
    W(d, kSstFbiInit3, i3);
    stall(d, 3);
    set_bits(d, kSstFbiInit1, kSstI1VideoReset);
    stall(d, 3);
    set_bits(d, kSstFbiInit0, kSstI0GrxReset | kSstI0FifoReset);
    (void)idle_fbi(d);
    clr_bits(d, kSstFbiInit0, kSstI0FifoReset);
    (void)idle_fbi(d);
    clr_bits(d, kSstFbiInit0, kSstI0GrxReset);
    if (!idle_fbi(d)) return false;

    W(d, kSstFbiInit0, cvg ? kCvgFbiInit0Default : kSstFbiInit0Default);
    W(d, kSstFbiInit1, kSstFbiInit1Default);
    W(d, kSstFbiInit2, kSstFbiInit2Default);
    W(d, kSstFbiInit3, i3);
    W(d, kSstFbiInit4, kSstFbiInit4Default);
    if (cvg) {
        W(d, kSstFbiInit5, kCvgFbiInit5Default);
        s.fbiinit6 = 0;
        W(d, kSstFbiInit6, s.fbiinit6);
        W(d, kSstFbiInit7, kCvgFbiInit7Default);
    }
    (void)idle_fbi(d);
    cfg_wr(d, kSstCfgInitEnable, kSstInitWrEn | kSstInitFifoWrEn);

    if (!dac_detect(d)) {
        if (d->ring) usr::KlogLine(*d->ring).s("[3dfx] ").s(d->base.name).s(": unknown DAC");
        return false;
    }
    s.tmuinit0[0] = s.tmuinit0[1] = kSstTrexInit0Default;
    s.tmuinit1[0] = s.tmuinit1[1] = kSstTrexInit1Default;
    if (!cvg)
        for (uint32_t t = 0; t < 2; ++t) {
            W(d, tmu_reg(t, kSstTrexInit0), s.tmuinit0[t]);
            (void)idle_fbi(d);
            W(d, tmu_reg(t, kSstTrexInit1), s.tmuinit1[t]);
            (void)idle_fbi(d);
        }

    // 16 MHz while the TMUs take their configuration
    if (!set_clock(d, Clk::kGfx, 16000) || (cvg && !reset_tmus(d))) return false;

    clr_bits(d, kSstFbiInit1, kSstI1PciWrWs);
    (void)idle_fbi(d);
    set_bits(d, kSstFbiInit1, kSstI1LfbRead);
    clr_bits(d, kSstFbiInit2, kSstI2SwapAlg);
    set_bits(d, kSstFbiInit4, kSstI4LfbRdAhead);
    set_bits(d, kSstFbiInit3, kSstI3AltRegmap);
    if (cvg) set_bits(d, kSstFbiInit0, kSstI0EndianSwap); // Glide sst1 leaves it off on SST-1: an FBI bug
    W(d, kSstFbiInit2, (R(d, kSstFbiInit2) & ~kSstI2RefreshCntr) | kSstI2Refresh16ms);
    (void)idle_fbi(d);
    set_bits(d, kSstFbiInit2, kSstI2Refresh);
    (void)idle_fbi(d);
    set_bits(d, kSstFbiInit2, (cvg ? 0u : kSstI2FastRas) | kSstI2RdAheadFifo | kSstI2FastRdAheadWr);
    stall(d, 1);
    (void)idle_fbi(d);
    set_resolution(d, 150, 20, false);
    (void)idle_fbi(d);
    W(d, kSstColor1, 0);
    W(d, kSstColor0, 0);
    W(d, kSstZaColor, 0);
    W(d, kSstClipLeftRight, 100);
    W(d, kSstClipLowYHighY, 100);
    W(d, kSstFbzMode, kFbzRgbMask | kFbzAuxMask);
    W(d, kSstFastfillCmd, 0);
    W(d, kSstNopCmd, 1);
    return idle_fbi(d);
}

// Glide sst1InitFillDeviceInfo: frame buffer, TMU count and memory
bool fill_device_info(VoodooDev* d) {
    SstState& s = d->sst;
    s.fb_size = fbi_memory(d);
    W(d, kSstClipLeftRight, 640);
    W(d, kSstClipLowYHighY, 480);
    Sums sums;
    if (!init_sums(d, sums) || !tmu_config(d, sums)) {
        if (d->ring) usr::KlogLine(*d->ring).s("[3dfx] ").s(d->base.name).s(": TMU configuration not readable");
        return false;
    }
    d->tmus = s.tmu_config & 1u << 6 ? 2u : 1u;
    s.tmu_size[1] = 0;
    for (uint32_t t = 0; t < d->tmus; ++t) {
        s.tmu_size[t] = tmu_memory(d, t);
        if (!s.tmu_size[t]) {
            if (d->ring) usr::KlogLine(*d->ring).s("[3dfx] ").s(d->base.name).s(": memory of TMU ").u(t).s(" not found");
            return false;
        }
    }
    return true;
}

} // namespace

// Glide sst1InitCmdFifoDirect: our ring with hole counting from dword start on; the engine is idle
void sst_fifo_install(VoodooDev* d, uint32_t start) {
    const uint32_t base = d->ring_off, rdptr = base + start * 4u, end = base + d->ring_dw * 4u - 1u;
    (void)idle(d, false);
    clr_bits(d, kSstFbiInit0, kSstI0MemFifo | kSstI0LfbMemFifo | kSstI0TexMemFifo);
    stall(d, 1);
    const uint32_t i7 = (R(d, kSstFbiInit7) & ~(kSstI7CmdFifo | kSstI7CmdFifoOffscreen | kSstI7DisableHoles | kSstI7SyncWrites | kSstI7SyncReads |
                                               kSstI7RdFetch | kSstI7PciTimeout)) |
                        kSstI7SyncWrites | kSstI7SyncReads | 0x10u << kSstI7RdFetchShift | 127u << kSstI7PciTimeoutShift;
    W(d, kSstFbiInit7, i7);
    stall(d, 1);
    const uint32_t ie = cfg_rd(d, kSstCfgInitEnable);
    cfg_wr(d, kSstCfgInitEnable, (ie & ~(kSstInitWrEn | kSstInitFifoWrEn)) | kSstInitWrEn);
    W(d, kSstFifoBaseAddr, (end >> 12) << 16 | base >> 12);
    stall(d, 1);
    W(d, kSstFifoRdPtr, rdptr);
    stall(d, 1);
    W(d, kSstFifoAMin, rdptr - 4u);
    stall(d, 1);
    W(d, kSstFifoAMax, rdptr - 4u);
    stall(d, 1);
    W(d, kSstFifoDepth, 0);
    stall(d, 1);
    W(d, kSstFifoHoles, 0);
    stall(d, 1);
    (void)idle(d, false);
    W(d, kSstFbiInit7, i7 | kSstI7CmdFifo | kSstI7CmdFifoOffscreen);
    stall(d, 1);
    cfg_wr(d, kSstCfgInitEnable, ie | kSstInitWrEn | kSstInitFifoWrEn);
    d->last_rdptr = rdptr;
    d->fifo_installed = true;
    d->sst.lfbmode = ~0u;
}

// Glide sst1InitCmdFifo(FXFALSE): back to the register address map
void sst_fifo_off(VoodooDev* d) {
    if (!is_cvg(d) || !(R(d, kSstFbiInit7) & kSstI7CmdFifo)) return;
    (void)idle(d, false);
    clr_bits(d, kSstFbiInit7, kSstI7CmdFifo);
    set_bits(d, kSstFbiInit0, kSstI0GrxReset);
    stall(d, 3);
    clr_bits(d, kSstFbiInit0, kSstI0GrxReset);
    d->fifo_installed = false;
}

// Lockup recovery: the command FIFO off, the registers and the current mode programmed anew (tdfx_cvg_reset)
bool sst_reset(VoodooDev* d) {
    if (is_cvg(d)) {
        clr_bits(d, kSstFbiInit7, kSstI7CmdFifo);
        stall(d, 3);
    }
    d->fifo_installed = false, d->sst.direct = SstDirect{};
    const modes::ModeTiming m = d->sst.mode;
    return sst_apply_mode(d, m.hdisplay ? &m : nullptr);
}

// sstfb sst_calc_pll: Fout = Fref * (M + 2) / (2^P * (N + 2)); the frequency it gets, or -1
int32_t sst_calc_pll(uint32_t khz, uint32_t& m_out, uint32_t& n_out, uint32_t& p_out) {
    const int32_t freq = static_cast<int32_t>(khz), fref = static_cast<int32_t>(kDacRefKhz);
    int32_t p = 3, best_err = freq, best_n = -1, best_m = -1;
    while (p >= 0 && (1 << p) * freq > static_cast<int32_t>(kDacVcoMax)) --p;
    if (p < 0 || freq <= 0) return -1;
    for (int32_t n = 1; n < 32; ++n) {
        const int32_t m2 = (2 * freq * (1 << p) * (n + 2)) / fref - 4;
        const int32_t m = m2 % 2 ? m2 / 2 + 1 : m2 / 2;
        if (m >= 128) break;
        const int32_t fout = (fref * (m + 2)) / ((1 << p) * (n + 2)), err = fout > freq ? fout - freq : freq - fout;
        if (err < best_err && m > 0) {
            best_n = n, best_m = m, best_err = err;
            if (200 * best_err < freq) break;
        }
    }
    if (best_n < 0) return -1;
    m_out = static_cast<uint32_t>(best_m), n_out = static_cast<uint32_t>(best_n), p_out = static_cast<uint32_t>(p);
    return (fref * (best_m + 2)) / ((1 << p) * (best_n + 2));
}

bool sst_idle(VoodooDev* d) {
    if (d->fifo_installed && (R(d, kSstFifoDepth) & 0xffff)) return false; // pending words of our FIFO
    for (int i = 0; i < 3; ++i)
        if (R(d, kSstStatus) & kSstStBusy) return false;
    return true;
}

// Glide: 32x32 tiles, an even number in x; one buffer per offset
uint32_t sst_tiles(uint32_t width) { return (width + 63u) / 64u * 2u; }
uint32_t sst_mem_offset(uint32_t width, uint32_t height) { return sst_tiles(width) * ((height + 31u) / 32u) / 2u; }

// The limits of the mode ioctl of the kernel driver; SST-1 has 10 bit dimensions (sstfb)
bool sst_mode_fits(const VoodooDev* d, const modes::ModeTiming& m) {
    const uint32_t hsync = m.hsync_end - m.hsync_start;
    const uint32_t max_w = is_cvg(d) ? 2048 : 1024;
    if (m.hdisplay < 64 || m.hdisplay > max_w || m.vdisplay < 32 || m.vdisplay >= 1024 || m.hsync_start < m.hdisplay ||
        m.hsync_end <= m.hsync_start || m.htotal <= m.hsync_end + 2 || m.vsync_start < m.vdisplay || m.vsync_end <= m.vsync_start ||
        m.vtotal <= m.vsync_end || hsync > (is_cvg(d) ? 256u : 128u) || m.htotal > 2048 || m.vtotal >= 4096 ||
        uint32_t{m.htotal} - m.hsync_end - 2u >= (is_cvg(d) ? 512u : 256u) || uint32_t{m.vtotal} - m.vsync_end >= (is_cvg(d) ? 512u : 256u) ||
        m.clock > d->max_clock || (m.flags & modes::kModeInterlace))
        return false;
    const uint32_t reserve = is_cvg(d) ? kRingMin : 0u;
    return d->sst.fb_size > reserve && 3u * sst_mem_offset(m.hdisplay, m.vdisplay) <= (d->sst.fb_size - reserve) >> 12;
}

// Glide sst1InitVgaPassCtrl: the pass through relay and blanking
void sst_relay(VoodooDev* d, bool voodoo) {
    if (voodoo) {
        set_bits(d, kSstFbiInit0, kSstI0VgaPass);
        clr_bits(d, kSstFbiInit1, kSstI1Blank);
    } else {
        clr_bits(d, kSstFbiInit0, kSstI0VgaPass);
        set_bits(d, kSstFbiInit1, kSstI1Blank);
    }
    d->sst.relay = voodoo;
}

// One write through the PCI FIFO once it has room; a full FIFO beyond the idle loops drops it, the engine counts as
// locked up then (sst1_poll)
void direct_w(VoodooDev* d, uint32_t off, uint32_t v) {
    SstDirect& x = d->sst.direct;
    for (uint32_t i = 0; !x.free; ++i) {
        if (i > kIdleLoops) return;
        x.free = R(d, kSstStatus) & kSstStFifoFree;
    }
    --x.free;
    W(d, off, v);
}

// Voodoo Graphics has no command FIFO: packets 1, 4 and 5 (texture port, all bytes) in the Voodoo2 format (spec 11.3)
// become register writes at the chip field of the address and texture port writes
void sst_direct_put(VoodooDev* d, uint32_t v) {
    SstDirect& x = d->sst.direct;
    if (!x.left) {
        x.kind = v & 7u, x.reg = v >> 3 & 0xffu, x.chip = v >> 11 & 15u;
        if (x.kind == kPkt1) {
            x.left = v >> 16, x.inc = v & kPkt1Inc;
        } else if (x.kind == kPkt4) {
            x.mask = v >> 15 & 0x3fffu, x.left = static_cast<uint32_t>(__builtin_popcount(x.mask));
        } else if (x.kind == kCvgPkt5 && (v & 3u << 30) == kCvgPkt5Tex && !(v >> 22 & 0xffu)) {
            x.left = (v >> kCvgPkt5WordsShift & 0x7ffffu) + 1u, x.base = true;
        } else if (d->ring) {
            usr::KlogLine(*d->ring).s("[3dfx] Voodoo Graphics: packet ").x(v).s(" without a direct form");
        }
        return;
    }
    --x.left;
    if (x.kind == kPkt1) {
        direct_w(d, x.chip << 10 | x.reg << 2, v);
        x.reg += x.inc ? 1u : 0u;
    } else if (x.kind == kPkt4) {
        direct_w(d, x.chip << 10 | (x.reg + static_cast<uint32_t>(__builtin_ctz(x.mask))) << 2, v);
        x.mask &= x.mask - 1u;
    } else if (x.base) {
        x.addr = v & 0x7ffffcu, x.base = false;
    } else {
        direct_w(d, kSstTex + x.addr, v);
        x.addr += 4u;
    }
}

// A client shows or draws: the monitor to the Voodoo
void sst_relay_take(VoodooDev* d) {
    if (!d->sst.relay && d->sst.mode.hdisplay && !d->base.hw_lost) sst_relay(d, true);
}

// The client gave the screen back, closed or exited: the monitor to the VGA card, unless the Voodoo has the console
void sst_relay_release(VoodooDev* d) {
    if (d->sst.relay && !d->sst.console) sst_relay(d, false);
}

// The lfbMode of CPU access; through the command FIFO when it runs
void sst_lfb_mode(VoodooDev* d, uint32_t mode, bool wait) {
    if (d->sst.lfbmode == mode) return;
    if (d->fifo_installed) { // direct writes are dropped then (spec 11.2)
        const uint32_t c[2] = {pkt1(kSstLfbMode / 4u, 1, kChipFbi), mode};
        if (!ring_begin(d, Engine::k2d, 2)) return;
        ring_write(d, c, 2);
        if (wait) vd_wait_idle(&d->base);
    } else {
        direct_w(d, kSstLfbMode, mode);
        if (wait) (void)idle(d, false); // the LFB does not wait for the PCI FIFO (Glide grLfbLock idles)
    }
    d->sst.lfbmode = mode;
}

// lfbMode and fbzMode name buffers by role, which swapbufferCMD exchanges; the aux buffer keeps its own
uint32_t sst_role(const VoodooDev* d, uint32_t buf) { return buf == 2 ? kSstBufAux : buf == d->sst.front ? kSstBufFront : kSstBufBack; }

// The CPU reads and writes colour buffer buf through the LFB
void sst_lfb_view(VoodooDev* d, uint32_t buf, bool wait) {
    const uint32_t r = sst_role(d, buf);
    sst_lfb_mode(d, kSstLfb565 | r << kSstLfbWrBufShift | r << kSstLfbRdBufShift, wait);
}

// A mode with the engine stopped: the register init of Glide, then sst1InitVideoBuffers. nullptr blanks and hands the
// monitor back to the VGA card.
bool sst_apply_mode(VoodooDev* d, const modes::ModeTiming* mp) {
    SstState& s = d->sst;
    const bool cvg = is_cvg(d), held = s.relay;
    sst_fifo_off(d);
    sst_relay(d, false);
    set_bits(d, kSstFbiInit1, kSstI1VideoReset);
    cfg_wr(d, kSstCfgVclkDisable, 0);
    s.mode = modes::ModeTiming{};
    s.lfbmode = ~0u;
    if (!mp) return true;
    const modes::ModeTiming& m = *mp;
    const uint32_t hsync = m.hsync_end - m.hsync_start, vsync = m.vsync_end - m.vsync_start;
    const uint32_t tiles = sst_tiles(m.hdisplay), mem_offset = sst_mem_offset(m.hdisplay, m.vdisplay);

    // Glide re-initializes all registers before the video buffers of a new mode (grSstWinOpen)
    if (!init_registers(d)) return false;
    clr_bits(d, kSstFbiInit0, kSstI0LfbMemFifo | kSstI0TexMemFifo);
    if (cvg) W(d, kSstFifoDepth, 0), W(d, kSstFifoHoles, 0);
    set_bits(d, kSstFbiInit1, kSstI1VideoReset);

    // Glide sst1InitVideoBuffers: 2 colour buffers and 1 aux buffer, 16 bpp video
    W(d, kSstHSync, (m.htotal - hsync - 1u) << 16 | (hsync - 1u));
    W(d, kSstVSync, (m.vtotal - vsync) << 16 | vsync);
    W(d, kSstBackPorch, (m.vtotal - m.vsync_end) << 16 | (m.htotal - m.hsync_end - 2u));
    W(d, kSstVideoDimensions, uint32_t{m.vdisplay} << 16 | (m.hdisplay - 1u));
    set_resolution(d, mem_offset, tiles, s.fb_size == (4u << 20));
    const uint32_t grx = cvg ? s.grxclk : 50;
    W(d, kSstFbiInit3, (R(d, kSstFbiInit3) & ~kSstI3Vfifo) | ((m.hdisplay <= 640 ? 25u : 23u) - (grx && grx < 45 ? 4u : 0u)) << kSstI3VfifoShift);
    (void)idle_fbi(d);
    W(d, kSstFbiInit3, (R(d, kSstFbiInit3) & ~kSstI3YOrigin) | (m.vdisplay - 1u) << kSstI3YOriginShift);
    (void)idle_fbi(d);
    clr_bits(d, kSstFbiInit4, 0x3ffu << kSstI4MemFifoRowBaseShift | 0x3ffu << kSstI4MemFifoRowRollShift | 0x3fu << kSstI4MemFifoLwmShift);
    set_bits(d, kSstFbiInit4, ((s.fb_size >> 12) - 1u) << kSstI4MemFifoRowRollShift);
    (void)idle_fbi(d);
    if (cvg) clr_bits(d, kSstFbiInit5, kSstI5BufAlloc);
    set_bits(d, kSstFbiInit4, (3u * mem_offset) << kSstI4MemFifoRowBaseShift | 23u << kSstI4MemFifoLwmShift);
    (void)idle_fbi(d);
    W(d, kSstFbiInit0, (R(d, kSstFbiInit0) & ~kSstI0PciLwm) | 13u << kSstI0PciLwmShift);
    (void)idle_fbi(d);
    // SST-1: no input delay, the output delay of the .5 micron FBI (Glide video.c)
    const uint32_t del = cvg ? 1u << kSstI1VclkInDelShift : d->rev == 2 ? 2u << kSstI1VclkOutDelShift : 0u;
    W(d, kSstFbiInit1, (R(d, kSstFbiInit1) & ~kSstI1VideoMask) | kSstI1DataOe | kSstI1BlankOe | kSstI1HvSyncOe | kSstI1DclkOe | kSstI1VclkSel | del);
    (void)idle_fbi(d);
    if (cvg) {
        uint32_t i5 = R(d, kSstFbiInit5) & ~(kSstI5HSyncHigh | kSstI5VSyncHigh);
        if (m.flags & modes::kModePHSync) i5 |= kSstI5HSyncHigh;
        if (m.flags & modes::kModePVSync) i5 |= kSstI5VSyncHigh;
        W(d, kSstFbiInit5, i5);
    }

    // Clock delays of the generic board, the graphics clock once
    uint32_t ft = 4, tf = 6;
    if (!cvg) { // Glide video.c by FBI and TMU revision, at 50 MHz
        const uint32_t trev = s.tmu_config & 7u;
        ft = d->rev == 2 ? 0x5 : 0xa;
        tf = trev == 1 ? (d->rev == 2 ? 0x5 : 0x6) : 0xf;
    }
    W(d, kSstFbiInit3, (R(d, kSstFbiInit3) & ~kSstI3FtClkDel) | ft << kSstI3FtClkDelShift);
    (void)idle_fbi(d);
    for (uint32_t t = 0; t < 2; ++t) s.tmuinit1[t] = (s.tmuinit1[t] & ~kSstT1TfClkDel) | tf << kSstT1TfClkDelShift;
    bool ok = true;
    if (cvg) {
        ok = reset_tmus(d);
        if (ok) {
            // Glide sst1InitCalcGrxClk, after the 16 MHz of the register init
            const uint32_t mhz = d->tmus == 1 && s.fb_size == (2u << 20) && s.tmu_size[0] == (2u << 20) ? 83u : 50u + (R(d, kSstFbiInit7) >> 2 & 0x3fu);
            ok = set_clock(d, Clk::kGfx, mhz * 1000u) && reset_tmus(d);
            if (ok) s.grxclk = mhz;
        }
    } else {
        for (uint32_t t = 0; t < 2; ++t) {
            W(d, tmu_reg(t, kSstTrexInit1), s.tmuinit1[t]);
            stall(d, 100);
        }
        ok = set_clock(d, Clk::kGfx, 50000) && reset_tmus(d);
        if (ok) s.grxclk = 50;
    }
    if (!ok) return false;
    dac_16bpp(d);
    if (!set_clock(d, Clk::kVideo, m.clock)) return false;
    stall(d, 200000);
    clr_bits(d, kSstFbiInit1, kSstI1VideoReset);
    (void)idle_fbi(d);
    set_bits(d, kSstFbiInit2, kSstI2Refresh);
    (void)idle_fbi(d);
    cfg_wr(d, kSstCfgVclkEnable, 0);
    if (s.console || held) sst_relay(d, true);

    // Glide sst1InitGammaRGB: with the video unit running
    for (uint32_t i = 0; i < kSstGammaSize; ++i) W(d, kSstClutData, i << kSstClutIndexShift | s.gamma[i]);
    (void)idle_fbi(d);

    // The buffers cleared: the blitter's SGRAM fill on Voodoo2 within its 9 bit page numbers, else fast fills of both
    // colour buffers and aux
    if (cvg && 3u * mem_offset <= 512u) {
        W(d, kCvgBltColor, 0);
        W(d, kCvgBltDstXY, 0);
        W(d, kCvgBltSize, (3u * mem_offset - 1u) << 16 | 511u);
        W(d, kCvgBltCommand, kCvgBltSgramFill | kCvgBltGo);
    } else {
        W(d, kSstColor1, 0);
        W(d, kSstColor0, 0);
        W(d, kSstZaColor, 0);
        W(d, kSstClipLeftRight, m.hdisplay);
        W(d, kSstClipLowYHighY, m.vdisplay);
        W(d, kSstFbzMode, kFbzRgbMask | kFbzAuxMask);
        W(d, kSstFastfillCmd, 0);
        W(d, kSstFbzMode, kFbzRgbMask | kSstBufBack << kSstFbzDrawShift);
        W(d, kSstFastfillCmd, 0);
        W(d, kSstNopCmd, 1);
    }
    ok = idle(d, true);
    sst_lfb_mode(d, kSstLfb565);
    s.tiles = tiles, s.mem_offset = mem_offset, s.front = 0, s.mode = m;
    if (cvg) { // the command FIFO in what the buffers leave at the top, the ring starts anew
        const uint32_t ring = (s.fb_size - 3u * mem_offset * 4096u) < kCvgFifoMax ? s.fb_size - 3u * mem_offset * 4096u : kCvgFifoMax;
        d->ring_off = s.fb_size - ring, d->ring_dw = ring / 4u;
        d->wptr = d->batch_start = d->batch_ndw = 0;
    }
    if (d->ring)
        usr::KlogLine(*d->ring).s("[3dfx] ").s(d->base.name).s(" mode ").u(m.hdisplay).s("x").u(m.vdisplay).s(", ").u(m.clock).s(" kHz, graphics clock ").u(s.grxclk).s(" MHz");
    return ok;
}

// Glide sst1InitRegisters and sst1InitFillDeviceInfo; the memory and the TMUs it finds, no mode yet
bool sst_init(VoodooDev* d) {
    SstState& s = d->sst;
    for (uint32_t i = 0; i < kSstGammaSize; ++i) s.gamma[i] = (i * 8u < 255u ? i * 8u : 255u) * 0x010101u; // linear
    if (!init_registers(d) || !fill_device_info(d)) {
        if (d->ring) usr::KlogLine(*d->ring).s("[3dfx] ").s(d->base.name).s(" initialization failed, status ").x(R(d, kSstStatus));
        return false;
    }
    // The memory FIFO conflicts with the command FIFO; counters of an earlier session are dropped
    clr_bits(d, kSstFbiInit0, kSstI0LfbMemFifo | kSstI0TexMemFifo);
    if (is_cvg(d)) W(d, kSstFifoDepth, 0), W(d, kSstFifoHoles, 0);
    static constexpr uint32_t kVideo[] = {kSstVRetrace, kSstBackPorch, kSstVideoDimensions, kSstHSync, kSstVSync};
    for (uint32_t r : kVideo) W(d, r, 0);
    (void)idle_fbi(d);
    s.lfbmode = ~0u;
    return true;
}

// Back to the VGA card, the video unit stopped (tdfx_cvg_fini)
void sst_shutdown(VoodooDev* d) {
    sst_fifo_off(d);
    sst_relay(d, false);
    set_bits(d, kSstFbiInit1, kSstI1VideoReset);
    cfg_wr(d, kSstCfgVclkDisable, 0);
    d->sst.mode = modes::ModeTiming{};
}

} // namespace fb::voodoo
