// matrox-mga: the TI TVP3026 RAMDAC of the Millennium (2064W) and Millennium II (2164W): pixel, loop and memory PLLs,
// modes at 8, 15, 16 and 32 bpp, palette, the 64x64 cursor and DDC. Register values of xf86-video-mga 2.1.0
// mga_dac3026.c and Linux matroxfb_Ti3026.c, the CRTC and options of the 2164W manual; no TVP3026 manual is at hand.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "mga_internal.h"
#include "common/pci_client.h"

namespace fb::mga {

namespace {

constexpr uintptr_t kTvpCurColAddr = 0x3C04, kTvpCurColData = 0x3C05, kTvpCurRam = 0x3C0B;
constexpr uint8_t kTvpRev = 0x01, kTvpCurCtl = 0x06, kTvpLatch = 0x0F, kTvpTrueColor = 0x18, kTvpMux = 0x19, kTvpClk = 0x1A;
constexpr uint8_t kTvpPalPage = 0x1C, kTvpGenCtl = 0x1D, kTvpMisc = 0x1E, kTvpPllAddr = 0x2C, kTvpPixPll = 0x2D, kTvpMemPll = 0x2E;
constexpr uint8_t kTvpLoopPll = 0x2F, kTvpColKey = 0x30, kTvpColKeyCtl = 0x38, kTvpMemPllCtl = 0x39, kTvpSense = 0x3A, kTvpId = 0x3F;
constexpr uint8_t kTvpDdcSda = 1u << 2, kTvpDdcScl = 1u << 4; // GENIO (mga_dac3026.c:960-961, i2c-matroxfb.c:27-28)
constexpr uint8_t kPllLocked = 0x40;
constexpr uint32_t kOption = 0x40, kOptionInterleave = 1u << 12, kOptionRfhcnt = 0xFu << 16;

// PLL N, M and P as the registers take them: 65 - N, 65 - M, P
struct TvpPll {
    uint8_t n, m, p;
};

uint8_t r_tvp(uintptr_t mmio, uint8_t i) { return r_dac(mmio, i); }
void w_tvp(uintptr_t mmio, uint8_t i, uint8_t v) { w_dac(mmio, i, v); }

bool pll_locked(uintptr_t mmio, uint8_t data) {
    w_tvp(mmio, kTvpPllAddr, 0x3F);
    const uint64_t start = mga_now_us();
    do {
        if (r_tvp(mmio, data) & kPllLocked) return true;
        mga_udelay(10u);
    } while (mga_now_us() - start < 200000u); // Linux: the Millennium PLL locks within 0.15 s
    return false;
}

// The output of a setting in kHz
uint32_t pll_khz(const TvpPll& s) { return static_cast<uint32_t>(uint64_t{kTvpVcoRefHz} * (65u - s.m) / ((65u - s.n) * 1000u) >> s.p); }

// The bytes of a pixel at depth as the BppShift of the X driver, one more on a 32-bit memory bus
uint32_t bpp_shift(const MgaDev* m, uint32_t depth) { return (depth == 8 ? 0u : depth <= 16 ? 1u : 2u) + (m->interleave ? 0u : 1u); }

uint32_t screen_pitch(const MgaDev* m, uint32_t width) {
    for (const uint16_t* p = m->info->pitches; *p; ++p)
        if (*p >= width) return *p;
    return 0;
}

} // namespace

// VCO = 8 * 14.31818 MHz * (65 - M) / (65 - N) from 110 to 220 MHz, divided by 2^P; 65 - N from 3 to 25 and 65 - M to 64 as
// the X driver (mga_dac3026.c:188-264 MGATi3026CalcClock), Linux swaps the ranges (matroxfb_Ti3026.c:546-551). The closest
// within 2 %: near a VCO of 110 MHz the steps are coarse, the X driver takes the closest whatever its error.
bool mga_tvp_pll(uint32_t khz, uint8_t& n, uint8_t& m, uint8_t& p) {
    uint64_t best = ~uint64_t{0};
    for (uint32_t post = 0; post < 4u; ++post)
        for (uint32_t nd = 3; nd <= 25u; ++nd)
            for (uint32_t md = 3; md <= 64u; ++md) {
                const uint64_t vco = uint64_t{kTvpVcoRefHz} * md / nd;
                if (vco < 110000000u || vco > 220000000u) continue;
                const uint64_t out = vco >> post, want = uint64_t{khz} * 1000u, d = out > want ? out - want : want - out;
                if (d < best) best = d, n = static_cast<uint8_t>(65u - nd), m = static_cast<uint8_t>(65u - md), p = static_cast<uint8_t>(post);
            }
    return best <= uint64_t{khz} * 20u;
}

// Loop PLL of the pixel bus: N:M = (4 * bus bits / bpp):4, P and the divider Q after it so that the VCO stays in range
// (mga_dac3026.c:366-475 MGATi3026SetPCLK); bus 64 bits interleaved, else 32
void mga_tvp_loop(uint32_t pix_khz, uint32_t shift, uint8_t& n, uint8_t& m, uint8_t& p, uint8_t& q) {
    const uint32_t ln = 32u >> shift, z = 2750u * ln * 1000u / (pix_khz ? pix_khz : 1u); // 100 * z
    n = static_cast<uint8_t>((65u - ln) | 0xC0u), m = 65u - 4u;
    p = static_cast<uint8_t>((z <= 200u ? 0u : z <= 400u ? 1u : z <= 800u ? 2u : 3u) | 0xF0u);
    q = static_cast<uint8_t>(z > 1600u ? z / 1600u : 0u);
}

// mgamode, the scale of the pixel bus and the video delay of the memory size (2164W manual CRTCEXT3)
uint8_t mga_tvp_crtcext3(const MgaDev* m, uint32_t depth) {
    const size_t v = m->base.vram_bytes;
    return static_cast<uint8_t>(0x80u | ((1u << bpp_shift(m, depth)) - 1u) | (v < (4u << 20) ? 0x08u : v > (4u << 20) ? 0x10u : 0u));
}

bool mga_tvp_mode_ok(const MgaDev* m, const modes::ModeTiming& t, uint32_t depth) {
    if ((t.flags & modes::kModeInterlace) || !(m->base.depths & depth_bit(depth)) || !t.hdisplay || !t.vdisplay) return false;
    if ((t.hdisplay | t.hsync_start | t.hsync_end | t.htotal) % 8u || t.htotal > 4096u || t.vdisplay > 2048u || t.vtotal > 4096u) return false;
    const uint32_t pitch = screen_pitch(m, t.hdisplay);
    if (!pitch || uint64_t{pitch} * (depth_bpp(depth) / 8u) * t.vdisplay > m->base.vram_bytes) return false;
    uint8_t n, mm, p;
    return t.clock <= m->info->max_pixclk && mga_tvp_pll(t.clock, n, mm, p);
}

// Start address in units of 8 bytes interleaved, else 4, 20 bits of it (mga_driver.c:3555-3556 MGAAdjustFrame)
bool mga_tvp_startadd(MgaDev* m, uint32_t vram_off) {
    const uint32_t unit = m->interleave ? 8u : 4u, sa = vram_off / unit;
    if (vram_off % unit || sa > 0xFFFFFu) return false;
    const uintptr_t mmio = m->mmio;
    w_crtc(mmio, 0x0C, static_cast<uint8_t>(sa >> 8));
    w_crtc(mmio, 0x0D, static_cast<uint8_t>(sa));
    w_ecrt(mmio, 0x00, static_cast<uint8_t>((r_ecrt(mmio, 0x00) & 0xF0u) | (sa >> 16)));
    return true;
}

// OPTION rfhcnt for a refresh each 33.2 us at the memory clock with nogscale: the 2164W manual's rule, on the 2064W steps
// of 128 clocks from 64 (matroxfb_Ti3026.c:506-515)
uint32_t mga_tvp_rfhcnt(const MgaDev* m, uint32_t mclk_khz) {
    const uint32_t clocks = mclk_khz * 332u / 10000u;
    if (m->chipset == MgaChipset::kStorm2064) return clocks < 64u ? 0u : fm::min((clocks - 64u) / 128u, 15u);
    uint32_t r = 15;
    while (r > 1u && (r >> 1) * 512u + (r & 1u) * 64u + 1u > clocks) --r;
    return r;
}

// The memory clock: kept when a BIOS left it locked from 40 to 70 MHz, else 50 MHz as the X driver's default
// (mga_dac3026.c:1084-1087), the pixel PLL on the MCLK pin meanwhile (mga_dac3026.c:266-364 MGATi3026SetMCLK); the
// refresh count after it
void mga_tvp_mclk(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    TvpPll cur;
    w_tvp(mmio, kTvpPllAddr, 0x00), cur.n = r_tvp(mmio, kTvpMemPll) & 0x3Fu;
    w_tvp(mmio, kTvpPllAddr, 0x15), cur.m = r_tvp(mmio, kTvpMemPll) & 0x3Fu;
    w_tvp(mmio, kTvpPllAddr, 0x2A);
    const uint8_t pr = r_tvp(mmio, kTvpMemPll);
    cur.p = pr & 3u;
    w_tvp(mmio, kTvpPllAddr, 0x3F);
    const uint64_t vco = cur.n <= 62u ? uint64_t{kTvpVcoRefHz} * (65u - cur.m) / (65u - cur.n) : 0u;
    const bool locked = (pr & 0x80u) && (r_tvp(mmio, kTvpMemPll) & kPllLocked) && vco >= 110000000u && vco <= 220000000u;
    m->mclk_khz = locked ? pll_khz(cur) : 0u;
    if (m->mclk_khz >= 40000u && m->mclk_khz <= 70000u) return;

    TvpPll mc{}, pix{};
    if (!mga_tvp_pll(50000u, mc.n, mc.m, mc.p)) return;
    const uint8_t seq0 = r_seq(mmio, 0x00), seq1 = r_seq(mmio, 0x01);
    w_seq(mmio, 0x01, static_cast<uint8_t>(seq1 | 0x20u)), w_seq(mmio, 0x00, 0x01u); // the pixel PLL changes with the screen off
    w_tvp(mmio, kTvpPllAddr, 0xFC), pix.n = r_tvp(mmio, kTvpPixPll);
    w_tvp(mmio, kTvpPllAddr, 0xFD), pix.m = r_tvp(mmio, kTvpPixPll);
    w_tvp(mmio, kTvpPllAddr, 0xFE), pix.p = r_tvp(mmio, kTvpPixPll);
    w_tvp(mmio, kTvpPllAddr, 0xFE), w_tvp(mmio, kTvpPixPll, 0x00);
    w_tvp(mmio, kTvpPllAddr, 0xFC);
    w_tvp(mmio, kTvpPixPll, static_cast<uint8_t>(mc.n | 0xC0u)), w_tvp(mmio, kTvpPixPll, mc.m), w_tvp(mmio, kTvpPixPll, static_cast<uint8_t>(mc.p | 0xB0u));
    (void)pll_locked(mmio, kTvpPixPll);
    const uint8_t ctl = r_tvp(mmio, kTvpMemPllCtl) & 0xE7u;
    w_tvp(mmio, kTvpMemPllCtl, ctl), w_tvp(mmio, kTvpMemPllCtl, ctl | 0x08u);
    w_tvp(mmio, kTvpPllAddr, 0xFB), w_tvp(mmio, kTvpMemPll, 0x00);
    w_tvp(mmio, kTvpPllAddr, 0xF3);
    w_tvp(mmio, kTvpMemPll, static_cast<uint8_t>(mc.n | 0xC0u)), w_tvp(mmio, kTvpMemPll, mc.m), w_tvp(mmio, kTvpMemPll, static_cast<uint8_t>(mc.p | 0xB0u));
    const bool ok = pll_locked(mmio, kTvpMemPll);
    w_tvp(mmio, kTvpMemPllCtl, ctl | 0x10u), w_tvp(mmio, kTvpMemPllCtl, ctl | 0x18u);
    w_tvp(mmio, kTvpPllAddr, 0xFE), w_tvp(mmio, kTvpPixPll, 0x00);
    w_tvp(mmio, kTvpPllAddr, 0xFC), w_tvp(mmio, kTvpPixPll, pix.n), w_tvp(mmio, kTvpPixPll, pix.m), w_tvp(mmio, kTvpPixPll, pix.p);
    (void)pll_locked(mmio, kTvpPixPll);
    w_seq(mmio, 0x00, seq0), w_seq(mmio, 0x01, seq1);
    m->mclk_khz = ok ? pll_khz(mc) : 0u;
    if (!ok || !m->ring) return;
    (void)mga_cfg_write(m->ring, m->bdf, kOption, mga_tvp_rfhcnt(m, m->mclk_khz) << 16 | 1u << 21, kOptionRfhcnt | 1u << 21);
}

// The mode: PLLs stopped, CRTC, both PLLs and the DAC in the order of MGA3026Restore (mga_dac3026.c:716-803)
bool mga_tvp_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    modes::ModeTiming t;
    TvpPll pix{};
    if (!mga_pick_mode(m, width, height, depth, mga_tvp_mode_ok, t) || !mga_tvp_pll(t.clock, pix.n, pix.m, pix.p)) return false;
    const uint32_t cpp = depth_bpp(depth) / 8u, pitch_px = screen_pitch(m, width), shift = bpp_shift(m, depth);
    uint8_t ln, lm, lp, lq;
    mga_tvp_loop(pll_khz(pix), shift, ln, lm, lp, lq);
    const uintptr_t mmio = m->mmio;
    mga_wait_idle(self);

