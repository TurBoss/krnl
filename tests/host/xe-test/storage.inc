// Storage buffers of graphics stages in the intel-xe host test: surfaces, unbound buffers, ordering against writes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Adds the first vec4 of buffers 0, 5 and 15 to an output
static void add_storage(S::Module& m, uint32_t out) {
    const uint32_t t = m.temp(4);
    uint32_t k = 1;
    m.emit(S::Op::kMov, S::rdst(t), S::msrc(m.imm_f(0, 0, 0, 0)));
    for (uint32_t b : {0u, 5u, 15u}) {
        m.sbuf(b, false);
        m.emit(S::Op::kLdG, S::rdst(t + k), S::msrc(m.imm_u(0, 0, 0, 0))).unit = uint8_t(b);
        m.emit(S::Op::kAdd, S::rdst(t), S::rsrc(t), S::rsrc(t + k++));
    }
    m.emit(S::Op::kMov, S::odst(out), S::rsrc(t));
}

// Stores and images of fragment and vertex shaders: state, surfaces and the order of draws
static void test_stores(sim::Sim& s, FbDev* fb) {
    section("stores and images of graphics stages");
    Device& d = dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK_EQ(caps.max_gfx_images, 16u);
    CHECK_EQ(caps.features2 & (abi::kPipeFeat2FragmentStores | abi::kPipeFeat2VertexStores), abi::kPipeFeat2FragmentStores | abi::kPipeFeat2VertexStores);
    const S::Dst none{S::File::kNone, 15, false, 0, 0, S::kNoRel};
    S::Module vs_ir, vi_ir, store_ir, read_ir;
    for (S::Module* m : {&vs_ir, &vi_ir})
        m->stage = S::Stage::kVertex, m->emit(S::Op::kMov, S::odst(m->output(S::Sem::kPosition)), S::isrc(m->input(S::Sem::kGeneric, 0)));
    const uint32_t vt = vi_ir.temp();
    vi_ir.image(5, S::TexTarget::k2D, S::TexRet::kFloat, false);
    S::Inst& vl = vi_ir.emit(S::Op::kLdImg, S::rdst(vt), S::msrc(vi_ir.imm_u(1, 1, 0, 0)));
    vl.unit = 5, vl.target = S::TexTarget::k2D;
    vi_ir.emit(S::Op::kMov, S::odst(vi_ir.output(S::Sem::kGeneric, 0)), S::rsrc(vt));
    store_ir.stage = read_ir.stage = S::Stage::kFragment;
    store_ir.sbuf(2, true), store_ir.image(3, S::TexTarget::k2DArray, S::TexRet::kFloat, true);
    store_ir.emit(S::Op::kStG, none, S::msrc(store_ir.imm_u(0, 0, 0, 0)), S::msrc(store_ir.imm_u(1, 2, 3, 4))).unit = 2;
    S::Inst& si = store_ir.emit(S::Op::kStImg, none, S::msrc(store_ir.imm_u(1, 2, 1, 0)), S::msrc(store_ir.imm_f(1, 0, 1, 0)));
    si.unit = 3, si.target = S::TexTarget::k2DArray;
    read_ir.emit(S::Op::kTex, S::odst(read_ir.output(S::Sem::kColor)), S::msrc(read_ir.imm_f(0.5f, 0.5f, 0, 0))).target = S::TexTarget::k2D;
    S::Module early_ir;
    CHECK(early_ir.copy_header(store_ir));
    for (const S::Inst& i : store_ir.code) early_ir.code.push(i);
    early_ir.early_depth = true;
    gpu::pipe::State st;
    st.vs = fb->pipe_shader_create(fb, vs_ir), st.vs_ir = &vs_ir;
    gpu::pipe::Shader* const vi = fb->pipe_shader_create(fb, vi_ir);
    gpu::pipe::Shader* const fs[3] = {fb->pipe_shader_create(fb, store_ir), fb->pipe_shader_create(fb, read_ir), fb->pipe_shader_create(fb, early_ir)};
    CHECK(st.vs && vi && fs[0] && fs[1] && fs[2]);
    st.vp = {0, 0, 100, 70, 0, 1};
    st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 16;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
    st.gfx_sbuf[1][2] = {100u << 20, 4096};
    gpu::pipe::Texture& t = st.gfx_img[1][3].tex;
    t.mem = {110u << 20, 64 * 32 * 4 * 6}, t.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t.target = abi::PipeTexTarget::k2DArray;
    t.width = 64, t.height = 32, t.depth = 6, t.first_layer = 1, t.layers = 3;
    st.gfx_img[0][5].tex = t, st.gfx_img[0][5].tex.target = abi::PipeTexTarget::k2D, st.gfx_img[0][5].tex.depth = 1;
    st.gfx_img[0][5].tex.first_layer = st.gfx_img[0][5].tex.layers = 0, st.gfx_img[0][5].tex.mem = {130u << 20, 64 * 32 * 4};
    gpu::pipe::Draw dr;
    dr.count = 3;
    CHECK(gpu_idle(d));
    auto use = [&](uint32_t k) { st.fs = fs[k], st.fs_ir = k == 2 ? &early_ir : k ? &read_ir : &store_ir; };
    auto batches = [&](auto&& f) {
        const size_t b0 = s.rcs.batches.size();
        f();
        CHECK(gpu_idle(d));
        return s.rcs.batches.size() - b0;
    };
    auto draw = [&] { CHECK(fb->pipe_draw_supported(fb, st, dr) && fb->pipe_draw(fb, st, dr)); };
    for (const uint32_t k : {0u, 2u}) { // without any target: every pixel runs the shader
        use(k);
        CHECK_EQ(batches(draw), 1u);
        const std::string x = decode(s, s.rcs.batches.back());
        CHECK_EQ(count(x, "unknown instruction"), 0u);
        const size_t wm = cmd_at(x, "3DSTATE_WM"), pe = cmd_at(x, "3DSTATE_PS_EXTRA");
        CHECK(has_str(field(x, "Early Depth/Stencil Control", wm).c_str(), k ? "EDSC_PREPS" : "EDSC_PSEXEC"));
        CHECK(has_str(field(x, "Force Thread Dispatch Enable", wm).c_str(), "ForceON") == !k); // not allowed with PREPS
        CHECK_STR(field(x, "Pixel Shader Has UAV", pe), "true");
        const auto sf = ps_surfaces(s, x, 0);
        CHECK_EQ(sf.size(), eu::kBtImage + 1);
        if (sf.size() != eu::kBtImage + 1) continue;
        CHECK_EQ(hex_field(sf[eu::kBtBuf + 2], "Surface Base Address"), pool_gtt(d) + (100u << 20));
        CHECK(has_str(sf[eu::kBtImage], "R8G8B8A8_UNORM") && has_str(sf[eu::kBtImage], "SURFTYPE_BUFFER"));
        CHECK_EQ(hex_field(sf[eu::kBtImage], "Surface Base Address"), pool_gtt(d) + (110u << 20) + 64 * 32 * 4);
        // width, height, layers and the row of the image are pushed
        eu::Program p; // the push constants do not depend on the images
        const char* err = nullptr;
        CHECK(eu::compile(store_ir, eu::CgOptions{}, p, &err));
        uint32_t size = 0, at = ~0u;
        for (uint32_t q = 0; q < p.push.size(); ++q)
            if (p.push[q].binding == eu::kDriverCb && p.push[q].vec4 == 4) at = q;
        const auto* c = static_cast<const uint32_t*>(dec_lookup(&s, true, hex_field(x, "Buffer[3]", cmd_at(x, "3DSTATE_CONSTANT_PS")) + 16 * uint64_t{at}, &size));
        CHECK(at != ~0u && c && c[0] == 64 && c[1] == 32 && c[2] == 3 && c[3] == 64);
    }
    use(0);
    st.ncolor = 1;
    gpu::pipe::Surface& c = st.color[0];
    c.width = 100, c.height = 70, c.fmt = abi::PipeFmt::kR32G32B32A32Float, c.layers = 1, c.mem = {80u << 20, 1600 * 70}, c.pitch = 1600;
    // a draw sees what the one before stored, and only those that use the same memory are kept apart
    CHECK_EQ(batches([&] { draw(), draw(); }), 2u);
    CHECK_EQ(batches([&] { draw(), st.gfx_sbuf[1][2].vram += 4096, t.mem.vram += 64 * 32 * 4 * 6, draw(); }), 1u);
    st.gfx_sbuf[1][2].vram -= 4096, t.mem.vram -= 64 * 32 * 4 * 6;
    // the copy of a texture is made again once its level was written
    gpu::pipe::TexBinding& tb = st.tex[1][0];
    tb.tex = t, tb.tex.target = abi::PipeTexTarget::k2D, tb.tex.depth = 1, tb.tex.first_layer = tb.tex.layers = 0;
    tb.tex.mem = {(110u << 20) + 64 * 32 * 4, 64 * 32 * 4};
    tb.samp.min = tb.samp.mag = abi::PipeFilter::kNearest, tb.samp.mip = abi::PipeMipFilter::kNone;
    use(1);
    const size_t first = batches(draw), again = batches(draw);
    CHECK(again == 1 && first >= again);
    use(0);
    CHECK_EQ(batches(draw), 1u);
    use(1);
    CHECK_EQ(batches(draw), first);
    // vertex shaders read images
    st.vs = vi, st.vs_ir = &vi_ir;
    CHECK_EQ(batches(draw), 1u);
    const std::string x = decode(s, s.rcs.batches.back());
    CHECK_EQ(hex_field(x, "Binding Table Entry Count", cmd_at(x, "3DSTATE_VS")), eu::kBtImage + 1);
    CHECK(has_str(field(x, "Early Depth/Stencil Control", cmd_at(x, "3DSTATE_WM")).c_str(), "EDSC_NORMAL"));
    CHECK_STR(field(x, "Pixel Shader Has UAV", cmd_at(x, "3DSTATE_PS_EXTRA")), "false");
    fb->pipe_shader_destroy(fb, vi);
    for (gpu::pipe::Shader* f : fs) fb->pipe_shader_destroy(fb, f);
    fb->hw_wait_idle(fb);
}

