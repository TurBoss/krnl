// NVIDIA Tegra20/30 board data of the GPU blocks as the HAL passes it (block address, HDMI hotplug pin)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/platform.h"

namespace fb::tegra {

// The only place that knows where the HAL puts them (hal/arm/tegra/platform.h tag_phys, hdmi_wiring): until
// PlatformDevInfo carries a physical address and board pins, mac[0..3] and mac[4..5] of kPlatformTegra devices
inline uint32_t block_phys(const abi::PlatformDevInfo& d) {
    return uint32_t{d.mac[0]} | uint32_t{d.mac[1]} << 8 | uint32_t{d.mac[2]} << 16 | uint32_t{d.mac[3]} << 24;
}

struct BoardPin {
    bool valid = false;
    uint32_t pin = 0;
    bool active_low = false;
};
inline BoardPin hpd_pin(const abi::PlatformDevInfo& d) { return {(d.mac[5] & 2u) != 0, d.mac[4], (d.mac[5] & 1u) != 0}; }

} // namespace fb::tegra
