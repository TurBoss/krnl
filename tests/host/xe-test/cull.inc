// Cull distances and the texture units of intel-xe draws (part of xe_test.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// A draw to one target, programs to be set
struct SmallDraw {
    FbDev* fb;
    gpu::pipe::State st;
    gpu::pipe::Draw dr;
    float k[8] = {1, 1, 1, 1};
    std::unique_ptr<S::Module> ir[3];
    explicit SmallDraw(FbDev* f) : fb(f) {
        st.ncolor = 1;
        gpu::pipe::Surface& c = st.color[0];
        c.width = 100, c.height = 70, c.fmt = abi::PipeFmt::kR8G8B8A8Unorm, c.layers = 1, c.mem = {80u << 20, 512 * 70}, c.pitch = 512;
        st.vp = {0, 0, 100, 70, 0, 1}, st.rs.flags = abi::kPipeRsFrontCcw | abi::kPipeRsClipHalfZ;
        for (auto& cb : st.cb) cb[0].cpu = reinterpret_cast<const uint8_t*>(k), cb[0].bytes = sizeof(k);
        st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 32;
        st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
        st.nattrib = 2, dr.count = 3, dr.instances = 1;
    }
    SmallDraw(const SmallDraw&) = delete;
    gpu::pipe::Shader* program(uint32_t k, S::Module&& m, const S::Module*& out) {
        ir[k].reset(new S::Module(static_cast<S::Module&&>(m)));
        return fb->pipe_shader_create(fb, *(out = ir[k].get()));
    }
    void vs(S::Module&& m) { st.vs = program(0, static_cast<S::Module&&>(m), st.vs_ir); }
    void fs(S::Module&& m) { st.fs = program(1, static_cast<S::Module&&>(m), st.fs_ir); }
    void gs(S::Module&& m) { st.gs = program(2, static_cast<S::Module&&>(m), st.gs_ir); }
    std::string draw(sim::Sim& s) { // the batch
        CHECK(fb->pipe_draw_supported(fb, st, dr));
        CHECK(fb->pipe_draw(fb, st, dr) && gpu_idle(dev(fb)));
        return decode(s, s.rcs.batches.back());
    }
    ~SmallDraw() {
        fb->hw_wait_idle(fb);
        for (gpu::pipe::Shader* p : {st.vs, st.fs, st.gs})
            if (p) fb->pipe_shader_destroy(fb, p);
    }
};

static uint32_t distances(S::Module& m, S::Sem sem, uint32_t n, const S::Src& from) {
    uint32_t o = 0;
    for (uint32_t k = 0; k < n; k += 4) {
        const uint8_t mask = uint8_t((1u << std::min(n - k, 4u)) - 1);
        o = m.output(sem, uint8_t(k / 4), mask);
        m.emit(S::Op::kMov, S::odst(o, mask), from);
    }
    return o;
}

