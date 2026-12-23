// Host check of the Rogue texture state of the screen format X8B8G8R8
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/pvr-rogue/pipe.cc"

#include <cassert>
#include <cstdio>

namespace pvr::rogue::rt {
bool host_to_gpu(uintptr_t host, uint64_t, uint64_t& gpu) { return gpu = host, true; }
} // namespace pvr::rogue::rt

int main() {
    namespace R = pvr::rogue;
    P::TexBinding tb;
    tb.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tb.tex.width = tb.tex.height = 16, tb.tex.levels = 1;
    tb.tex.mem = {0x100000, 16 * 16 * 4};
    R::raster::TextureState rgba, xbgr;
    const char* why = nullptr;
    assert(make_texture_state(tb, rgba, why));
    tb.tex.fmt = abi::PipeFmt::kX8B8G8R8Unorm;
    assert(make_texture_state(tb, xbgr, why));
    // bytes X, B, G, R of U8U8U8U8: red from source 3, green 2, blue 1, alpha one
    assert(xbgr.image_word0 == R::tex_image_word0(16, 16, R::kTexFmtU8U8U8U8, R::kTexSwizSrc3, R::kTexSwizSrc2, R::kTexSwizSrc1, R::kTexSwizOne));
    assert(xbgr.image_word1 == rgba.image_word1);
    assert(hook_fmt_caps(nullptr, abi::PipeFmt::kX8B8G8R8Unorm) == (abi::kFmtCapFilter | abi::kFmtCapTexture));
    assert(!hook_fmt_caps(nullptr, abi::PipeFmt::kB8G8R8Unorm) && !hook_fmt_caps(nullptr, abi::PipeFmt::kB2G3R3Unorm));
    tb.tex.fmt = abi::PipeFmt::kB8G8R8Unorm;
    assert(!make_texture_state(tb, xbgr, why));
    std::puts("rogue tex test passed");
}
