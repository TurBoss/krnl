// S3 serial port (DDC/I2C) on the bit-bang I2C core: MMFF20 on the ViRGE family, CRAA or CRB1 on the Savage
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Bits: 0 clock out, 1 data out (1 = released), 2 clock in, 3 data in, 4 port enable.

#pragma once

#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/vga_io.h"

namespace fb::s3 {

struct Ddc {
    const vga::Io* io = nullptr; // CR port when set
    uint8_t cr = 0;
    uintptr_t mmio = 0;          // else the 32-bit register at mmio + 0xff20
    uint8_t saved = 0;

    uint8_t rd() const { return io ? io->cr(cr) : static_cast<uint8_t>(mmio_r32(mmio, 0xff20u)); }
    void wr(uint8_t v) const { io ? io->cr(cr, v) : mmio_w32(mmio, 0xff20u, v); }
};

inline void ddc_set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    const auto* d = static_cast<const Ddc*>(ctx);
    d->wr(static_cast<uint8_t>(0x10u | (scl_hi ? 1u : 0u) | (sda_hi ? 2u : 0u)));
}
inline bool ddc_get_sda(void* ctx) { return (static_cast<const Ddc*>(ctx)->rd() & 8u) != 0; }
inline bool ddc_get_scl(void* ctx) { return (static_cast<const Ddc*>(ctx)->rd() & 4u) != 0; }

inline constexpr i2c::BitBangOps kDdcOps = {ddc_set_lines, ddc_get_sda, ddc_get_scl};

// All EDID blocks; the port register is restored afterwards for the BIOS or a later owner
inline bool ddc_read_edid(Ddc& d, gpu::Vec<uint8_t>& out, const char* name) {
    d.saved = d.rd();
    d.wr(static_cast<uint8_t>(d.saved | 0x13u));
    i2c::BitBang bb;
    edid_ddc_init(bb, &kDdcOps, &d, name);
    const bool ok = edid_read_all(bb.ad, out);
    d.wr(d.saved);
    return ok;
}

} // namespace fb::s3