static void test_cull_distances(sim::Sim& s, FbDev* fb) {
    section("cull distances");
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK(caps.features2 & abi::kPipeFeat2CullDistance);
    const char* const kClip = "  User Clip Distance Clip Test Enable Bitmask", *const kCull = "  User Clip Distance Cull Test Enable Bitmask";
    auto mask = [](const std::string& t, const char* name, const char* cmd) { return hex_field(t, name, cmd_at(t, cmd)); };
    struct {
        uint32_t clip, cull, enabled, cull_bits;
    } static const cases[] = {{0, 0, 0xff, 0}, {0, 1, 0xff, 0x01}, {0, 8, 0, 0xff}, {3, 2, 0x5, 0x30}, {4, 4, 0xff, 0xf0}, {5, 3, 0x1f, 0xe0}, {6, 0, 0x2a, 0}};
    for (const auto& c : cases)
        for (const bool geometry : {false, true}) {
            SmallDraw d(fb);
            S::Module vs = draw_vs(), g;
            if (geometry) {
                g.stage = S::Stage::kGeometry, g.gs_in = g.gs_out = S::GsPrim::kTriangles, g.gs_max_vertices = 3;
                const uint32_t p = g.input(S::Sem::kPosition), op = g.output(S::Sem::kPosition);
                for (uint32_t v = 0; v < 3; ++v) {
                    distances(g, S::Sem::kClipDist, v ? 0 : c.clip, S::gsrc(v, p)), distances(g, S::Sem::kCullDist, v ? 0 : c.cull, S::gsrc(v, p));
                    g.emit(S::Op::kMov, S::odst(op), S::gsrc(v, p));
                    g.emit(S::Op::kEmit);
                }
            } else {
                distances(vs, S::Sem::kClipDist, c.clip, S::isrc(0)), distances(vs, S::Sem::kCullDist, c.cull, S::isrc(0));
            }
            d.vs(static_cast<S::Module&&>(vs)), d.fs(draw_fs());
            if (geometry) d.gs(static_cast<S::Module&&>(g));
            CHECK(d.st.vs && d.st.fs && (!geometry || d.st.gs));
            d.st.rs.clip_mask = uint8_t(c.enabled);
            const std::string t = d.draw(s);
            const char* const stage = geometry ? "3DSTATE_GS" : "3DSTATE_VS";
            const uint32_t clip = c.enabled & ((1u << c.clip) - 1);
            CHECK_EQ(mask(t, kClip, stage), clip);
            CHECK_EQ(mask(t, kCull, stage), c.cull_bits);
            CHECK_EQ(mask(t, kClip, "3DSTATE_CLIP"), clip);
            CHECK_EQ(mask(t, kCull, "3DSTATE_CLIP"), c.cull_bits);
            if (geometry) CHECK_EQ(mask(t, kCull, "3DSTATE_VS"), 0u);
        }
}

// The last texture unit of both stages, as fetch and as sample
static void test_tex_bindings(sim::Sim& s, FbDev* fb) {
    section("texture bindings");
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK_EQ(caps.max_tex_bindings, 32u);
    const uint8_t last = uint8_t(caps.max_tex_bindings - 1);
    SmallDraw d(fb);
    S::Module fs;
    fs.stage = S::Stage::kFragment;
    const uint32_t tc = fs.input(S::Sem::kGeneric, 0), o = fs.output(S::Sem::kColor), x = fs.temp();
    fs.emit(S::Op::kF2I, S::rdst(x), S::isrc(tc));
    fs.sampler(last, S::TexTarget::k2D);
    S::Inst& f = fs.emit(S::Op::kTxf, S::odst(o), S::rsrc(x), S::msrc(fs.imm_u(0, 0, 0, 0)));
    f.unit = last, f.target = S::TexTarget::k2D;
    d.vs(draw_vs()), d.fs(static_cast<S::Module&&>(fs));
    gpu::pipe::TexBinding& b = d.st.tex[1][last];
    b.tex.target = abi::PipeTexTarget::k2D, b.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    b.tex.width = 64, b.tex.height = 32, b.tex.pitch = 256, b.tex.mem = {90u << 20, 256 * 32};
    const std::string t = d.draw(s);
    const auto sf = ps_surfaces(s, t, 0);
    CHECK_EQ(sf.size(), eu::kBtTex + 32u);
    if (sf.size() != eu::kBtTex + 32u) return;
    CHECK(has_str(sf.back(), "SURFTYPE_2D") && has_str(sf.back(), "R8G8B8A8_UNORM"));
    CHECK_EQ(hex_field(sf.back(), "Width"), 63u);
}

