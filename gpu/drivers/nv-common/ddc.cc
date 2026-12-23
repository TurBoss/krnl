// NVIDIA Tesla to Kepler DDC/I2C: NV50 and GF119 GPIO buses on the generic I2C core, G94+ pad mode switching
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Bus registers per nouveau nvkm/subdev/i2c/busnv50.c, pad switching per padg94.c (g94_i2c chips only); GF119+
// buses per envytools rnndb/io/pnvio.xml PGPIO.I2C (nouveau busgf119.c).

#include "drivers/nv-common/ddc.h"
#include "drivers/common/edid.h"

namespace fb::nv {
namespace {

constexpr uint32_t kBusReg[] = {0x00e138, 0x00e150, 0x00e168, 0x00e180, 0x00e254,
                                0x00e274, 0x00e764, 0x00e780, 0x00e79c, 0x00e7b8};
// GF119+: BITBANG at 0x00d014 + port * 0x20 for 10 ports, outputs in bits 0/1, sensed lines in bits 4/5.
constexpr uint32_t kGf119Bus = 0x00d014, kGf119BusStride = 0x20, kGf119Buses = 10;

I2cPort& port(void* ctx) { return *static_cast<I2cPort*>(ctx); }

void set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    I2cPort& p = port(ctx);
    p.data = (p.data & ~3u) | (sda_hi ? 2u : 0u) | (scl_hi ? 1u : 0u);
    p.mmio->wr(p.reg, p.data);
}
bool get_sda(void* ctx) { return port(ctx).mmio->rd(port(ctx).reg) & (2u << port(ctx).sense); }
bool get_scl(void* ctx) { return port(ctx).mmio->rd(port(ctx).reg) & (1u << port(ctx).sense); }

constexpr i2c::BitBangOps kBitOps = {set_lines, get_sda, get_scl};

// g94_i2c_pad_mode(I2C) around the transfer, then the previous pad state is restored.
int32_t pad_xfer(i2c::Adapter& ad, i2c::Msg* msgs, size_t n) {
    I2cPort& p = port(ad.priv);
    if (!p.pad) return i2c::transfer(p.bb.ad, msgs, n);
    const Mmio& m = *p.mmio;
    const uint32_t save0 = m.rd(p.pad), save1 = m.rd(p.pad + 0x0c);
    m.mask(p.pad, 0x0000c003, 0x0000c001);
    m.mask(p.pad + 0x0c, 0x00000001, 0x00000000);
    const int32_t r = i2c::transfer(p.bb.ad, msgs, n);
    m.wr(p.pad + 0x0c, save1);
    m.wr(p.pad, save0);
    return r;
}

constexpr i2c::AdapterOps kPadOps = {pad_xfer, nullptr};

} // namespace

bool i2c_port_init(I2cPort& p, const Gpu& g, const CcbEntry& e) {
    const bool gf119 = g.chipset >= 0xd9;
    const uint32_t buses = gf119 ? kGf119Buses : sizeof(kBusReg) / sizeof(kBusReg[0]);
    if ((e.type != kCcbNvioBit && e.type != kCcbPmgr) || e.drive >= buses) return false;
    p.mmio = &g.mmio;
    p.reg = gf119 ? kGf119Bus + e.drive * kGf119BusStride : kBusReg[e.drive];
    p.sense = gf119 ? 4 : 0;
    p.data = 0x7;
    p.pad = g.ops && g.ops->i2c_pad && e.share != kCcbUnused ? 0x00e500 + e.share * 0x50u : 0;
    p.mmio->wr(p.reg, p.data);
    edid_ddc_init(p.bb, &kBitOps, &p, "nv-ddc");
    p.ad = i2c::Adapter{};
    p.ad.ops = &kPadOps;
    p.ad.priv = &p;
    p.ad.driver = "nv";
    i2c::set_name(p.ad, "nv-ddc", nullptr, e.drive);
    return true;
}

bool i2c_xfer(const Gpu& g, const CcbEntry& e, i2c::Msg* msgs, uint32_t n) {
    I2cPort p;
    return i2c_port_init(p, g, e) && i2c::transfer(p.ad, msgs, n) == static_cast<int32_t>(n);
}

int i2c_rd_reg(const Gpu& g, const CcbEntry& e, uint8_t addr, uint8_t reg) {
    uint8_t v = 0;
    i2c::Msg msgs[2] = {{addr, 0, 1, &reg}, {addr, abi::kI2cMsgRead, 1, &v}};
    return i2c_xfer(g, e, msgs, 2) ? v : -1;
}

bool i2c_wr_reg(const Gpu& g, const CcbEntry& e, uint8_t addr, uint8_t reg, uint8_t val) {
    uint8_t buf[2] = {reg, val};
    i2c::Msg msg{addr, 0, 2, buf};
    return i2c_xfer(g, e, &msg, 1);
}

bool ddc_read_edid(const Gpu& g, const CcbEntry& e, gpu::Vec<uint8_t>& out) {
    I2cPort p;
    return i2c_port_init(p, g, e) && edid_read_all(p.ad, out);
}

} // namespace fb::nv
