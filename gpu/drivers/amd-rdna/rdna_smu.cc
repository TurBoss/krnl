// SMU 13 power management firmware messages for GFX11
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-rdna/rdna_smu.h"
#include "drivers/amd-rdna/rdna_device.h"
#include "drivers/amd-rdna/rdna_gfx11.h"
#include "abi/endian.h"

namespace fb::rdna {
namespace {

// smu_v13_0_7_ppsmc.h, mp_13_0_0_offset.h (MP1 segment 0)
constexpr uint32_t kMsgReg = 0x282, kParamReg = 0x292, kRespReg = 0x29a;
constexpr uint32_t kGetSmuVersion = 0x2, kAllowedLow = 0x4, kAllowedHigh = 0x5, kEnableAll = 0x6;
constexpr uint32_t kRunningLow = 0xc, kRunningHigh = 0xd, kDisallowGfxOff = 0x29;
constexpr uint32_t kFirmwareFlags = 0x03b00000u | 0x3010024u; // SMN byte address
constexpr uint32_t kRespOk = 1;
constexpr unsigned kGfxImu = 37, kGfxOff = 19;

// FW_DATA_READ, DPM_GFXCLK, DPM_SOCCLK, DPM_MP0CLK, THROTTLERS, VR0HOT,
// FW_CTF, FAN_CONTROL, GFX_IMU and MEM_TEMP_READ. No GFXOFF, BACO or deep sleep.
constexpr uint64_t kAllowed = 1ull << 0 | 1ull << 1 | 1ull << 5 | 1ull << 6 | 1ull << 24 | 1ull << 28 |
                              1ull << 29 | 1ull << 30 | 1ull << kGfxImu | 1ull << 47;

// PSP runtime database below the end of VRAM (amdgpu_psp.h).
constexpr uint64_t kRuntimeDb = 0x100000;
constexpr uint32_t kDbCookie = 0x0ed5, kDbScpm = 6, kDbMaxEntries = 0x40;

uint32_t scpm_status(Device& d, uint64_t vram_size) {
    if (vram_size < kRuntimeDb) return 0;
    const uint64_t db = vram_size - kRuntimeDb;
    uint8_t head[8];
    d.vram_read(db, head, sizeof(head));
    const uint32_t count = abi::rd_le32(head + 4) & 0xffffu;
    if ((abi::rd_le32(head) & 0xffffu) != kDbCookie || count >= kDbMaxEntries) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t entry[8];
        d.vram_read(db + 8 + 8 * i, entry, sizeof(entry));
        const uint32_t where = abi::rd_le32(entry + 4);
        if (abi::rd_le32(entry) != kDbScpm || (where >> 16) < 4) continue;
        uint8_t status[4];
        d.vram_read(db + (where & 0xffffu), status, sizeof(status));
        return abi::rd_le32(status);
    }
    return 0;
}

} // namespace

uint32_t smu_message(Device& d, uint32_t msg, uint32_t param, uint32_t* out) {
    const uint32_t mp1 = d.ip.base(kHwMp1, 0);
    // The previous message must have completed before the next one.
    auto poll = [&] {
        for (unsigned i = 0; i < 2000 && !d.read(mp1 + kRespReg); ++i) d.delay(1000);
        return d.read(mp1 + kRespReg);
    };
    if (!poll()) return 0;
    d.write(mp1 + kRespReg, 0);
    d.write(mp1 + kParamReg, param);
    d.write(mp1 + kMsgReg, msg);
    const uint32_t resp = poll();
    if (out) *out = d.read(mp1 + kParamReg);
    return resp;
}

static bool running_features(Device& d, SmuState& s) {
    uint32_t lo = 0, hi = 0;
    if (smu_message(d, kRunningLow, 0, &lo) != kRespOk || smu_message(d, kRunningHigh, 0, &hi) != kRespOk) return false;
    s.features = lo | uint64_t{hi} << 32;
    return true;
}

const char* smu_start(Device& d, uint64_t vram_size, SmuState& s) {
    if (!d.ip.base(kHwMp1, 0)) return "SMU register base";
    // Navi 33 reads MP1_FIRMWARE_FLAGS as 0 through RSMU while the PMFW
    // answers its mailbox. Its version reply proves the firmware is running.
    s.flags = pcie_read(d, kFirmwareFlags / 4u);
    s.scpm = scpm_status(d, vram_size);
    if ((s.response = smu_message(d, kGetSmuVersion, 0, &s.version)) != kRespOk) return "SMU firmware not running";
    if (!running_features(d, s)) return "SMU feature status";
    if (!(s.features >> kGfxImu & 1u)) {
        if (!s.scpm && ((s.response = smu_message(d, kAllowedHigh, static_cast<uint32_t>(kAllowed >> 32))) != kRespOk ||
                        (s.response = smu_message(d, kAllowedLow, static_cast<uint32_t>(kAllowed))) != kRespOk))
            return "SMU allowed features";
        if ((s.response = smu_message(d, kEnableAll, 0)) != kRespOk) return "SMU feature enable";
        if (!running_features(d, s)) return "SMU feature status";
        if (!(s.features >> kGfxImu & 1u)) return "SMU GFX IMU feature off";
    }
    // The driver accesses GC registers at any time: keep the GC powered.
    if (s.features >> kGfxOff & 1u && (s.response = smu_message(d, kDisallowGfxOff, 0)) != kRespOk)
        return "SMU GFXOFF";
    return nullptr;
}

} // namespace fb::rdna
