// NVIDIA Fermi (GF100) display: VBIOS tables, DDC/EDID, mode timings and EVO (GT214 class) modesetting
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "nvf.h"
#include "core/vec.h"

namespace fb::nvf {

// ---- Mode timings (mode.cc) ----

inline constexpr uint16_t kModePHSync = 0x01, kModeNHSync = 0x02, kModePVSync = 0x04, kModeNVSync = 0x08;
inline constexpr uint16_t kModeInterlace = 0x10;

struct ModeTiming {
    uint32_t clock = 0; // kHz
    uint16_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
    uint16_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
    uint16_t flags = 0;
    bool preferred = false;
};

struct DmtRow {
    uint32_t clock;
    uint16_t hd, hss, hse, ht, vd, vss, vse, vt, flags;
    bool rb;
};
struct Est3Row {
    uint16_t w, h, hz;
    bool rb;
};

struct EdidInfo {
    gpu::Vec<ModeTiming> modes; // detailed timings first, the preferred one at index 0
    uint32_t max_clock = 0;     // kHz from the range limits descriptor, 0 if absent
    uint32_t min_vhz = 0, max_vhz = 0, min_hkhz = 0, max_hkhz = 0;
    uint8_t revision = 0;
    bool valid = false, digital = false, hdmi = false, has_range = false, cvt_std = false;
};

bool edid_parse(const uint8_t* data, size_t len, EdidInfo& out);
[[nodiscard]] uint32_t mode_refresh(const ModeTiming& m); // Hz, rounded
bool mode_dmt(uint32_t w, uint32_t h, uint32_t hz, bool rb, ModeTiming& out);
bool mode_cvt(uint32_t w, uint32_t h, uint32_t hz, bool reduced, ModeTiming& out);
[[nodiscard]] bool mode_in_range(const EdidInfo& e, const ModeTiming& m);
// Best timing for w x h: EDID modes first; DMT/CVT fallbacks only without EDID or within its range limits.
bool mode_pick(const EdidInfo* edid, uint32_t w, uint32_t h, uint32_t max_clock, ModeTiming& out);

// EVO raster fields as derived by nouveau dispnv50/head.c nv50_head_atomic_check_mode().
struct EvoRaster {
    uint32_t clock = 0; // kHz
    uint32_t h_active = 0, h_synce = 0, h_blanke = 0, h_blanks = 0;
    uint32_t v_active = 0, v_synce = 0, v_blanke = 0, v_blanks = 0, v_blank2s = 0, v_blank2e = 0;
    uint32_t blankus = 0;
    bool interlace = false;
};
bool evo_raster(const ModeTiming& m, EvoRaster& r);

// ---- VBIOS image and tables (bios.cc) ----

struct Bios {
    gpu::Vec<uint8_t> data;
    uint32_t image0_size = 0, imaged_addr = 0, bit = 0;
    uint8_t major = 0, chip = 0;

