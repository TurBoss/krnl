// Evergreen display readback. Offsets from Linux radeon/evergreen_reg.h and evergreend.h.
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/fb_drv.h"

namespace fb::juniper {

// gpu-srv reports offsets relative to the first pixel handed to the driver.
// Read the surface and stride independently of the boot display description.
template<class Read>
void display_status(Read read, uint64_t span, uint64_t boot_offset, gpu::Vec<char>& out) {
    constexpr uint32_t offsets[] = {0, 0xc00, 0x9800, 0xa400, 0xb000, 0xbc00};
    if (span < 0x6e9c) return;
    const uint32_t location = read(0x2024);
    if (location == UINT32_MAX) return;
    const uint64_t origin = (uint64_t{location & 0xffffu} << 24) + boot_offset;
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        const auto off = offsets[i];
        if (span < off + 0x6e9c) break;
        const auto control = read(off + 0x6e70);
        if ((control & 0x1000001u) != 1 || (read(off + 0x6e74) & 0x100u) || !(read(off + 0x6800) & 1u)) continue;
        const auto format = read(off + 0x6804);
        const uint64_t address = (uint64_t{read(off + 0x681c) & 0xffu} << 32) | (read(off + 0x6810) & 0xffffff00u);
        const uint32_t pitch = read(off + 0x6818);
        char buf[96];
        size_t n = usr::append_str(buf, 0, " crtc=");
        n = usr::append_uint(buf, n, i);
        n = usr::append_str(buf, n, " frames=");
        n = usr::append_uint(buf, n, read(off + 0x6e98));
        n = usr::append_str(buf, n, " scanout=");
        if ((format & 3u) != 2 || ((format >> 20) & 7u) > 1 || read(off + 0x6824) || read(off + 0x6828) ||
            address < origin || address - origin > UINT32_MAX || !pitch || pitch > UINT32_MAX / 4) {
            n = usr::append_str(buf, n, "unknown");
        } else {
            n = usr::append_uint(buf, n, static_cast<uint32_t>(address - origin));
            buf[n++] = ':';
            n = usr::append_uint(buf, n, pitch * 4);
        }
        (void)out.append(buf, n);
        return;
    }
}

} // namespace fb::juniper
