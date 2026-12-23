// BC6H and BC7 textures of intel-xe draws (part of xe_test.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void test_bptc(sim::Sim& s, FbDev* fb) {
    section("BC6H and BC7 textures");
    using F = abi::PipeFmt;
    Device& d = dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK(caps.features2 & abi::kPipeFeat2TexBptc);
    const S::Module fs_ir = draw_fs(), vs_ir = draw_vs();
    gpu::pipe::State st;
    st.vs = fb->pipe_shader_create(fb, vs_ir), st.fs = fb->pipe_shader_create(fb, fs_ir), st.fs_ir = &fs_ir, st.vs_ir = &vs_ir;
    CHECK(st.vs && st.fs);
    st.ncolor = 1;
    gpu::pipe::Surface& c = st.color[0];
    c.width = 100, c.height = 70, c.fmt = F::kR8G8B8A8Unorm, c.layers = 1, c.mem = {80u << 20, 512 * 70}, c.pitch = 512;
    st.vp = {0, 0, 100, 70, 0, 1};
    float k4[8] = {1, 1, 1, 1};
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(k4), st.cb[0][0].bytes = sizeof(k4), st.cb[1][0] = st.cb[0][0];
    st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, F::kR32G32B32A32Float, 16};
    st.nattrib = 2;
    gpu::pipe::Draw dr;
    dr.count = 3;
    const struct {
        F fmt;
        const char* name;
    } k[] = {{F::kBc6hUfloat, "BC6H_UF16"}, {F::kBc6hSfloat, "BC6H_SF16"}, {F::kBc7Unorm, "BC7_UNORM)"}, {F::kBc7Srgb, "BC7_UNORM_SRGB"}, {F::kBc3Unorm, "BC3_UNORM)"}};
    for (uint32_t i = 0; i < 5; ++i) {
        CHECK_EQ(fb->pipe_fmt_caps(fb, k[i].fmt), abi::kFmtCapFilter);
        gpu::pipe::Texture& t = st.tex[1][0].tex;
        t = {};
        t.fmt = k[i].fmt, t.target = abi::PipeTexTarget::k2DArray, t.width = 70, t.height = 35, t.depth = 3, t.levels = 3, t.serial = 900 + i;
        t.mem = {(90u + i) << 20, gpu::pipe::linear_size(t.fmt, t.target, t.width, t.height, t.depth, t.levels, 1)};
        CHECK_EQ(t.mem.size, (18u * 9 + 9 * 5 + 5 * 2) * 16 * 3);
        CHECK(fb->pipe_draw_supported(fb, st, dr) && fb->pipe_draw(fb, st, dr) && gpu_idle(d));
        const std::string b = decode(s, s.rcs.batches.back());
        check_batch(b, 1);
        const auto sf = ps_surfaces(s, b, 0);
        CHECK_EQ(sf.size(), 9u);
        if (sf.size() != 9) continue;
        if (!has_str(sf[8] + " ", k[i].name)) printf("%s", sf[8].c_str());
        CHECK(has_str(sf[8] + " ", k[i].name));
        CHECK_STR(field(sf[8], "Width"), "69");
        CHECK_STR(field(sf[8], "Height"), "34");
    }
    fb->pipe_shader_destroy(fb, st.vs), fb->pipe_shader_destroy(fb, st.fs);
    fb->hw_wait_idle(fb);
}
