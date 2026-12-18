// AMD DCN 3.2 display controller (scanout flips, EDID, modesetting).
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/vec.h"
#include "drivers/common/mode.h"

namespace fb::rdna {

struct Device;

struct DcnState {
    bool active = false;
    uint32_t base = 0;      // kHwDmu segment 2 base (in dwords)
    uint32_t pipe = 0;      // active OTG/HUBP/DSCL pipe index (0..3)
    uint32_t flips = 0;
    uint32_t modesets = 0;
    uint32_t fb_off = 0;    // boot framebuffer offset from VRAM base
    uint32_t boot_w = 0, boot_h = 0; // native boot OTG active geometry
    uint32_t max_clock = 340000; // kHz
    int8_t edid_src = 0;    // 0=none, 1=DP AUX, 2=DDC GPIO
    uint8_t edid_port = 0;
    modes::EdidInfo edid{};
};

void dcn_init(Device& d, uint32_t boot_fb_off);
void dcn_status(const Device& d, gpu::Vec<char>& out);

} // namespace fb::rdna
