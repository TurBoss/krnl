// Host checks for the native raster path's index scan
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "host_alloc.h"
#include "drivers/amd-rdna/rdna_raster.cc" // VertexRange

#include <cassert>
#include <cstdio>
#include <initializer_list>

// Restarts are not drawn natively; with a restart index the index type cannot hold, 0xff and 0xffff are vertices
// (GL 4.6 section 10.3.6)
static void restart_index() {
    using namespace fb::rdna;
    Device dev{};
    dev.render_bytes = 1u << 20;
    Frame f{dev};
    alignas(4) static uint8_t buf[16];
    P::Draw dr;
    dr.indexed = true, dr.count = 3;
    for (uint32_t bytes : {1u, 2u})
        for (uint32_t ri : {0xffffffffu, bytes == 1 ? 0xffu : 0xffffu}) {
            const uint16_t idx16[3] = {0, 0xffff, 1};
            const uint8_t idx8[3] = {0, 0xff, 1};
            __builtin_memcpy(buf, bytes == 1 ? static_cast<const void*>(idx8) : idx16, 3 * bytes);
            P::IndexBuffer ib;
            ib.mem = {reinterpret_cast<uintptr_t>(buf), 3 * bytes};
            ib.index_bytes = bytes, ib.restart = true, ib.restart_index = ri;
            const bool fits = ri != 0xffffffffu;
            VertexRange range;
            assert(range.init(f, dr, ib) == !fits);
            if (!fits) assert(range.first == 0 && range.count == (bytes == 1 ? 0x100u : 0x10000u));
        }
}

int main() {
    restart_index();
    std::puts("RDNA raster tests passed");
}
