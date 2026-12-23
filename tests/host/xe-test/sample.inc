// Fragment shader dispatch state of sample shading (part of xe_test.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void test_sample_shading(sim::Sim& s, FbDev* fb) {
    fb::xe::Device& d = fb::xe::dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK(caps.features2 & abi::kPipeFeat2SampleShading);
    const S::Module vs_ir = draw_vs(), plain = draw_fs();
    // 0: per sample by the state only, 1: position input, 2: interpolation at a sample, 3: masks, 4: sample input
    S::Module fs[5];
    for (uint32_t k = 0; k < 5; ++k) {
        S::Module& m = fs[k];
        m = draw_fs();
        const uint32_t t = m.temp();
        S::Dst o = S::odst(0);
        if (k == 1) m.emit(S::Op::kMov, o, S::isrc(m.input(S::Sem::kSamplePos, 0, S::Interp::kFlat)));
        if (k == 2) m.emit(S::Op::kInterpS, o, S::isrc(0), S::msrc(m.imm_u(1, 0, 0, 0)));
        if (k == 3) {
            m.emit(S::Op::kMov, S::rdst(t), S::isrc(m.input(S::Sem::kSampleMask, 0, S::Interp::kFlat)));
            m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kSampleMask)), S::rsrc(t));
        }
        if (k == 4) m.inputs[0].sample = true;
    }
    CHECK(plain.inputs[0].interp == S::Interp::kSmooth);
    gpu::pipe::State st;
    st.vs = fb->pipe_shader_create(fb, vs_ir), st.vs_ir = &vs_ir;
    CHECK(st.vs);
    st.ncolor = 1;
    gpu::pipe::Texture tx;
    tx.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tx.target = abi::PipeTexTarget::k2DMS, tx.width = 100, tx.height = 70;
    gpu::pipe::Surface& c = st.color[0];
    c.width = 100, c.height = 70, c.fmt = tx.fmt, c.layers = 1;
    st.vp = {0, 0, 100, 70, 0, 1}, st.rs.flags = abi::kPipeRsFrontCcw | abi::kPipeRsMultisample;
    float k4[8] = {1, 1, 1, 1};
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(k4), st.cb[0][0].bytes = sizeof(k4), st.cb[1][0] = st.cb[0][0];
    st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
    st.nattrib = 2;
    gpu::pipe::Draw dr;
    dr.count = 3, dr.instances = 1;
    for (uint32_t n : {1u, 4u, 8u})
        for (uint32_t k = 0; k < 5; ++k)
            for (uint32_t frac = 0; frac < 2; ++frac) {
                tx.samples = c.samples = static_cast<uint8_t>(n), c.mem = {80u << 20, 0}, c.pitch = n > 1 ? 0 : 512;
                c.mem.size = n > 1 ? fb->pipe_tex_size(fb, tx) : 512 * 70;
                st.ms.min_shading = frac ? 1.0f : 0.0f;
                st.fs = fb->pipe_shader_create(fb, fs[k]), st.fs_ir = &fs[k];
                CHECK(st.fs && fb->pipe_draw(fb, st, dr) && gpu_idle(d));
                const std::string t = decode(s, s.rcs.batches.back());
                const bool ps = n > 1 && (frac || k == 1 || k == 4);
                eu::CgOptions o;
                o.samples = n, o.sample_pos = gpu::pipe::sample_positions(n), o.per_sample = frac;
                eu::Program p;
                const char* err = nullptr;
                CHECK(eu::compile(fs[k], o, p, &err) && p.per_sample == ps && p.simd16);
                const size_t at = cmd_at(t, "3DSTATE_PS"), e = cmd_at(t, "3DSTATE_PS_EXTRA");
                CHECK(at != std::string::npos && e != std::string::npos);
                CHECK_STR(field(t, "8 Pixel Dispatch Enable", at), ps ? "false" : "true");
                CHECK_STR(field(t, "16 Pixel Dispatch Enable", at), "true");
                CHECK_EQ(hex_field(t, "Dispatch GRF Start Register For Constant/Setup Data 0", at), ps ? p.grf_start16 : p.grf_start);
                CHECK(has_str(field(t, "Position XY Offset Select", at), ps && k == 1 ? "POSOFFSET_SAMPLE" : "POSOFFSET_NONE"));
                CHECK_STR(field(t, "Pixel Shader Is Per Sample", e), ps ? "true" : "false");
                CHECK_STR(field(t, "Pixel Shader Pulls Bary", e), k == 2 && n > 1 ? "true" : "false");
                CHECK(has_str(field(t, "Input Coverage Mask State", e), k == 3 ? "NORMAL" : "NONE"));
                CHECK_STR(field(t, "oMask Present to Render Target", e), k == 3 ? "true" : "false");
                const size_t wm = cmd_at(t, "3DSTATE_WM");
                CHECK_EQ(hex_field(t, "Barycentric Interpolation Mode", wm), p.bary_mask);
                CHECK_EQ(p.bary_mask, ps ? 4u : 1u);
                uint32_t size = 0;
                const uint64_t ksp = hex_field(t, "Instruction Base Address") + hex_field(t, "Kernel Start Pointer 0", at);
                const void* code = dec_lookup(&s, true, ksp, &size);
                const uint32_t from = ps ? p.simd16 / 4 : 0;
                CHECK(code && !memcmp(code, p.code.data() + from, (p.code.size() - from) * 4));
                fb->pipe_shader_destroy(fb, st.fs);
            }
    fb->pipe_shader_destroy(fb, st.vs);
    fb->hw_wait_idle(fb);
    fb->hw_vram_free(fb, 80u << 20, 4u << 20);
}