// Without a target only the viewport and the scissor limit a draw
static void test_no_targets(sim::Sim& s, FbDev* fb) {
    section("draws without targets");
    SmallDraw d(fb);
    S::Module fs;
    fs.stage = S::Stage::kFragment;
    fs.emit(S::Op::kMov, S::odst(fs.output(S::Sem::kColor)), S::isrc(fs.input(S::Sem::kColor)));
    d.vs(draw_vs()), d.fs(static_cast<S::Module&&>(fs));
    const gpu::pipe::Surface color = d.st.color[0];
    auto extent = [&](const std::string& t, uint32_t w, uint32_t h, uint32_t layers, uint32_t samples) {
        const size_t at = cmd_at(t, "3DSTATE_DRAWING_RECTANGLE");
        CHECK_EQ(hex_field(t, "Clipped Drawing Rectangle X Min", at), 0u);
        CHECK_EQ(hex_field(t, "Clipped Drawing Rectangle X Max", at), w - 1);
        CHECK_EQ(hex_field(t, "Clipped Drawing Rectangle Y Max", at), h - 1);
        CHECK_EQ(1u << hex_field(t, "Number of Multisamples", cmd_at(t, "3DSTATE_MULTISAMPLE")), samples);
        const auto sf = ps_surfaces(s, t, 0);
        CHECK(!sf.empty() && has_str(sf[0], "SURFTYPE_NULL"));
        if (sf.empty()) return;
        CHECK_EQ(hex_field(sf[0], "Width"), w - 1);
        CHECK_EQ(hex_field(sf[0], "Height"), h - 1);
        CHECK_EQ(hex_field(sf[0], "Depth"), layers - 1);
        CHECK_EQ(hex_field(sf[0], "Render Target View Extent"), layers - 1);
        CHECK_STR(field(t, "Pixel Shader Valid"), "true");
    };
    for (const uint32_t ncolor : {0u, 1u}) { // the slot may exist without a target
        d.st.ncolor = ncolor, d.st.color[0] = {};
        d.st.vp = {0, 0, 300, 200, 0, 1}, d.st.scissor_en = true, d.st.scissor = {3, 5, 250, 120};
        const std::string t = d.draw(s);
        extent(t, 16384, 16384, 2048, 1);
        const uint64_t base = hex_field(t, "Dynamic State Base Address");
        uint32_t size = 0;
        const auto* sf = static_cast<const float*>(dec_lookup(&s, true, base + hex_field(t, "SF Clip Viewport Pointer"), &size));
        CHECK(sf && sf[12] == 0 && sf[13] == 299 && sf[14] == 0 && sf[15] == 199);
        const auto* sc = static_cast<const uint32_t*>(dec_lookup(&s, true, base + hex_field(t, "Scissor Rect Pointer"), &size));
        CHECK(sc && sc[0] == (5u << 16 | 3) && sc[1] == (124u << 16 | 252));
        CHECK(has_str(field(t, "Surface Type", cmd_at(t, "3DSTATE_DEPTH_BUFFER")), "SURFTYPE_NULL"));
    }
    // samples of their own (kPipeFeat2EmptySamples)
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK(caps.features2 & abi::kPipeFeat2EmptySamples);
    d.st.rs.flags |= abi::kPipeRsMultisample;
    for (uint32_t n = 1; n <= 16; n *= 2)
        for (const bool shaded : {false, true}) {
            CHECK(caps.sample_counts & n);
            d.st.empty_samples = n, d.st.ms.mask = 0x5a5a, d.st.ms.min_shading = shaded ? 1.0f : 0.0f;
            const std::string t = d.draw(s);
            extent(t, 16384, 16384, 2048, n);
            CHECK_EQ(hex_field(t, "Sample Mask", cmd_at(t, "3DSTATE_SAMPLE_MASK")), 0x5a5au & ((1u << n) - 1));
            CHECK_STR(field(t, "Pixel Shader Is Per Sample", cmd_at(t, "3DSTATE_PS_EXTRA")), shaded && n > 1 ? "true" : "false");
            CHECK_STR(field(t, "DX Multisample Rasterization Enable", cmd_at(t, "3DSTATE_RASTER")), n > 1 ? "true" : "false");
        }
    d.st.empty_samples = 1, d.st.ms = {}, d.st.rs.flags &= ~abi::kPipeRsMultisample;
    // the area changes with an unused depth buffer, so the batch does
    fb->hw_wait_idle(fb);
    const size_t from = s.rcs.batches.size();
    d.st.ncolor = 0, d.st.scissor_en = false;
    gpu::pipe::Surface z = color;
    z.fmt = abi::PipeFmt::kZ24UnormS8Uint;
    CHECK(fb->pipe_draw(fb, d.st, d.dr));
    d.st.zs = z;
    CHECK(fb->pipe_draw(fb, d.st, d.dr));
    CHECK(fb->pipe_draw(fb, d.st, d.dr));
    d.st.zs = {};
    CHECK(fb->pipe_draw(fb, d.st, d.dr));
    uint32_t n = 0;
    const std::string all = decode_since(s, from, &n);
    CHECK_EQ(count(all, "3DPRIMITIVE"), 4u);
    CHECK_EQ(count(all, "3DSTATE_DRAWING_RECTANGLE"), 3u);
    const size_t second = all.find("3DSTATE_DRAWING_RECTANGLE", cmd_at(all, "3DPRIMITIVE"));
    CHECK_EQ(hex_field(all, "Clipped Drawing Rectangle X Max", second), 99u);
    CHECK_EQ(hex_field(all, "Clipped Drawing Rectangle Y Max", second), 69u);
}