    // screen off, sequencer in reset (vgaHWProtect)
    w_seq(mmio, 0x01, 0x21u);
    w_seq(mmio, 0x00, 0x01u);
    w_seq(mmio, 0x02, 0x0Fu), w_seq(mmio, 0x03, 0x00u), w_seq(mmio, 0x04, 0x0Eu);
    w_crtc(mmio, 0x11, static_cast<uint8_t>(r_crtc(mmio, 0x11) & ~0x80u));
    w_ecrt(mmio, 0x03, mga_tvp_crtcext3(m, depth));
    mga_graphics_mode(m);
    mga_crtc_regs(mmio, t.hdisplay, t.hsync_start, t.hsync_end, t.htotal, t.vdisplay, t.vsync_start, t.vsync_end, t.vtotal, false);
    const uint32_t wd = pitch_px >> (4u - shift);
    w_crtc(mmio, 0x13, static_cast<uint8_t>(wd));
    w_ecrt(mmio, 0x00, static_cast<uint8_t>((wd >> 4) & 0x30u));
    (void)mga_tvp_startadd(m, 0u);
    // vgaHWInit's 0x23, syncs through XGENCTRL with both negative at the chip, the TVP3026 PLL as clock (mga_dac3026.c:639-646, 683)
    w8(mmio, kMgaMiscOut, 0xEFu);

