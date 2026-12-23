// Intel GMBUS I2C controller: E-DDC EDID reads on the HDMI/DVI DDC pins (Gen8 to Xe)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include <stdint.h>

namespace fb::intel {

// GMBUS0 of the PCH display (0xc5100, intel_gmbus.c:916); VLV/CHV have it at 0x185100.
inline constexpr uint32_t kGmbusPch = 0xc5100, kGmbusVlv = 0x185100;

namespace gmbus {

// intel_gmbus_regs.h: GMBUS0-4 follow GMBUS0 in steps of 4.
constexpr uint32_t kRate100k = 0;
constexpr uint32_t kSwClrInt = 1u << 31, kSwRdy = 1u << 30, kCycleWait = 1u << 25, kCycleIndex = 2u << 25;
constexpr uint32_t kCycleStop = 4u << 25, kByteCountShift = 16, kIndexShift = 8, kAddrShift = 1, kRead = 1;
constexpr uint32_t kHwWaitPhase = 1u << 14, kHwRdy = 1u << 11, kSatoer = 1u << 10, kActive = 1u << 9;

enum class Wait { kOk, kNak, kTimeout };

template <class D> struct Bus {
    D& d;
    uint32_t g0;

    uint32_t reg(uint32_t n) const { return g0 + 4 * n; }

    // gmbus_wait(): status bit or NAK, 50 ms (intel_gmbus.c:399-432).
    Wait wait(uint32_t status) const {
        uint32_t v = 0;
        if (!d.wait_for([&] { return ((v = d.rd(reg(2))) & (status | kSatoer)) != 0; }, 50000)) return Wait::kTimeout;
        return v & kSatoer ? Wait::kNak : Wait::kOk;
    }

    void stop(bool nak) const {
        if (!nak) d.wr(reg(1), kCycleStop | kSwRdy);
        (void)d.wait(reg(2), kActive, 0, 10000);
        if (nak) { // NAK recovery (intel_gmbus.c:735-748)
            d.wr(reg(1), kSwClrInt);
            d.wr(reg(1), 0);
        }
        d.wr(reg(0), 0);
    }

    Wait write_byte(uint8_t addr, uint8_t v) const {
        d.wr(reg(3), v);
        d.wr(reg(1), kCycleWait | 1u << kByteCountShift | uint32_t{addr} << kAddrShift | kSwRdy);
        const Wait w = wait(kHwRdy);
        return w == Wait::kOk ? wait(kHwWaitPhase) : w;
    }

    // gmbus_index_xfer() + gmbus_xfer_read_chunk(): one-byte index then read (intel_gmbus.c:464-540, 616-656).
    Wait index_read(uint8_t addr, uint8_t index, uint8_t* buf, uint32_t len) const {
        d.wr(reg(1), kCycleIndex | uint32_t{index} << kIndexShift | kCycleWait | len << kByteCountShift |
                         uint32_t{addr} << kAddrShift | kRead | kSwRdy);
        for (uint32_t i = 0; i < len; i += 4) {
            const Wait w = wait(kHwRdy);
            if (w != Wait::kOk) return w;
            const uint32_t v = d.rd(reg(3));
            for (uint32_t b = 0; b < 4 && i + b < len; ++b) buf[i + b] = static_cast<uint8_t>(v >> (8 * b));
        }
        return wait(kHwWaitPhase);
    }

    // One EDID block; segment pointer write for blocks 2 and up (drm_do_probe_ddc_edid, drm_edid.c:2166-2215).
    bool read_block(uint32_t pin, uint32_t block, uint8_t* dst) const {
        for (uint32_t retry = 0; retry < 5; ++retry) {
            d.wr(reg(0), pin | kRate100k);
            Wait w = Wait::kOk;
            if (block >= 2) w = write_byte(0x30, static_cast<uint8_t>(block / 2));
            if (w == Wait::kOk) w = index_read(0x50, static_cast<uint8_t>(block % 2 * 128), dst, 128);
            if (w == Wait::kTimeout) {
                d.wr(reg(0), 0);
                return false; // no bit-banging fallback
            }
            stop(w == Wait::kNak);
            if (w == Wait::kOk) return true;
        }
        return false;
    }
};

} // namespace gmbus

// EDID with all extension blocks from the DDC pin `pin` of the GMBUS at `gmbus0`.
template <class D> bool gmbus_edid(D& d, uint32_t gmbus0, uint32_t pin, gpu::Vec<uint8_t>& out) {
    const gmbus::Bus<D> bus{d, gmbus0};
    d.wr(bus.reg(4), 0);
    out.clear();
    if (!out.resize(128) || !bus.read_block(pin, 0, out.data())) return false;
    if (out[0] != 0x00 || out[1] != 0xff) return false;
    const uint32_t ext = out[126];
    if (ext && out.resize(128u * (1 + ext)))
        for (uint32_t b = 1; b <= ext; ++b)
            if (!bus.read_block(pin, b, out.data() + 128 * b)) {
                (void)out.resize(128u * b);
                break;
            }
    return true;
}

} // namespace fb::intel