// Stencil views of packed formats: linear texels, shadows with levels or layers, and multisampled surfaces
static void test_stencil_views(sim::Sim& s, FbDev* fb) {
    section("stencil views");
    using F = abi::PipeFmt;
    using T = abi::PipeTexTarget;
    CHECK_EQ(fb->pipe_fmt_caps(fb, F::kS8Uint), uint32_t(abi::kFmtCapTexture));
    struct {
        F fmt;
        T target;
        uint32_t depth, levels, samples;
        uint8_t swizzle[4];
        const char *hw, *sel[4];
    } static const cases[] = {
        {F::kZ24UnormS8Uint, T::k2D, 1, 1, 1, {0, 1, 2, 3}, "R8G8B8A8_UINT", {"ALPHA", "ZERO", "ZERO", "ONE"}},
        {F::kZ32FloatS8X24Uint, T::k2D, 1, 1, 1, {0, 1, 2, 3}, "R32G32_UINT", {"GREEN", "ZERO", "ZERO", "ONE"}},
        {F::kZ24UnormS8Uint, T::k2DArray, 3, 4, 1, {2, abi::kPipeSwz1, 0, abi::kPipeSwz0}, "R8G8B8A8_UINT", {"ZERO", "ONE", "ALPHA", "ZERO"}},
        {F::kZ32FloatS8X24Uint, T::kCube, 6, 2, 1, {3, 0, 0, 0}, "R32G32_UINT", {"ONE", "GREEN", "GREEN", "GREEN"}},
        {F::kZ24UnormS8Uint, T::k2DMS, 1, 1, 4, {0, 1, 2, 3}, "R8_UINT", {"RED", "ZERO", "ZERO", "ONE"}},
        {F::kZ32FloatS8X24Uint, T::k2DMSArray, 3, 1, 8, {0, 0, 0, 3}, "R8_UINT", {"RED", "RED", "RED", "ONE"}},
    };
    static const char* const kChannel[4] = {"Shader Channel Select Red", "Shader Channel Select Green", "Shader Channel Select Blue", "Shader Channel Select Alpha"};
    for (const auto& c : cases) {
        SmallDraw d(fb);
        const bool ms = c.samples > 1;
        S::Module fs;
        fs.stage = S::Stage::kFragment;
        const uint32_t tc = fs.input(S::Sem::kGeneric, 0), o = fs.output(S::Sem::kColor), x = fs.temp();
        const S::TexTarget tt = c.target == T::k2DMS ? S::TexTarget::k2DMS : c.target == T::k2DMSArray ? S::TexTarget::k2DMSArray
                                : c.target == T::kCube ? S::TexTarget::kCube : c.target == T::k2DArray ? S::TexTarget::k2DArray : S::TexTarget::k2D;
        fs.sampler(0, tt);
        fs.emit(S::Op::kF2I, S::rdst(x), S::isrc(tc));
        S::Inst& f = ms ? fs.emit(S::Op::kTxf, S::rdst(x), S::rsrc(x), S::msrc(fs.imm_u(1, 1, 1, 1))) : fs.emit(S::Op::kTex, S::rdst(x), S::isrc(tc));
        f.unit = 0, f.target = tt;
        fs.emit(S::Op::kMov, S::odst(o), S::rsrc(x));
        d.vs(draw_vs()), d.fs(static_cast<S::Module&&>(fs));
        CHECK(d.st.fs);
        gpu::pipe::Texture t;
        t.fmt = c.fmt, t.target = c.target, t.width = t.height = 64, t.depth = c.depth, t.levels = c.levels, t.samples = uint8_t(c.samples);
        t.max_level = c.levels - 1, t.layers = c.depth, t.serial = 77;
        for (int k = 0; k < 4; ++k) t.swizzle[k] = c.swizzle[k];
        const uint32_t bytes = gpu::pipe::fmt_info(c.fmt).bytes;
        t.mem = {90u << 20, ms ? fb->pipe_tex_size(fb, t) : gpu::pipe::linear_size(t.fmt, t.target, t.width, t.height, t.depth, t.levels, t.samples)};
        t.stencil = true;
        gpu::pipe::TexBinding& b = d.st.tex[1][0];
        b.tex = t, b.samp.border[0] = 5, b.samp.min = b.samp.mag = abi::PipeFilter::kLinear;
        for (abi::PipeWrap& w : b.samp.wrap) w = abi::PipeWrap::kClampToBorder;
        // drawn to before, so that the newest stencil is in the tiles of the driver
        gpu::pipe::Surface z;
        z.fmt = c.fmt, z.width = z.height = 64, z.layers = 1, z.depth = c.depth, z.samples = uint8_t(c.samples), z.mem = t.mem, z.pitch = ms ? 0 : 64 * bytes;
        uint64_t stencil_at = 0, stencil_pitch = 0;
        if (ms || c.levels == 1) {
            SmallDraw w(fb);
            w.vs(draw_vs()), w.fs(draw_fs());
            w.st.ncolor = 0, w.st.color[0] = {}, w.st.zs = z, w.st.ds.stencil = true;
            w.st.ds.front.zpass = w.st.ds.back.zpass = abi::PipeStencilOp::kReplace;
            const std::string zt = w.draw(s);
            const size_t at = cmd_at(zt, "3DSTATE_STENCIL_BUFFER");
            stencil_at = hex_field(zt, "Surface Base Address", at), stencil_pitch = hex_field(zt, "Surface Pitch", at);
        }
        const std::string all = d.draw(s);
        const auto sf = ps_surfaces(s, all, count(all, "3DPRIMITIVE") - 1);
        CHECK(sf.size() > eu::kBtTex);
        if (sf.size() <= eu::kBtTex) continue;
        const std::string& u = sf[eu::kBtTex];
        CHECK(has_str(field(u, "Surface Format"), (std::string("_") + c.hw + ")").c_str()));
        for (int k = 0; k < 4; ++k) CHECK(has_str(field(u, kChannel[k]), c.sel[k]));
        if (ms) {
            CHECK_EQ(hex_field(u, "Surface Base Address"), stencil_at);
            CHECK_EQ(hex_field(u, "Surface Pitch"), stencil_pitch);
            CHECK_EQ(1u << hex_field(u, "Number of Multisamples"), c.samples);
            CHECK(has_str(u, "DEPTH_STENCIL"));
        } else {
            CHECK_EQ(hex_field(u, "MIP Count / LOD"), c.levels - 1);
            if (c.levels == 1) CHECK(hex_field(u, "Surface Base Address") != stencil_at); // linear again
            uint32_t size = 0;
            const uint64_t dyn = hex_field(all, "Dynamic State Base Address");
            const auto* sp = static_cast<const uint32_t*>(dec_lookup(&s, true, dyn + hex_field(all, "Pointer to PS Sampler State", all.rfind("3DSTATE_SAMPLER_STATE_POINTERS_PS")), &size));
            char* st = sp ? xe_dec_struct("SAMPLER_STATE", sp) : nullptr;
            const std::string ss = st ? st : "";
            free(st);
            CHECK(has_str(field(ss, "Min Mode Filter"), "NEAREST") && has_str(field(ss, "Mag Mode Filter"), "NEAREST"));
            const auto* bc = static_cast<const float*>(dec_lookup(&s, true, dyn + hex_field(ss, "Border Color Pointer"), &size));
            CHECK(bc && bc[c.fmt == F::kZ24UnormS8Uint ? 3 : 1] == 5);
        }
    }
}