    // registers of matroxfb_Ti3026.c:271-285 and 384-419 by depth, the X driver's blue key for its cursor (mga_dac3026.c:83-92)
    const uint8_t latch = depth == 8 ? 0x06u : 0x07u;
    const uint8_t truecolor = depth == 8 ? 0x80u : depth == 15 ? 0x04u : depth == 16 ? 0x05u : 0x06u;
    const uint8_t mux = static_cast<uint8_t>((m->interleave ? 0x04u : 0x03u) | (depth == 8 ? 0x48u : depth <= 16 ? 0x50u : 0x58u));
    const uint8_t clk = depth == 8 ? 0x25u : depth <= 16 ? 0x15u : 0x05u, misc = depth == 8 ? 0x0Cu : 0x2Cu;
    const uint8_t gen = static_cast<uint8_t>((t.flags & modes::kModePHSync ? 0x01u : 0u) | (t.flags & modes::kModePVSync ? 0x02u : 0u));
    const uint8_t memctl = static_cast<uint8_t>(lq | 0x38u);

    w_tvp(mmio, kTvpClk, clk);
    w_tvp(mmio, kTvpPllAddr, 0x2A), w_tvp(mmio, kTvpLoopPll, 0x00), w_tvp(mmio, kTvpPixPll, 0x00);
    w_tvp(mmio, kTvpPllAddr, 0x00);
    w_tvp(mmio, kTvpPixPll, static_cast<uint8_t>(pix.n | 0xC0u)), w_tvp(mmio, kTvpPixPll, pix.m), w_tvp(mmio, kTvpPixPll, static_cast<uint8_t>(pix.p | 0xB0u));
    const bool pix_ok = pll_locked(mmio, kTvpPixPll);
    w_tvp(mmio, kTvpMemPllCtl, memctl);
    w_tvp(mmio, kTvpPllAddr, 0x00), w_tvp(mmio, kTvpLoopPll, ln), w_tvp(mmio, kTvpLoopPll, lm), w_tvp(mmio, kTvpLoopPll, lp);
    const bool loop_ok = pll_locked(mmio, kTvpLoopPll);
    if ((!pix_ok || !loop_ok) && m->ring) usr::KlogLine(*m->ring).s("[mga] TVP3026: ").s(pix_ok ? "loop" : "pixel").s(" PLL not locked at ").u(t.clock).s(" kHz");

