// Host check of the GCN texture map of the screen formats
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-gcn/gcn_pipe_internal.h"
#include <cstdio>
using namespace fb::gcn::pipe_priv;
int main() {
    using F = gpu::pipe::PipeFmt;
    const ImgFmtDesc x = map_tex_fmt(F::kX8B8G8R8Unorm), b = map_tex_fmt(F::kB8G8R8A8Unorm);
    int bad = !(x.valid && !x.internal && x.data_fmt == b.data_fmt && x.num_fmt == b.num_fmt && x.bpp == 4);
    bad += !(x.swz[0] == 7 && x.swz[1] == 6 && x.swz[2] == 5 && x.swz[3] == 1);
    bad += map_tex_fmt(F::kB8G8R8Unorm).valid + map_tex_fmt(F::kB2G3R3Unorm).valid + map_cb_fmt(F::kX8B8G8R8Unorm).valid;
    std::printf("gcn fmt test: %s\n", bad ? "FAIL" : "PASS");
    return bad;
}
