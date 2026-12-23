// Viewport and scissor arrays of intel-xe draws (part of xe_test.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void test_viewports(sim::Sim& s, FbDev* fb) {
    section("viewport arrays");
    Device& d = dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK((caps.features2 & abi::kPipeFeat2MultiViewport) && (caps.features2 & abi::kPipeFeat2VertexLayer));
    S::Module vs_ir[2] = {draw_vs(), draw_vs()};
    const S::Module fs_ir = draw_fs();
    const uint32_t id = vs_ir[1].input(S::Sem::kInstanceId);
    S::Dst o = S::odst(vs_ir[1].output(S::Sem::kViewport));
    vs_ir[1].emit(S::Op::kMov, o, S::isrc(id));
    gpu::pipe::State st;
    gpu::pipe::Shader* vs[2] = {fb->pipe_shader_create(fb, vs_ir[0]), fb->pipe_shader_create(fb, vs_ir[1])};
    st.fs = fb->pipe_shader_create(fb, fs_ir), st.fs_ir = &fs_ir;
    CHECK(vs[0] && vs[1] && st.fs);
    st.ncolor = 1;
    gpu::pipe::Surface& c = st.color[0];
    c.width = 100, c.height = 70, c.fmt = abi::PipeFmt::kR8G8B8A8Unorm, c.layers = 1, c.mem = {80u << 20, 512 * 70}, c.pitch = 512;
    st.rs.flags = abi::kPipeRsFrontCcw | abi::kPipeRsClipHalfZ | abi::kPipeRsDepthClamp;
    float k4[8] = {1, 1, 1, 1};
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(k4), st.cb[0][0].bytes = sizeof(k4), st.cb[1][0] = st.cb[0][0];
    st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
    st.nattrib = 2;
    gpu::pipe::Draw dr;
    dr.count = 3, dr.instances = 16;
    for (uint32_t n : {1u, 2u, 5u, 16u})
        for (uint32_t k = 0; k < 2; ++k) {
            gpu::pipe::View v[16];
            for (uint32_t i = 0; i < n; ++i) {
                const float f = float(i);
                v[i].vp = {5 * f, 3 * f, 10 + f, i & 1 ? -8.0f : 8.0f, f / 16, (f + 1) / 16};
                v[i].scissor_en = i % 3 == 1, v[i].scissor = {i, 2 * i, 20 + i, i == 4 ? 0 : 30 - i};
            }
            st.vs = vs[k], st.vs_ir = &vs_ir[k];
            st.vp = v[0].vp, st.scissor_en = v[0].scissor_en, st.scissor = v[0].scissor, st.views = n;
            for (uint32_t i = 1; i < n; ++i) st.more_views[i - 1] = v[i];
            CHECK(fb->pipe_draw(fb, st, dr) && gpu_idle(d));
            const std::string t = decode(s, s.rcs.batches.back());
            CHECK_EQ(hex_field(t, "Maximum VP Index", cmd_at(t, "3DSTATE_CLIP")), k ? n - 1 : 0u);
            CHECK_STR(field(t, "Scissor Rectangle Enable", cmd_at(t, "3DSTATE_RASTER")), n > 1 ? "true" : "false");
            const uint64_t base = hex_field(t, "Dynamic State Base Address");
            auto state = [&](const char* cmd, const char* ptr, uint32_t align) {
                const size_t at = cmd_at(t, cmd);
                CHECK(at != std::string::npos);
                const uint64_t off = hex_field(t, ptr, at);
                CHECK(!(off % align));
                uint32_t size = 0;
                return static_cast<const uint32_t*>(dec_lookup(&s, true, base + off, &size));
            };
            const uint32_t* sf = state("3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP", "SF Clip Viewport Pointer", 64);
            const uint32_t* cc = state("3DSTATE_VIEWPORT_STATE_POINTERS_CC", "CC Viewport Pointer", 32);
            const uint32_t* sc = state("3DSTATE_SCISSOR_STATE_POINTERS", "Scissor Rect Pointer", 64);
            CHECK(sf && cc && sc);
            if (!sf || !cc || !sc) continue;
            auto fl = [](uint32_t x) { float f; memcpy(&f, &x, 4); return f; };
            for (uint32_t i = 0; i < n; ++i, sf += 16, cc += 2, sc += 2) {
                const gpu::pipe::Viewport& p = v[i].vp;
                CHECK(fl(sf[0]) == p.w / 2 && fl(sf[1]) == p.h / 2 && fl(sf[2]) == p.zfar - p.znear);
                CHECK(fl(sf[3]) == p.x + p.w / 2 && fl(sf[4]) == p.y + p.h / 2 && fl(sf[5]) == p.znear);
                const float y0 = p.h < 0 ? p.y + p.h : p.y, y1 = p.h < 0 ? p.y : p.y + p.h;
                CHECK(fl(sf[12]) == p.x && fl(sf[13]) == std::min(p.x + p.w, 100.0f) - 1);
                CHECK(fl(sf[14]) == std::max(y0, 0.0f) && fl(sf[15]) == std::min(std::max(y1, 0.0f), 70.0f) - 1);
                CHECK(fl(cc[0]) == p.znear && fl(cc[1]) == p.zfar);
                const gpu::pipe::Rect& r = v[i].scissor;
                if (!v[i].scissor_en) CHECK(sc[0] == 0 && sc[1] == 0xffffffffu);
                else if (!r.h) CHECK((sc[0] & 0xffff) > (sc[1] & 0xffff) && sc[0] >> 16 > sc[1] >> 16);
                else CHECK(sc[0] == (r.y << 16 | r.x) && sc[1] == ((r.y + r.h - 1) << 16 | (r.x + r.w - 1)));
            }
        }
    for (gpu::pipe::Shader* v : vs) fb->pipe_shader_destroy(fb, v);
    fb->pipe_shader_destroy(fb, st.fs);
    fb->hw_wait_idle(fb);
}