    w_tvp(mmio, kTvpLatch, latch), w_tvp(mmio, kTvpTrueColor, truecolor), w_tvp(mmio, kTvpMux, mux), w_tvp(mmio, kTvpClk, clk);
    w_tvp(mmio, kTvpPalPage, 0x00), w_tvp(mmio, kTvpGenCtl, gen), w_tvp(mmio, kTvpMisc, misc);
    w_tvp(mmio, kDacXGenIoCtrl, 0x00), w_tvp(mmio, kDacXGenIoData, 0x1E);
    for (uint8_t i = 0; i < 8u; ++i) w_tvp(mmio, static_cast<uint8_t>(kTvpColKey + i), i == 7u ? 0x00u : 0xFFu);
    w_tvp(mmio, kTvpColKeyCtl, 0x00), w_tvp(mmio, kTvpMemPllCtl, memctl), w_tvp(mmio, kTvpSense, 0x00);
    w_tvp(mmio, kTvpCurCtl, static_cast<uint8_t>((r_tvp(mmio, kTvpCurCtl) & 0x03u) | 0x10u)); // the X driver's 4096 blanking

    w8(mmio, kMgaPalMask, 0xFFu);
    w8(mmio, kMgaDacIdx, 0u);
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t c = mga_lut(depth == 8 ? 8u : 32u, i); // only depth 8 goes through the palette
        w8(mmio, kMgaPalData, static_cast<uint8_t>(c >> 16)), w8(mmio, kMgaPalData, static_cast<uint8_t>(c >> 8)), w8(mmio, kMgaPalData, static_cast<uint8_t>(c));
    }
    m->opmode_swap = !abi::is_big_endian() ? 0u : cpp == 2u ? 0x10100u : cpp == 4u ? 0x20200u : 0u;
    w32(mmio, kMgaOpMode, (r32(mmio, kMgaOpMode) & ~0x30300u) | m->opmode_swap);
    w_seq(mmio, 0x00, 0x03u);
    w_seq(mmio, 0x01, 0x01u);

    m->mode = t;
    self->width = width, self->height = height, self->pitch = pitch_px * cpp;
    self->fb_bytes = size_t{self->pitch} * height;
    (void)self->set_depth(depth);
    m->cur_pitch_px = pitch_px;
    m->scanout_vram_off = 0;
    mga_init_2d(m);
    (void)mga_hw_fill_rect(self, 0u, pitch_px, 0u, 0u, width, height, 0u);
    mga_wait_idle(self);
    return true;
}