static void test_storage(sim::Sim& s, FbDev* fb) {
    section("storage buffers of graphics stages");
    Device& d = dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK_EQ(caps.max_gfx_storage_bufs, 16u);
    CHECK_EQ(caps.max_storage_range, 0xfffffffcu);
    S::Module vs_ir, gs_ir, fs_ir, cs_ir;
    vs_ir.stage = S::Stage::kVertex, gs_ir.stage = S::Stage::kGeometry, fs_ir.stage = S::Stage::kFragment;
    vs_ir.emit(S::Op::kMov, S::odst(vs_ir.output(S::Sem::kPosition)), S::isrc(vs_ir.input(S::Sem::kGeneric, 0)));
    add_storage(vs_ir, vs_ir.output(S::Sem::kGeneric, 0));
    gs_ir.gs_in = gs_ir.gs_out = S::GsPrim::kTriangles, gs_ir.gs_max_vertices = 3;
    const uint32_t gp = gs_ir.input(S::Sem::kPosition), gop = gs_ir.output(S::Sem::kPosition), gg = gs_ir.output(S::Sem::kGeneric, 0);
    add_storage(gs_ir, gg);
    for (uint32_t v = 0; v < 3; ++v) gs_ir.emit(S::Op::kMov, S::odst(gop), S::gsrc(v, gp)), gs_ir.emit(S::Op::kEmit);
    add_storage(fs_ir, fs_ir.output(S::Sem::kColor));
    cs_ir.stage = S::Stage::kCompute, cs_ir.sbuf(1, true);
    cs_ir.emit(S::Op::kStG, {S::File::kNone, 15, false, 0, 0, S::kNoRel}, S::msrc(cs_ir.imm_u(0, 0, 0, 0)), S::msrc(cs_ir.imm_u(1, 2, 3, 4))).unit = 1;
    gpu::pipe::State st;
    st.vs = fb->pipe_shader_create(fb, vs_ir), st.fs = fb->pipe_shader_create(fb, fs_ir), st.cs = fb->pipe_shader_create(fb, cs_ir);
    gpu::pipe::Shader* gs = fb->pipe_shader_create(fb, gs_ir);
    CHECK(st.vs && st.fs && st.cs && gs);
    st.vs_ir = &vs_ir, st.fs_ir = &fs_ir, st.cs_ir = &cs_ir;
    st.ncolor = 1;
    gpu::pipe::Surface& c = st.color[0];
    c.width = 100, c.height = 70, c.fmt = abi::PipeFmt::kR32G32B32A32Float, c.layers = 1, c.mem = {80u << 20, 1600 * 70}, c.pitch = 1600;
    st.vp = {0, 0, 100, 70, 0, 1};
    st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 16;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
    gpu::pipe::Draw dr;
    dr.count = 3;
    const uint32_t stages[3] = {0, gpu::pipe::kStageGs, 1};
    const char* const names[3] = {"VS", "GS", "PS"};
    // a few bytes, more than 128 MiB, and nearly all of the memory
    const uint64_t size[3][2] = {{16, 4094}, {(128u << 20) + 20, 0x2c345678}, {0xb0000000, 4096}};
    for (uint32_t k = 0; k < 3; ++k) {
        st.gfx_sbuf[stages[k]][0] = {(100u + 10 * k) << 20, size[k][0]}, st.gfx_sbuf[stages[k]][15] = {((150u + 10 * k) << 20) + 256, size[k][1]};
        st.gfx_sbuf[stages[k]][3] = {1u << 20, 64}; // not read
    }
    for (uint32_t with_gs = 0; with_gs < 2; ++with_gs) {
        st.gs = with_gs ? gs : nullptr, st.gs_ir = with_gs ? &gs_ir : nullptr;
        CHECK(fb->pipe_draw_supported(fb, st, dr) && fb->pipe_draw(fb, st, dr) && gpu_idle(d));
        const std::string t = decode(s, s.rcs.batches.back());
        CHECK_EQ(count(t, "unknown instruction"), 0u);
        const uint64_t base = hex_field(t, "Surface State Base Address");
        for (uint32_t k = 0; k < 3; ++k) {
            if (k == 1 && !with_gs) continue;
            const std::string cmd = std::string("3DSTATE_") + names[k], ptr = std::string("Pointer to ") + names[k] + " Binding Table";
            CHECK_EQ(hex_field(t, "Binding Table Entry Count", cmd_at(t, cmd.c_str())), eu::kBtBuf + 16);
            uint32_t n = 0;
            const uint64_t bt = base + hex_field(t, ptr.c_str());
            for (uint32_t b : {0u, 5u, 15u}) {
                const auto* e = static_cast<const uint32_t*>(dec_lookup(&s, true, bt + 4 * (eu::kBtBuf + b), &n));
                const auto* x = e ? static_cast<const uint32_t*>(dec_lookup(&s, true, base + *e, &n)) : nullptr;
                CHECK(x != nullptr);
                if (!x) continue;
                if (b == 5) { // unbound: reads 0
                    CHECK_EQ(x[0] >> 29, 7u);
                    continue;
                }
                const gpu::pipe::Mem& m = st.gfx_sbuf[stages[k]][b];
                CHECK_EQ(x[0] >> 29, 4u);
                CHECK_EQ(x[0] >> 18 & 0x1ff, 511u);
                CHECK_EQ((uint64_t{x[2] & 0x7f} | uint64_t{x[2] >> 16 & 0x3fff} << 7 | uint64_t{x[3] >> 21} << 21) + 1, m.size & ~3ull);
                CHECK_EQ(uint64_t{x[9]} << 32 | x[8], pool_gtt(d) + m.vram);
            }
        }
    }
    // Draws share a batch until a target or a dispatch writes what they read
    st.gs = nullptr, st.gs_ir = nullptr;
    CHECK(gpu_idle(d));
    size_t b0 = s.rcs.batches.size();
    CHECK(fb->pipe_draw(fb, st, dr) && fb->pipe_draw(fb, st, dr) && gpu_idle(d));
    CHECK_EQ(s.rcs.batches.size() - b0, 1u);
    gpu::pipe::State to = st;
    to.color[0].mem.vram = st.gfx_sbuf[1][15].vram - 256;
    for (gpu::pipe::Mem& m : to.gfx_sbuf[1]) m = {};
    for (gpu::pipe::Mem& m : to.gfx_sbuf[0]) m = {};
    b0 = s.rcs.batches.size();
    CHECK(fb->pipe_draw(fb, st, dr) && fb->pipe_draw(fb, to, dr) && fb->pipe_draw(fb, st, dr) && gpu_idle(d));
    CHECK_EQ(s.rcs.batches.size() - b0, 3u);
    st.sbuf[1] = {st.gfx_sbuf[1][15].vram, 64};
    b0 = s.rcs.batches.size();
    CHECK(fb->pipe_draw(fb, st, dr) && fb->pipe_dispatch(fb, st, {{1, 1, 1}, {}}) && fb->pipe_draw(fb, st, dr) && gpu_idle(d));
    CHECK_EQ(s.rcs.batches.size() - b0, 3u);
    if (s.rcs.batches.size() - b0 == 3) {
        const std::string t[3] = {decode(s, s.rcs.batches[b0]), decode(s, s.rcs.batches[b0 + 1]), decode(s, s.rcs.batches[b0 + 2])};
        CHECK(count(t[0], "3DPRIMITIVE") == 1 && count(t[1], "GPGPU_WALKER") == 1 && count(t[2], "3DPRIMITIVE") == 1);
        const size_t walk = t[1].find("GPGPU_WALKER"), flush = t[1].find("PIPE_CONTROL", walk);
        CHECK(flush != std::string::npos);
        CHECK_STR(field(t[1], "DC Flush Enable", flush), "true");
        CHECK_STR(field(t[1], "HDC Pipeline Flush Enable", flush), "true");
        CHECK(t[2].find("Constant Cache Invalidation Enable: true") < t[2].find("3DPRIMITIVE"));
    }
    // a small write joins the open batch only behind the draws that read the memory before
    const uint8_t few[16] = {1, 2, 3, 4};
    for (uint32_t k = 0; k < 2; ++k) {
        b0 = s.rcs.batches.size();
        CHECK(fb->pipe_draw(fb, st, dr));
        const bool open = d.r3d->od.open;
        CHECK(open && s.rcs.batches.size() == b0);
        CHECK(fb->pipe_write_rows(fb, k ? st.gfx_sbuf[0][0].vram : 90u << 20, 16, few, 16, 1));
        CHECK(d.r3d->od.open == !k);
        CHECK(gpu_idle(d));
    }
    for (gpu::pipe::Shader* x : {st.vs, st.fs, st.cs, gs}) fb->pipe_shader_destroy(fb, x);
    fb->hw_wait_idle(fb);
}
