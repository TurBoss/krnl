// CAPS_OUT=file: PipeCaps, then the number of formats and the caps of each, as gl_glsl_test caps reads them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
int dump_caps(Device& d, const char* path) {
    abi::PipeCaps caps{};
    d.pipe_caps(&d, caps);
    FILE* f = std::fopen(path, "wb");
    if (!f) return 1;
    const uint32_t n = static_cast<uint32_t>(abi::PipeFmt::kCount);
    std::fwrite(&caps, sizeof(caps), 1, f), std::fwrite(&n, 4, 1, f);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t c = d.pipe_fmt_caps(&d, static_cast<abi::PipeFmt>(i));
        std::fwrite(&c, 4, 1, f);
    }
    return std::fclose(f) ? 1 : 0;
}
