// NVIDIA NV30 to Kepler DDC/I2C: NV04/NV4E CRTC buses, NV50 and GF119 GPIO buses on the generic I2C core, G94+ pad mode switching
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/bios.h"
#include "core/algo_bit.h"

namespace fb::nv {

// One CCB bus: bit-banged over its 0xe138-style register, wrapped in an adapter that switches a shared
// (G94+) pad to I2C mode for each transfer.
struct I2cPort {
    i2c::BitBang bb;
    i2c::Adapter ad;
    const Mmio* mmio = nullptr;
    uint32_t reg = 0, data = 0x7; // NV04_BIT: drive and sense CRTC indices
    uint32_t pad = 0; // 0xe500 + share * 0x50, 0 without a pad mux
    uint8_t sense = 0; // shift of the sensed SCL/SDA bits: 0 before GF119, 4 from GF119 on
};

bool i2c_port_init(I2cPort& p, const Gpu& g, const CcbEntry& e);
bool i2c_xfer(const Gpu& g, const CcbEntry& e, i2c::Msg* msgs, uint32_t n);
int i2c_rd_reg(const Gpu& g, const CcbEntry& e, uint8_t addr, uint8_t reg);
bool i2c_wr_reg(const Gpu& g, const CcbEntry& e, uint8_t addr, uint8_t reg, uint8_t val);
bool ddc_read_edid(const Gpu& g, const CcbEntry& e, gpu::Vec<uint8_t>& out);

} // namespace fb::nv
