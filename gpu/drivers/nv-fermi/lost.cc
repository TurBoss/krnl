// NVIDIA GF100 lost channel: queued work is lost, the device stays lost (FbDev::hw_lost) without channel recovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "nvf.h"

namespace fb::nvf {

void chan_lost(Device& d) {
    Chan& c = d.chan;
    if (c.lost) return;
    // Queued work is lost: work without a fence takes the next sequence, all fences count as reached
    c.lost = true;
    d.base.hw_lost = true;
    const uint32_t hung = fence_value(d) + 1;
    if (c.work) ++c.seq, c.work = false;
    const bool named = static_cast<int32_t>(c.seq - hung) >= 0;
    if (d.base.gpu_reset) d.base.gpu_reset(&d.base, {false, named, 0u, hung, c.seq});
}

void accel_lost(Device& d) {
    chan_lost(d);
    FbDev& b = d.base;
    if (!b.hw_2d_accel && !b.hw_3d_accel) return;
    b.hw_2d_accel = b.hw_3d_accel = b.hw_dual_tex = b.hw_warp1 = b.hw_tex16 = b.hw_stencil = false;
    b.hw_fill_rect = nullptr;
    b.hw_blit_2d = nullptr;
    b.hw_blit_mono1bpp = nullptr;
    b.hw_wait_idle = nullptr;
    b.hw_upload_tex = nullptr;
    b.hw_clear_z16 = nullptr;
    b.hw_clear_z24s8 = nullptr;
    b.hw_draw_tex_tris_f = nullptr;
    b.hw_draw_dual_tex_tris_f = nullptr;
    b.hw_set_3d_state = nullptr;
    b.hw_set_alpha_func = nullptr;
    b.hw_set_fog = nullptr;
    b.hw_set_stencil = nullptr;
    b.hw_set_z_format = nullptr;
    b.hw_set_tex_meta = nullptr;
    // The pipe hooks stay: the driver has them from its start, gpu-srv calls none of them while hw_lost
    d.log("accel: channel lost, 2D and 3D acceleration disabled");
}

} // namespace fb::nvf
