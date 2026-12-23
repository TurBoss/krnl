// NVIDIA G94+ DisplayPort AUX channel: native and I2C-over-AUX transactions, DPCD access and EDID over AUX
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/bios.h"
#include "core/i2c.h"

namespace fb::nv {

// AUX request commands (DP 1.2 section 2.7): I2C write/read, MOT bit, native write/read.
inline constexpr uint8_t kAuxI2cWr = 0x0, kAuxI2cRd = 0x1, kAuxMot = 0x4, kAuxWr = 0x8, kAuxRd = 0x9;
// Reply codes as returned by aux_xfer: native reply in bits 1:0, I2C reply in bits 3:2 (0 ACK, 1 NACK, 2 DEFER).
inline constexpr int kAuxAck = 0, kAuxNack = 1, kAuxDefer = 2;

// One AUX channel (CCB DPAUX port) with its optional shared pad (0xe500 + share * 0x50).
struct AuxCh {
    const Mmio* mmio = nullptr;
    uint32_t ch = 0, pad = 0;
    bool autodpcd = false; // GK110+: automatic DPCD reads are paused around transfers (0xe4f8 bit 16)
    i2c::Adapter ad;       // I2C-over-AUX, for the EDID of DP sinks
};

bool aux_init(AuxCh& a, const Gpu& g, const CcbEntry& e);
// Sink present according to the AUX channel status (0xe4e8 bit 28).
bool aux_sink(const AuxCh& a);
// One transaction of up to 16 bytes; returns the reply code or -1 on a channel error, `size` the bytes read.
int aux_xfer(const AuxCh& a, uint8_t cmd, uint32_t addr, uint8_t* data, uint8_t& size);
// Native DPCD access in 16 byte pieces, retried on DEFER; false on NACK or channel errors.
bool dpcd_read(const AuxCh& a, uint32_t addr, uint8_t* data, uint32_t len);
bool dpcd_write(const AuxCh& a, uint32_t addr, const uint8_t* data, uint32_t len);

} // namespace fb::nv
