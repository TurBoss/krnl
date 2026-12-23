// Broadcom V3D bring-up check: an empty frame bins and renders a clear colour into memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/selftest.h"
#include "common/klog.h"
#include "drivers/bcm-v3d/frame.h"

namespace fb::v3d {

namespace {

constexpr uint32_t kSize = 64, kClear = 0xff3366ccu;
constexpr uint32_t kOutRgba8 = 27, kInternal8 = 2, kTypeClamp8 = 8; // v3d_packet.xml enums
constexpr uint32_t kBclBytes = 4096, kRclBytes = 16384, kTileBytes = 4096;

struct Buffers {
    Bo cl, target, tile_alloc, tile_state;
    void free(Device& d) {
        bo_free(d, cl), bo_free(d, target), bo_free(d, tile_alloc), bo_free(d, tile_state);
    }
};

} // namespace

bool selftest(Device& d, Queue& q) {
    const uint32_t ver = d.ver();
    Attachment color;
    color.io.buffer = cl::kRt0, color.io.format = cl::kRaster, color.io.image_format = kOutRgba8;
    color.io.height_in_ub_or_stride = kSize * 4;
    color.rt.bpp = cl::kBpp32, color.rt.type = ver >= 71 ? kTypeClamp8 : kInternal8;
    color.rt.clear[0] = kClear;
    color.store = color.clear = true;
    Frame f;
    f.width = f.height = kSize, f.rts = 1, f.color = &color;
    f.draw_x1 = f.draw_y1 = kSize;
    const FrameLayout l = frame_layout(ver, f);

    Buffers b;
    bool ok = bo_alloc(d, kBclBytes + kRclBytes + kTileBytes, b.cl) && bo_alloc(d, kSize * kSize * 4, b.target) &&
              bo_alloc(d, l.mem.tile_alloc, b.tile_alloc) && bo_alloc(d, l.mem.tile_state, b.tile_state);
    if (!ok) {
        usr::KlogLine(*d.ring).s("bcm-v3d: self test: no memory");
        b.free(d);
        return false;
    }
    color.io.addr = b.target.gpu;
    f.tile_alloc = b.tile_alloc.gpu, f.tile_alloc_bytes = b.tile_alloc.bytes, f.tile_state = b.tile_state.gpu;
    uint32_t* px = reinterpret_cast<uint32_t*>(b.target.cpu);
    for (uint32_t i = 0; i < kSize * kSize; ++i) px[i] = 0xdeadbeefu;

    cl::Writer bw(b.cl.cpu, b.cl.gpu, kBclBytes);
    cl::Writer rw(b.cl.cpu + kBclBytes, b.cl.gpu + kBclBytes, kRclBytes);
    cl::Writer tw(b.cl.cpu + kBclBytes + kRclBytes, b.cl.gpu + kBclBytes + kRclBytes, kTileBytes);
    ok = bcl_begin(bw, ver, f, l) && bcl_end(bw, ver) && rcl(rw, tw, ver, f, l);
    Job j;
    j.bin_start = bw.start(), j.bin_end = bw.here();
    j.tile_alloc = f.tile_alloc, j.tile_alloc_bytes = f.tile_alloc_bytes, j.tile_state = f.tile_state;
    j.render_start = rw.start(), j.render_end = rw.here();
    bool lost = false;
    j.lost = &lost;
    const uint32_t seq = ok ? submit(d, q, j) : 0;
    ok = seq && wait(d, q, seq, 1000000u) && !lost;
    uint32_t wrong = 0, first = 0;
    for (uint32_t i = 0; ok && i < kSize * kSize; ++i)
        if (px[i] != kClear && !wrong++) first = i;
    usr::KlogLine log(*d.ring);
    log.s("bcm-v3d: self test ");
    if (!seq) log.s("not submitted");
    else if (!ok) log.s("timed out, bin CA ").x(d.core_rd(core::ct_ca(0))).s(" render CA ").x(d.core_rd(core::ct_ca(1)));
    else if (wrong) log.s("wrong pixels ").u(wrong).s(", first ").u(first).s(" = ").x(px[first]);
    else log.s("passed, tile ").u(l.tile.w).s("x").u(l.tile.h);
    if (seq && !passed(q, seq)) stop_all(d, q); // nothing may write the buffers after they are gone
    j.lost = nullptr;
    b.free(d);
    return ok && !wrong;
}

} // namespace fb::v3d
