// VIA DDC lines in sequencer registers (SR26: CRT DDC, SR31: second bus), bit-banged by the common i2c algorithm.
// Bits of viafb via_i2c.c: 0 enable, 5 SCL out, 4 SDA out, 3 SCL in, 2 SDA in.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/algo_bit.h"
#include "drivers/common/vga_io.h"
#include <stdint.h>

namespace fb::via {

struct DdcPort {
    vga::Io io;
    uint8_t sr = 0x26;
};

inline void ddc_set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    const DdcPort* p = static_cast<const DdcPort*>(ctx);
    uint8_t v = static_cast<uint8_t>((p->io.sr(p->sr) & 0xc0u) | 0x01u);
    if (scl_hi) v |= 0x20u;
    if (sda_hi) v |= 0x10u;
    p->io.sr(p->sr, v);
}
inline bool ddc_get_sda(void* ctx) {
    const DdcPort* p = static_cast<const DdcPort*>(ctx);
    return (p->io.sr(p->sr) & 0x04u) != 0;
}
inline bool ddc_get_scl(void* ctx) {
    const DdcPort* p = static_cast<const DdcPort*>(ctx);
    return (p->io.sr(p->sr) & 0x08u) != 0;
}
inline constexpr i2c::BitBangOps kDdcOps{ddc_set_lines, ddc_get_sda, ddc_get_scl};

// port has to outlive bb
inline void ddc_init(i2c::BitBang& bb, DdcPort& port, const char* name) { i2c::bit_init(bb, &kDdcOps, &port, name); }

} // namespace fb::via
