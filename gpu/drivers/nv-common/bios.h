// NVIDIA NV30 to Fermi VBIOS: image shadowing, BIT, DCB 2.x to 4.x, CCB, connector, GPIO and output device tables
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/gpu.h"
#include "core/vec.h"

namespace fb::nv {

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
bool bios_shadow(Gpu& g, Bios& b);

inline constexpr uint8_t kDcbAnalog = 0x0, kDcbTv = 0x1, kDcbTmds = 0x2, kDcbLvds = 0x3, kDcbDp = 0x6;
inline constexpr uint8_t kDcbEol = 0xe, kDcbUnused = 0xf;

struct DcbOutput {
    uint8_t index = 0, type = kDcbUnused, i2c_index = 0, heads = 0, connector = 0, bus = 0, location = 0;
    uint8_t or_mask = 0, link = 0, extdev = 0;
    bool duallink = false;
    uint32_t crt_maxfreq = 0; // kHz
    uint16_t hasht = 0, hashm = 0;
    uint8_t dp_bw = 0, dp_lanes = 0; // DisplayPort MxLR as link rate / 27 MHz (0x06..0x1e) and MxLM lane count
};
bool dcb_parse(const Bios& b, gpu::Vec<DcbOutput>& out);

inline constexpr uint8_t kCcbUnused = 0xff, kCcbNv04Bit = 0x00, kCcbNv4eBit = 0x04, kCcbNvioBit = 0x05, kCcbNvioAux = 0x06, kCcbPmgr = 0x80;
// NV04_BIT: drive and sense are VGA CRTC indices; NV4E_BIT: drive is the register 0x600800 + drive
struct CcbEntry {
    uint8_t type = kCcbUnused, drive = kCcbUnused, share = kCcbUnused, auxch = kCcbUnused, sense = kCcbUnused;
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

// DP info table from BIT 'd' versions 0x30 and 0x40-0x42 (nouveau bios/dp.c): per output scripts BeforeLinkTraining,
// AfterLinkTraining, EnableSpread, DisableSpread, DisableLT and the link rate script table.
struct DpOutp {
    uint32_t table = 0, data = 0;
    uint16_t type = 0, mask = 0;
    uint16_t script[5]{};
    uint16_t lnkcmp = 0;
    uint8_t ver = 0, flags = 0;
};
struct DpCfg {
    uint8_t pc = 0, dc = 0, pe = 0, tx_pu = 0; // post cursor 2, drive current, pre-emphasis, TX power-up
};
bool dp_outp_match(const Bios& b, uint16_t type, uint16_t mask, DpOutp& out);
// Drive settings for the requested post cursor 2, voltage swing and pre-emphasis levels (0-3 each).
bool dp_cfg_match(const Bios& b, const DpOutp& o, uint8_t pc, uint8_t vs, uint8_t pe, DpCfg& out);
// The link rate script of the lnkcmp table for `bw` (link rate / 27 MHz), 0 if none.
uint16_t dp_lnkcmp(const Bios& b, const DpOutp& o, uint8_t bw);

// DCB GPIO table (bios/gpio.c): `n`-th raw entry address and its version, 0 past the end.
inline constexpr uint8_t kGpioUnused = 0xff;
uint32_t gpio_entry(const Bios& b, uint32_t n, uint8_t& ver);
struct GpioFunc {
    uint8_t line = 0, func = kGpioUnused, log[2]{};
};
bool gpio_parse(const Bios& b, uint32_t n, GpioFunc& f);

// BIT 'I' init tables (bios/init.c): script `n` of the init script table, the unknown script, sub-tables.
uint16_t init_table(const Bios& b, uint32_t off);
uint16_t init_script(const Bios& b, uint32_t n);

// RAM configuration count and strap index for the RAM_RESTRICT opcodes (bios/ramcfg.c, M0203.c).
uint8_t ramcfg_count(const Bios& b);
uint8_t ramcfg_index(const Bios& b, const Mmio& m);

} // namespace fb::nv