void mga_tvp_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) { mga_list_modes(self, mga_tvp_mode_ok, out); }

// 64x64 at two bits a pixel in the RAM of the DAC: the first plane, then the second, the leftmost pixel in the highest
// bit; written during blanking (mga_dac3026.c:874-891). Three-colour mode: 01 the first colour, 10 the second.
bool mga_tvp_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!argb64x64) return false;
    uint8_t ram[1024] = {};
    for (uint32_t y = 0; y < abi::cursor::kCursorSize; ++y)
        for (uint32_t x = 0; x < abi::cursor::kCursorSize; ++x) {
            const uint8_t k = abi::cursor::classify_argb(argb64x64[y * abi::cursor::kCursorSize + x]); // 0 clear, 1 dark, 2 light
            const uint8_t bit = static_cast<uint8_t>(0x80u >> (x & 7u));
            if (k == 1u) ram[y * 8u + x / 8u] |= bit;
            if (k == 2u) ram[512u + y * 8u + x / 8u] |= bit;
        }
    const uintptr_t mmio = m->mmio;
    w_tvp(mmio, kTvpCurCtl, r_tvp(mmio, kTvpCurCtl) & 0xF3u);
    w8(mmio, kMgaDacIdx, 0u);
    for (const uint8_t b : ram) {
        for (uint32_t i = 0; i < 100000u && (r8(mmio, kMgaInSts1) & 1u); ++i) {}
        for (uint32_t i = 0; i < 100000u && !(r8(mmio, kMgaInSts1) & 1u); ++i) {}
        w8(mmio, kTvpCurRam, b);
    }
    static constexpr uint8_t kColours[6] = {0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF};
    w8(mmio, kTvpCurColAddr, 1u);
    for (const uint8_t c : kColours) w8(mmio, kTvpCurColData, c);
    m->cursor_hot_x = hot_x < 64u ? hot_x : 0u;
    m->cursor_hot_y = hot_y < 64u ? hot_y : 0u;
    m->cursor_ready = true;
    return true;
}

