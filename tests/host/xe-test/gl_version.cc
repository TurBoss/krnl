// The version libGL reports on a device with the caps in a file that xe_test wrote (XE_CAPS=file xe_test)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main gl_glsl_main
#include "../gl-glsl-test/gl_glsl_test.cc"
#undef main
#include "gl/gl_ext.cc" // for its tables

static abi::PipeCaps g_file_caps;
static std::vector<uint32_t> g_file_fmts;

int main(int argc, char** argv) {
    FILE* f = argc > 1 ? std::fopen(argv[1], "rb") : nullptr;
    if (!f || std::fread(&g_file_caps, sizeof(g_file_caps), 1, f) != 1) return std::printf("no caps\n"), 1;
    g_file_fmts.resize(size_t(abi::PipeFmt::kCount));
    const bool all = std::fread(g_file_fmts.data(), 4, g_file_fmts.size(), f) == g_file_fmts.size() && std::fgetc(f) == EOF;
    std::fclose(f);
    if (!all) return std::printf("caps of another build\n"), 1;
    for (const bool doubles : {true, false}) {
        if (!doubles) g_file_caps.features2 &= ~abi::kPipeFeat2Doubles;
        g_hw = true;
        g_dev.pipe_caps = [](fb::FbDev*, abi::PipeCaps& c) { c = g_file_caps; };
        g_dev.pipe_fmt_caps = [](fb::FbDev*, abi::PipeFmt x) { return size_t(x) < g_file_fmts.size() ? g_file_fmts[size_t(x)] : 0u; };
        g_dev.pipe_draw = [](fb::FbDev*, gpu::pipe::State&, const gpu::pipe::Draw&) { return false; };
        g_dev.pipe_query_create = [](fb::FbDev*, auto...) -> gpu::pipe::Query* { return nullptr; };
        g_dev.pipe_query_destroy = [](fb::FbDev*, auto...) {};
        g_dev.pipe_query_begin = [](fb::FbDev*, auto...) { return false; };
        g_dev.pipe_query_end = [](fb::FbDev*, auto...) { return false; };
        g_dev.pipe_query_result = [](fb::FbDev*, auto...) { return fb::QueryState{}; };
        setup();
        std::printf("%s doubles: GL_VERSION %s, GLSL %s\n", doubles ? "with" : "without", reinterpret_cast<const char*>(glGetString(GL_VERSION)),
                    reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)));
        for (const auto v : kVersions) {
            if (meets(uint32_t(v))) continue;
            std::printf("  not %u:", unsigned(v));
            for (const auto& p : kParts)
                if (p.version == v && !has(p.need)) for (const auto& e : kExts) if (e.need == p.need) { std::printf(" %s", e.name); break; }
            for (const auto& l : kLimits)
                if (l.version == v && !meets(l)) {
                    GLint is = 0;
                    glGetIntegerv(l.pname, &is);
                    std::printf(" limit %x is %d", l.pname, is);
                }
            std::printf("\n");
        }
    }
    return 0;
}
