// Qualcomm Adreno 7xx render GPU: platform probe and attach to the display device
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/fb_drv.h"
#include "drivers/qcom-adreno/chip.h"

#include "abi/platform.h"
#include "common/klog.h"
#include "common/pci_client.h"

// Render only: the display stays with its own driver (boot framebuffer or a future DPU/MDSS driver). The GPU needs
// the services of platform.h, which no krnl HAL provides yet; until then the probe reports the chip and stops.
namespace fb::adreno {
namespace {

struct State {
    const ChipInfo* chip = nullptr;
    uint32_t chip_id = 0;
};
State g_state;

void put(gpu::Vec<char>& out, const char* s) {
    while (*s) (void)out.push(*s++);
}

void status(FbDev*, gpu::Vec<char>& out) {
    put(out, " gpu=adreno-");
    put(out, g_state.chip ? g_state.chip->name : "unknown");
    put(out, " id=0x");
    for (int i = 28; i >= 0; i -= 4) (void)out.push("0123456789abcdef"[(g_state.chip_id >> i) & 0xfu]);
    put(out, " state=no-platform-services");
}

} // namespace
} // namespace fb::adreno

namespace fb {

void attach_qcom_adreno(abi::IoRing& ring, FbDev& display) {
    using namespace adreno;
    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& info) {
        uint32_t id = 0;
        if (!parse_compatible(info.compat, sizeof(info.compat), id) || !find_chip(id)) {
            usr::KlogLine(ring).s("[qcom-adreno] unsupported GPU ").s(info.compat[0] ? info.compat : "?");
            return true;
        }
        g_state.chip = find_chip(id), g_state.chip_id = id;
        usr::KlogLine(ring).s("[qcom-adreno] Adreno ").s(g_state.chip->name).s(" chip 0x").x(id, 8)
            .s(": no GMU, RPMh and SMMU services from the platform yet");
        display.hw_info = "adreno-no-platform-services";
        if (!display.hw_status) display.hw_status = status;
        return false;
    }, abi::kPlatformQcomAdreno);
}

} // namespace fb