// Position + 64 in 12 bits (mga_dac3026.c:906-923); the mode bits of XCURCTRL show it
bool mga_tvp_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!m->cursor_ready) return false;
    const int32_t px = fm::max(x + 64 - static_cast<int32_t>(m->cursor_hot_x), 0), py = fm::max(y + 64 - static_cast<int32_t>(m->cursor_hot_y), 0);
    const uintptr_t mmio = m->mmio;
    w8(mmio, kMgaCurPosXL, static_cast<uint8_t>(px)), w8(mmio, kMgaCurPosXH, static_cast<uint8_t>((px >> 8) & 0x0F));
    w8(mmio, kMgaCurPosYL, static_cast<uint8_t>(py)), w8(mmio, kMgaCurPosYH, static_cast<uint8_t>((py >> 8) & 0x0F));
    w_tvp(mmio, kTvpCurCtl, static_cast<uint8_t>((r_tvp(mmio, kTvpCurCtl) & 0xFCu) | (visible ? 0x01u : 0x00u)));
    return true;
}

// After the memory size: the bus width, memory clock, monitor and hooks
void mga_tvp_init(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    m->interleave = m->base.vram_bytes > (2u << 20); // mga_dac3026.c:1096-1105
    m->tvp_rev = r_tvp(mmio, kTvpRev);
    m->ddc_sda = kTvpDdcSda, m->ddc_scl = kTvpDdcScl;
    if (m->ring) {
        uint32_t opt = 0;
        const bool have = usr::pci_cfg_read32(*m->ring, m->bdf, kOption, &opt);
        if (have && ((opt & kOptionInterleave) != 0) != m->interleave)
            (void)mga_cfg_write(m->ring, m->bdf, kOption, m->interleave ? kOptionInterleave : 0u, kOptionInterleave);
        usr::KlogLine(*m->ring).s("[mga] TVP3026 id ").x(r_tvp(mmio, kTvpId)).s(" revision ").x(m->tvp_rev).s(", OPTION ").x(opt);
    }
    mga_tvp_mclk(m);

    i2c::BitBang ddc;
    edid_ddc_init(ddc, &kMgaDdcOps, m, "mga DDC");
    gpu::Vec<uint8_t> raw;
    m->edid = modes::EdidInfo{};
    if (edid_read_all(ddc.ad, raw) && modes::edid_parse(raw.data(), raw.size(), m->edid) && m->edid.valid) {
        m->base.edid_data = m->edid.raw.data();
        m->base.edid_len = m->edid.raw.size();
    } else {
        m->edid = modes::EdidInfo{};
    }

    m->base.depths = kDepth8 | kDepth15 | kDepth16 | kDepth32;
    m->base.hw_set_mode = mga_tvp_set_mode;
    m->base.hw_get_modes = mga_tvp_get_modes;
    m->base.hw_cursor_set = mga_tvp_cursor_set;
    m->base.hw_cursor_move = mga_tvp_cursor_move;
}

} // namespace fb::mga
