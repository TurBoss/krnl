// Shared VESA EDID 1.3/1.4 reader and preferred-mode parser over I2C DDC2B (i2c core adapters)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/algo_bit.h"
#include "core/vec.h"

namespace fb {

constexpr uint8_t kEdidI2cAddr = 0x50u; // 7-bit DDC2B EDID EEPROM address (0xA0/0xA1 on wire)

struct EdidModeInfo {
    bool     valid = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t dotclk_khz = 0;
    uint32_t h_blank = 0;
    uint32_t v_blank = 0;
    uint8_t  raw[128]{};
};

inline bool edid_parse_block(const uint8_t edid[128], EdidModeInfo* out) {
    if (!edid || !out) return false;
    *out = EdidModeInfo{};

    // Validate fixed 8-byte EDID 1.x header: 00 FF FF FF FF FF FF 00
    if (edid[0] != 0x00u || edid[7] != 0x00u) return false;
    for (int i = 1; i <= 6; ++i) {
        if (edid[i] != 0xFFu) return false;
    }

    // Validate 8-bit modulo-256 checksum.
    uint8_t sum = 0u;
    for (int i = 0; i < 128; ++i) sum = static_cast<uint8_t>(sum + edid[i]);
    if (sum != 0u) return false;
    for (int i = 0; i < 128; ++i) out->raw[i] = edid[i];

    // Parse Detailed Timing Descriptor #1 (bytes 54..71) for preferred native resolution.
    const uint32_t pixclk_10khz = static_cast<uint32_t>(edid[54]) |
                                  (static_cast<uint32_t>(edid[55]) << 8);
    if (pixclk_10khz != 0u) {
        const uint32_t h_active = static_cast<uint32_t>(edid[56]) |
                                  ((static_cast<uint32_t>(edid[58]) & 0xF0u) << 4);
        const uint32_t h_blank  = static_cast<uint32_t>(edid[57]) |
                                  ((static_cast<uint32_t>(edid[58]) & 0x0Fu) << 8);
        const uint32_t v_active = static_cast<uint32_t>(edid[59]) |
                                  ((static_cast<uint32_t>(edid[61]) & 0xF0u) << 4);
        const uint32_t v_blank  = static_cast<uint32_t>(edid[60]) |
                                  ((static_cast<uint32_t>(edid[61]) & 0x0Fu) << 8);
        if (h_active >= 640u && h_active <= 4096u && v_active >= 480u && v_active <= 2160u) {
            out->valid      = true;
            out->width      = h_active;
            out->height     = v_active;
            out->dotclk_khz = pixclk_10khz * 10u;
            out->h_blank    = h_blank;
            out->v_blank    = v_blank;
            return true;
        }
    }

    // Fallback: Established Timings I/II (bytes 35..36).
    if ((edid[36] & 0x08u) != 0u) { out->valid = true; out->width = 1024u; out->height = 768u; return true; }
    if ((edid[35] & 0x01u) != 0u) { out->valid = true; out->width = 800u;  out->height = 600u; return true; }
    if ((edid[35] & 0x20u) != 0u) { out->valid = true; out->width = 640u;  out->height = 480u; return true; }
    return false;
}

// DDC bit-bang timing as Linux drivers use it: 10 us half period (50 kHz), 2.2 ms stretch limit.
inline void edid_ddc_init(i2c::BitBang& bb, const i2c::BitBangOps* ops, void* ctx, const char* name) {
    i2c::bit_init(bb, ops, ctx, name);
    bb.half_us = 10;
    bb.stretch_us = 2200;
}

inline bool edid_read(i2c::Adapter& ad, EdidModeInfo* out) {
    uint8_t edid[128]{};
    if (i2c::read_reg_block(ad, kEdidI2cAddr, 0x00u, edid, sizeof(edid)) != static_cast<int32_t>(sizeof(edid))) {
        return false;
    }
    return edid_parse_block(edid, out);
}

// E-DDC: all 128-byte blocks (base plus extension count) at 0x50; the segment pointer at 0x30 selects
// block pairs beyond the first. Extension blocks that fail to read are dropped, the base block is required.
inline bool edid_read_all(i2c::Adapter& ad, gpu::Vec<uint8_t>& out, uint32_t tries = 3) {
    constexpr uint8_t kSegmentAddr = 0x30u;
    out.clear();
    for (uint32_t blk = 0, count = 1; blk < count; ++blk) {
        if (!out.resize((blk + 1) * 128u)) return blk != 0;
        uint8_t seg = static_cast<uint8_t>(blk / 2), off = static_cast<uint8_t>((blk & 1) * 128u);
        i2c::Msg msgs[3] = {{kSegmentAddr, 0, 1, &seg},
                            {kEdidI2cAddr, 0, 1, &off},
                            {kEdidI2cAddr, abi::kI2cMsgRead, 128, out.data() + blk * 128u}};
        bool ok = false;
        for (uint32_t t = 0; t < tries && !ok; ++t) {
            const size_t n = seg ? 3 : 2;
            ok = i2c::transfer(ad, seg ? msgs : msgs + 1, n) == static_cast<int32_t>(n);
        }
        if (!ok) {
            (void)out.resize(blk * 128u);
            return blk != 0;
        }
        if (!blk) {
            // Without the fixed EDID header the extension count is not trustworthy.
            static constexpr uint8_t kHdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
            for (uint32_t i = 0; i < 8; ++i)
                if (out[i] != kHdr[i]) return false;
            count = 1u + out[126];
        }
    }
    return true;
}

// Pick the highest standard VESA mode (640x480..1280x1024) that fits within an EDID preferred size.
inline void edid_pick_supported_mode(const EdidModeInfo& info, uint32_t* out_w, uint32_t* out_h) {
    if (!info.valid) { *out_w = 1024u; *out_h = 768u; return; }
    if (info.width >= 1280u && info.height >= 1024u) { *out_w = 1280u; *out_h = 1024u; return; }
    if (info.width >= 1024u && info.height >= 768u)  { *out_w = 1024u; *out_h = 768u;  return; }
    if (info.width >= 800u  && info.height >= 600u)  { *out_w = 800u;  *out_h = 600u;  return; }
    *out_w = 640u; *out_h = 480u;
}

} // namespace fb
