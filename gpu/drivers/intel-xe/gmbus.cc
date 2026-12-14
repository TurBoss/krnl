// Intel Xe (DG1) GMBUS I2C controller: E-DDC EDID reads on the HDMI/DVI DDC pins
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "display.h"

namespace fb::xe {

namespace {

// intel_gmbus_regs.h, PCH display base 0xc0000 (intel_gmbus.c:916).
constexpr uint32_t kGmbus0 = 0xc5100, kGmbus1 = 0xc5104, kGmbus2 = 0xc5108, kGmbus3 = 0xc510c, kGmbus4 = 0xc5110;
constexpr uint32_t kRate100k = 0;
constexpr uint32_t kSwClrInt = 1u << 31, kSwRdy = 1u << 30, kCycleWait = 1u << 25, kCycleIndex = 2u << 25;
constexpr uint32_t kCycleStop = 4u << 25, kByteCountShift = 16, kIndexShift = 8, kAddrShift = 1, kRead = 1;
constexpr uint32_t kHwWaitPhase = 1u << 14, kHwRdy = 1u << 11, kSatoer = 1u << 10, kActive = 1u << 9;

enum class Wait { kOk, kNak, kTimeout };

// gmbus_wait(): status bit or NAK, 50 ms (intel_gmbus.c:399-432).
Wait gmbus_wait(Device& d, uint32_t status) {
    uint32_t v = 0;
    if (!d.wait_for([&] { return ((v = d.rd(kGmbus2)) & (status | kSatoer)) != 0; }, 50000)) return Wait::kTimeout;
    return v & kSatoer ? Wait::kNak : Wait::kOk;
}

void gmbus_stop(Device& d, bool nak) {
    if (!nak) d.wr(kGmbus1, kCycleStop | kSwRdy);
    (void)d.wait(kGmbus2, kActive, 0, 10000);
    if (nak) { // NAK recovery (intel_gmbus.c:735-748)
        d.wr(kGmbus1, kSwClrInt);
        d.wr(kGmbus1, 0);
    }
    d.wr(kGmbus0, 0);
}

Wait write_byte(Device& d, uint8_t addr, uint8_t v) {
    d.wr(kGmbus3, v);
    d.wr(kGmbus1, kCycleWait | 1u << kByteCountShift | uint32_t{addr} << kAddrShift | kSwRdy);
    const Wait w = gmbus_wait(d, kHwRdy);
    return w == Wait::kOk ? gmbus_wait(d, kHwWaitPhase) : w;
}

// gmbus_index_xfer() + gmbus_xfer_read_chunk(): one-byte index then read (intel_gmbus.c:464-540, 616-656).
Wait index_read(Device& d, uint8_t addr, uint8_t index, uint8_t* buf, uint32_t len) {
    d.wr(kGmbus1, kCycleIndex | uint32_t{index} << kIndexShift | kCycleWait | len << kByteCountShift |
                      uint32_t{addr} << kAddrShift | kRead | kSwRdy);
    for (uint32_t i = 0; i < len; i += 4) {
        const Wait w = gmbus_wait(d, kHwRdy);
        if (w != Wait::kOk) return w;
        const uint32_t v = d.rd(kGmbus3);
        for (uint32_t b = 0; b < 4 && i + b < len; ++b) buf[i + b] = static_cast<uint8_t>(v >> (8 * b));
    }
    return gmbus_wait(d, kHwWaitPhase);
}

// One EDID block; segment pointer write for blocks 2 and up (drm_do_probe_ddc_edid, drm_edid.c:2166-2215).
bool read_block(Device& d, uint32_t pin, uint32_t block, uint8_t* dst) {
    for (uint32_t retry = 0; retry < 5; ++retry) {
        d.wr(kGmbus0, pin | kRate100k);
        Wait w = Wait::kOk;
        if (block >= 2) w = write_byte(d, 0x30, static_cast<uint8_t>(block / 2));
        if (w == Wait::kOk) w = index_read(d, 0x50, static_cast<uint8_t>(block % 2 * 128), dst, 128);
        if (w == Wait::kTimeout) {
            d.wr(kGmbus0, 0);
            return false; // bit-banging fallback not implemented, see docs/intel-xe.md
        }
        gmbus_stop(d, w == Wait::kNak);
        if (w == Wait::kOk) return true;
    }
    return false;
}

} // namespace

bool gmbus_edid(Device& d, uint32_t pin, gpu::Vec<uint8_t>& out) {
    d.wr(kGmbus4, 0);
    out.clear();
    if (!out.resize(128) || !read_block(d, pin, 0, out.data())) return false;
    if (out[0] != 0x00 || out[1] != 0xff) return false;
    const uint32_t ext = out[126];
    if (ext && out.resize(128u * (1 + ext)))
        for (uint32_t b = 1; b <= ext; ++b)
            if (!read_block(d, pin, b, out.data() + 128 * b)) {
                (void)out.resize(128u * b);
                break;
            }
    return true;
}

} // namespace fb::xe
