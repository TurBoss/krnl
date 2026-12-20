// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Shared AMD/ATI AVIVO/DCE/DCN DC_GPIO_DDC I2C bit-bang EDID probing helper.
#pragma once

#include <stdint.h>

#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"

namespace fb::amd_common {

// AMD DC_GPIO_DDC register layout (4 consecutive 32-bit registers: MASK=+0, A=+4, EN=+8, Y=+12).
// Bit 0 = SCL, bit 8 = SDA (active-low open-drain via EN).
struct DdcGpioCtx {
    uintptr_t mmio;
    uintptr_t mask_reg;
};

inline void ddc_gpio_set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    const auto* c = reinterpret_cast<const DdcGpioCtx*>(ctx);
    mmio_w32(c->mmio, c->mask_reg + 0x0u, (1u << 0) | (1u << 8)); // MASK
    mmio_w32(c->mmio, c->mask_reg + 0x4u, 0u);                     // A = drive 0 when EN=1
    uint32_t en = 0u;
    if (!scl_hi) en |= (1u << 0);
    if (!sda_hi) en |= (1u << 8);
    mmio_w32(c->mmio, c->mask_reg + 0x8u, en);                     // EN
    (void)mmio_r32(c->mmio, c->mask_reg + 0x8u);
}

inline bool ddc_gpio_get_sda(void* ctx) {
    const auto* c = reinterpret_cast<const DdcGpioCtx*>(ctx);
    return (mmio_r32(c->mmio, c->mask_reg + 0xCu) & (1u << 8)) != 0u;
}

inline bool ddc_gpio_get_scl(void* ctx) {
    const auto* c = reinterpret_cast<const DdcGpioCtx*>(ctx);
    return (mmio_r32(c->mmio, c->mask_reg + 0xCu) & (1u << 0)) != 0u;
}

inline constexpr i2c::BitBangOps kDdcGpioI2cOps = {ddc_gpio_set_lines, ddc_gpio_get_sda, ddc_gpio_get_scl};

inline bool probe_edid_ddc_gpio(uintptr_t mmio, uintptr_t mask_reg, EdidModeInfo* out, const char* name = "AMD DDC") {
    DdcGpioCtx ctx{mmio, mask_reg};
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &kDdcGpioI2cOps, &ctx, name);
    return edid_read(ddc.ad, out);
}

} // namespace fb::amd_common