    [[nodiscard]] uint8_t rd8(uint32_t a) const;
    [[nodiscard]] uint16_t rd16(uint32_t a) const { return static_cast<uint16_t>(rd8(a) | rd8(a + 1) << 8); }
    [[nodiscard]] uint32_t rd32(uint32_t a) const { return rd16(a) | static_cast<uint32_t>(rd16(a + 2)) << 16; }
};

struct BitEntry {
    uint8_t id = 0, version = 0;
    uint16_t length = 0, offset = 0;
};

bool bios_parse(Bios& b);
bool bit_entry(const Bios& b, uint8_t id, BitEntry& e);
bool bios_shadow(Device& d, Bios& b);

inline constexpr uint8_t kDcbAnalog = 0x0, kDcbTv = 0x1, kDcbTmds = 0x2, kDcbLvds = 0x3, kDcbDp = 0x6;
inline constexpr uint8_t kDcbEol = 0xe, kDcbUnused = 0xf;

struct DcbOutput {
    uint8_t index = 0, type = kDcbUnused, i2c_index = 0, heads = 0, connector = 0, bus = 0, location = 0;
    uint8_t or_mask = 0, link = 0, extdev = 0;
    bool duallink = false;
    uint32_t crt_maxfreq = 0; // kHz
    uint16_t hasht = 0, hashm = 0;
};
bool dcb_parse(const Bios& b, gpu::Vec<DcbOutput>& out);

inline constexpr uint8_t kCcbUnused = 0xff, kCcbNvioBit = 0x05, kCcbNvioAux = 0x06;
struct CcbEntry {
    uint8_t type = kCcbUnused, drive = kCcbUnused, share = kCcbUnused, auxch = kCcbUnused;
};
bool ccb_entry(const Bios& b, uint8_t idx, CcbEntry& e);
uint8_t ccb_default(const Bios& b, bool secondary); // CCB index of the primary/secondary bus
uint8_t conn_type(const Bios& b, uint8_t idx);      // 0xff if absent

// Output device ("IED") tables from BIT 'U'.
struct OutpEntry {
    uint32_t data = 0;
    uint16_t type = 0;
    uint32_t mask = 0;
    uint16_t script[3]{};
    uint8_t ver = 0, hdr = 0, cnt = 0, len = 0;
};
struct OcfgEntry {
    uint8_t proto = 0, flags = 0;
    uint16_t clkcmp[2]{};
};
bool ied_outp_match(const Bios& b, uint16_t type, uint16_t mask, OutpEntry& e);
bool ied_ocfg_match(const Bios& b, const OutpEntry& o, uint8_t proto, uint8_t flags, OcfgEntry& e);
uint16_t ied_oclk_match(const Bios& b, uint16_t cmp, uint32_t khz);

// ---- PLL (pll.cc) ----

inline constexpr uint32_t kPllVpll0 = 0x80, kPllVpll1 = 0x81;

struct PllLimits {
    uint32_t type = 0, reg = 0, refclk = 0; // kHz
    uint32_t vco_min = 0, vco_max = 0, in_min = 0, in_max = 0;
    uint8_t min_m = 0, max_m = 0, min_n = 0, max_n = 0, min_p = 0, max_p = 0;
};
struct PllCoef {
    int n = 0, fn = 0, m = 0, p = 0;
};
// `id` is a PLL type (< 0x100) or a register address as used by VBIOS scripts.
bool pll_limits(const Bios& b, uint32_t id, uint32_t crystal, PllLimits& out);
bool pll_calc(const PllLimits& l, uint32_t khz, PllCoef& c);
bool pll_set(Device& d, const Bios& b, uint32_t crystal, uint32_t id, uint32_t khz);
[[nodiscard]] uint32_t crystal_khz(const Mmio& m);

// ---- DDC / I2C (i2c.cc) ----

struct I2cMsg {
    uint8_t addr = 0; // 7-bit
    bool read = false;
    uint8_t* buf = nullptr;
    uint32_t len = 0;
};
bool i2c_xfer(const Mmio& m, const CcbEntry& e, I2cMsg* msgs, uint32_t n);
int i2c_rd_reg(const Mmio& m, const CcbEntry& e, uint8_t addr, uint8_t reg);
bool i2c_wr_reg(const Mmio& m, const CcbEntry& e, uint8_t addr, uint8_t reg, uint8_t val);
bool ddc_read_edid(const Mmio& m, const CcbEntry& e, gpu::Vec<uint8_t>& out);
void delay_us(const Mmio& m, uint32_t us);

// ---- VBIOS script interpreter (bios_init.cc) ----

struct InitArgs {
    const DcbOutput* outp = nullptr;
    int or_id = -1, link = 0, head = -1;
};
bool bios_init_run(Device& d, const Bios& b, uint32_t crystal, uint16_t offset, const InitArgs& a);

// ---- EVO display engine (disp.cc) ----

inline constexpr uint32_t kDispHeads = 2, kDispDacs = 3, kDispSors = 4;
inline constexpr uint32_t kCursorSize = 64 * 64 * 4;

struct IorState {
    uint8_t head = 0, proto_evo = 0xff, link = 0;
    int8_t outp = -1; // DCB index attached by software (nouveau ior->arm/asy.outp)
};

struct Disp {
    Bios bios;
    gpu::Vec<DcbOutput> outs;
    EdidInfo edid;
    uint32_t crystal = 0;
    int outp = -1;  // managed DCB output
    uint32_t head = 0;
    uint32_t dac_mask = 0, sor_mask = 0;
    IorState dac_arm[kDispDacs], dac_asy[kDispDacs], sor_arm[kDispSors], sor_asy[kDispSors];
    uint32_t head_khz[kDispHeads]{}; // assembly pixel clock captured at supervisor 1

    Mem inst, push, sync, curs; // instance (RAMHT + ctxdmas), core push buffer, notifier, 2 cursor images
    uint32_t cur = 0, put = 0, max = 0; // push buffer positions in dwords
    gpu::Vec<uint32_t> batch;           // methods queued for the next kick
    bool evo = false;
    bool curs_chan = false;

    ModeTiming mode;               // timing on the managed head
    uint64_t surf = 0;             // VRAM address of the scanned-out surface
    uint32_t pitch = 0, fb_w = 0, fb_h = 0;
    bool curs_on = false;          // cursor enabled in the core channel
    uint32_t curs_idx = 0;         // active cursor image
    uint32_t hot_x = 0, hot_y = 0;
    int32_t curs_x = 0, curs_y = 0;
    uint32_t errors = 0, last_error = 0;
    const char* status = "probe";
};

// Core channel method stream, also used by the host test.
inline constexpr uint32_t evo_mthd_hdr(uint32_t mthd, uint32_t count) { return count << 18 | (mthd & 0xffc); }
inline constexpr uint32_t evo_jump(uint32_t byte_off) { return 0x20000000 | (byte_off & 0xffc); }

bool disp_set_mode(Device& d, uint32_t w, uint32_t h);

} // namespace fb::nvf
