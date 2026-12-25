// The support check can lend a draw plan only to its immediate marked draw.
// SPDX-License-Identifier: GPL-2.0-only
#include "host_alloc.h"
#include "drivers/amd-rdna/rdna_pipe3d.cc"
#include "drivers/amd-rdna/rdna_pipe3d_draw.cc" // Plan, PendingPlan, linear_ms_plane, indices

#include <cassert>
#include <initializer_list>

namespace fb::rdna { // the ring is idle
void Device::delay(uint32_t) const {}
bool Device::wait(uint32_t, uint32_t, uint32_t, uint32_t) const { return true; }
} // namespace fb::rdna

// A restart index the index type cannot hold never restarts (GL 4.6 section 10.3.6): the hardware reading the
// indices has its restart off then
static void restart_index() {
    using namespace fb::rdna;
    Device dev{};
    dev.render_bytes = 1u << 20;
    pipe3d::Frame f(dev);
    alignas(256) static uint8_t vram[1u << 20];
    dev.vram = reinterpret_cast<uintptr_t>(vram);
    alignas(4) static uint8_t buf[16];
    P::State st;
    P::Draw dr;
    dr.indexed = true, dr.count = 3;
    for (uint32_t bytes : {1u, 2u})
        for (uint32_t ri : {0xffffffffu, bytes == 1 ? 0xffu : 0xffffu}) {
            const uint16_t idx16[3] = {0, 0xffff, 1};
            const uint8_t idx8[3] = {0, 0xff, 1};
            __builtin_memcpy(buf, bytes == 1 ? static_cast<const void*>(idx8) : idx16, 3 * bytes);
            st.ib.mem = {reinterpret_cast<uintptr_t>(buf), 3 * bytes};
            st.ib.index_bytes = bytes, st.ib.restart = true, st.ib.restart_index = ri;
            const bool fits = ri != 0xffffffffu;
            DrawState s;
            int64_t base = 0;
            assert(indices(f, st, dr, s, base) && s.restart == fits);
            if (bytes == 2) assert(s.index_bytes == 2 && (!fits || s.restart_index == 0xffff));
            else { // widened copy: restarts as ~0
                assert(s.index_bytes == 4 && s.index_mc < sizeof(vram));
                assert(abi::rd_le32(vram + s.index_mc + 4) == (fits ? ~0u : 0xffu));
            }
        }
}

int main() {
    using namespace fb::rdna;
    restart_index();
    Device dev{};
    P::Texture t{};
    t.target = abi::PipeTexTarget::k2D;
    t.fmt = abi::PipeFmt::kZ24UnormS8Uint;
    t.width = 1024, t.height = 256, t.depth = 1, t.samples = 4, t.levels = 1;
    t.use = abi::kTexUseSampled | abi::kTexUseTarget;
    assert(pipe_tex_size(&dev.base, t)); // 4 MiB still uses native tiles
    t.width = 8200, t.height = 64;
    assert(pipe_tex_size(&dev.base, t));
    t.width = 4100, t.samples = 8;
    assert(pipe_tex_size(&dev.base, t));
    t.fmt = abi::PipeFmt::kZ32FloatS8X24Uint;
    assert(!pipe_tex_size(&dev.base, t)); // no native stencil copy for this format
    t.use = abi::kTexUseTarget;
    assert(pipe_tex_size(&dev.base, t)); // render-only depth stays native
    t.use |= abi::kTexUseSampled;
    t.fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    assert(pipe_tex_size(&dev.base, t)); // color stays native

    // Linear sample planes expose one layer including row padding.
    t.fmt = abi::PipeFmt::kZ24UnormS8Uint;
    t.target = abi::PipeTexTarget::k2DMS;
    t.row_align = 256;
    t.depth = 2, t.first_layer = 1, t.layers = 1;
    t.swizzle[1] = t.swizzle[2] = abi::kPipeSwzR, t.swizzle[3] = abi::kPipeSwz1;
    const uint32_t pitch = 16640, layer = pitch * 64 * 8;
    dev.base.vram_bytes = 2 * layer;
    t.mem = {0, 2 * layer};
    uint32_t words[8];
    assert(linear_ms_plane(dev, t, words));
    assert(words[0] == layer && words[2] == layer / 4);
    assert(words[4] == 4100 && words[5] == 64 && words[6] == pitch / 4 && words[7] == 65);
    t.stencil = true;
    assert(!linear_ms_plane(dev, t, words));
    t.swizzle[1] = t.swizzle[2] = abi::kPipeSwz0;
    assert(linear_ms_plane(dev, t, words) && words[7] == 67);
    t.fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    t.stencil = false;
    assert(!linear_ms_plane(dev, t, words));
    for (unsigned i = 0; i < 4; ++i) t.swizzle[i] = i;
    assert(linear_ms_plane(dev, t, words) && words[7] == 69);
    --t.mem.size;
    assert(!linear_ms_plane(dev, t, words));
    ++t.mem.size;
    t.driver_layout = true;
    assert(!linear_ms_plane(dev, t, words));

    P::State a, b;
    P::Draw dr;
    Plan out;
    PendingPlan pending{&a, Plan{.width = 128}};

    dr.supported = true;
    assert(pending.take(a, dr, out) && out.width == 128);
    assert(!pending.take(a, dr, out));

    pending.state = &a;
    dr.supported = false; // queries changed, or a separate draw after a probe
    assert(!pending.take(a, dr, out));
    dr.supported = true;
    assert(!pending.take(a, dr, out));

    pending.state = &a;
    assert(!pending.take(b, dr, out));
    assert(!pending.take(a, dr, out));
}
