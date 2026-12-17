// SMU 13 power management firmware messages for GFX11
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

namespace fb::rdna {

struct Device;

struct SmuState {
    uint32_t flags = 0, version = 0, scpm = 0, response = 0;
    uint64_t features = 0;
};

// Send one message through the MP1 mailbox. Returns the SMU response code,
// 1 on success, and the returned parameter in *out.
uint32_t smu_message(Device& d, uint32_t msg, uint32_t param, uint32_t* out = nullptr);

// Enable the SMU features after the PSP started the PMFW. The GFX IMU
// feature powers up the GC, which the RLC autoload waits for. Without
// SCPM the driver selects the allowed features, with SCPM the PSP does.
const char* smu_start(Device& d, uint64_t vram_size, SmuState& s);

} // namespace fb::rdna
