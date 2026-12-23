// Draws that sample their own targets: each sees what the ones before it wrote (kPipeFeat2TargetReads)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

struct Feedback {
    Device& d;
    S::Module vs, fs[3];
    P::State st;
    P::Draw dr;
    uint32_t cases = 0;

    explicit Feedback(Device& dev) : d(dev) {
        vs.stage = S::Stage::kVertex;
        const uint32_t p = vs.input(S::Sem::kGeneric, 0), op = vs.output(S::Sem::kPosition), oc = vs.output(S::Sem::kGeneric, 0);
        vs.emit(S::Op::kMov, S::odst(op), S::isrc(p)), vs.emit(S::Op::kMov, S::odst(oc), S::isrc(p));
        for (uint32_t k = 0; k < 3; ++k) {
            const S::TexTarget t = k == 0 ? S::TexTarget::k2D : k == 1 ? S::TexTarget::k2DArray : S::TexTarget::k2DMS;
            S::Module& m = fs[k];
            m.stage = S::Stage::kFragment;
            const uint32_t tc = m.input(S::Sem::kGeneric, 0, k == 2 ? S::Interp::kFlat : S::Interp::kSmooth), o = m.output(S::Sem::kColor);
            m.sampler(0, t);
            S::Inst& x = k == 2 ? m.emit(S::Op::kTxf, S::odst(o), S::isrc(tc), S::msrc(m.imm_u(0, 0, 0, 0))) : m.emit(S::Op::kTex, S::odst(o), S::isrc(tc));
            x.unit = 0, x.target = t;
        }
        st.vs = d.pipe_shader_create(&d, vs), st.vs_ir = &vs;
        st.vb[0] = {.mem = {1u << 20, 4096}, .stride = 16};
        st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
        dr.count = 3;
    }
    ~Feedback() {
        (void)render_idle(d);
        d.pipe_shader_destroy(&d, st.vs);
    }

    // Shadows that hold newer texels than the linear memory know it, also where the draw sampled them
    void targets_known(const char* what) {
        const OpenDraws& o = d.r3d->od;
        CHECK(o.open);
        auto check = [&](const HwSurf& s) {
            for (const Shadow* x : d.r3d->shadows)
                if (x->mem.gtt == s.addr && (x->src_valid || !x->shadow_valid)) ++g_fail, std::printf("%s: what the draw wrote is lost\n", what);
        };
        for (uint32_t i = 0; i < o.nrt; ++i) check(o.rt[i]);
        if (o.depth_written) check(o.depth);
    }

    P::Texture texture(abi::PipeFmt f, abi::PipeTexTarget target, uint32_t depth, uint32_t levels, uint32_t samples, bool native) {
        P::Texture t;
        t.fmt = f, t.target = target, t.width = t.height = 256, t.depth = depth, t.levels = levels, t.samples = samples;
        t.driver_layout = native && samples == 1;
        t.mem.vram = 40u << 20;
        t.mem.size = native || samples > 1 ? d.pipe_tex_size(&d, t) : P::linear_size(f, target, 256, 256, depth, levels);
        return t;
    }
    static P::Surface image(const P::Texture& t, uint32_t level, uint32_t layers) {
        P::Surface s;
        s.fmt = t.fmt, s.target = t.target, s.width = s.height = 256u >> level, s.layers = layers, s.level = level, s.samples = t.samples;
        s.mem = t.mem, s.tex_width = t.width, s.tex_height = t.height, s.depth = t.depth, s.levels = t.levels;
        if (t.driver_layout || t.samples > 1) return s;
        s.tex_width = s.tex_height = 0, s.pitch = s.width * P::fmt_info(t.fmt).bytes, s.layer_stride = uint64_t{s.pitch} * s.height;
        s.mem = {t.mem.vram + P::linear_offset(t, level, 0), s.layer_stride * layers};
        return s;
    }

    // Four draws into level 0 that sample the texture: none may share a batch with the one before. Then one into another target.
    void run(const char* what, abi::PipeFmt f, abi::PipeTexTarget target, uint32_t layers, uint32_t levels, uint32_t samples, bool native, bool stencil = false) {
        const bool zs = P::fmt_info(f).kind == P::kDepth;
        const P::Texture t = texture(f, target, layers, levels, samples, native);
        if (!t.mem.size) return (void)std::printf("%s: no such texture\n", what);
        const uint32_t k = samples > 1 ? 2 : target == abi::PipeTexTarget::k2DArray ? 1 : 0;
        st.fs = d.pipe_shader_create(&d, fs[k]), st.fs_ir = &fs[k];
        st.ncolor = zs ? 0 : 1, st.color[0] = zs ? P::Surface{} : image(t, 0, layers), st.zs = zs ? image(t, 0, layers) : P::Surface{};
        st.ds = {}, st.ds.depth_test = st.ds.depth_write = zs && !stencil, st.ds.stencil = stencil;
        st.ds.front.zpass = abi::PipeStencilOp::kReplace, st.ds.front.writemask = 0xff, st.ds.back = st.ds.front;
        st.rs.flags = samples > 1 ? abi::kPipeRsMultisample : 0;
        st.vp = {0, 0, 256, 256, 0, 1};
        st.tex[1][0].tex = t, st.tex[1][0].tex.stencil = stencil, st.tex[1][0].tex.serial = ++cases;
        P::Clear c;
        c.mask = (stencil ? abi::kPipeClearStencil : zs ? abi::kPipeClearDepth : abi::kPipeClearColor) | abi::kPipeClearNoMasks, c.depth = 1;
        CHECK(d.pipe_clear(&d, st, c));
        uint32_t last = g_batches;
        for (uint32_t i = 0; i < 4; ++i) {
            if (!d.pipe_draw_supported(&d, st, dr) || !d.pipe_draw(&d, st, dr)) ++g_fail, std::printf("%s: draw %u: %s\n", what, i, d.pipe_reason);
            targets_known(what);
            if (i && g_batches == last) ++g_fail, std::printf("%s: draw %u in the batch of the one before\n", what, i);
            last = g_batches;
        }
        if (zs) { // samples depth that only a draw with writes made
            st.ds.depth_write = false, st.ds.front.writemask = st.ds.back.writemask = 0;
            CHECK(d.pipe_draw(&d, st, dr) && g_batches > last);
            for (const HizImage* h : d.r3d->hiz)
                for (const HizState s : h->state) CHECK(h->tex.mem.vram != t.mem.vram || (s != HizState::kCompressed && s != HizState::kClear));
            last = g_batches;
            CHECK(d.pipe_draw(&d, st, dr) && g_batches == last); // nothing written in between
        } else { // the first one reads what the others wrote, the second one shares its batch
            st.color[0].mem.vram = 50u << 20;
            CHECK(d.pipe_draw(&d, st, dr) && g_batches > last);
            last = g_batches;
            // the range of a shadow with layers counts the levels that its last layer lacks, and may meet the next one
            CHECK(d.pipe_draw(&d, st, dr) && (g_batches == last || (layers > 1 && !native)));
        }
        CHECK(render_idle(d));
        d.pipe_shader_destroy(&d, st.fs), st.fs = nullptr;
        shadows_free(d, {0, kPool});
    }

    void all(bool native) {
        using T = abi::PipeTexTarget;
        using F = abi::PipeFmt;
        for (const bool n : {false, true}) {
            if (n && !native) break;
            char s[64];
            auto name = [&](const char* w) { return std::snprintf(s, sizeof(s), "%s %s gen %u", n ? "native" : "linear", w, d.chip->verx10), s; };
            run(name("colour"), F::kR8G8B8A8Unorm, T::k2D, 1, 1, 1, n);
            run(name("colour levels"), F::kR8G8B8A8Unorm, T::k2D, 1, 3, 1, n);
            run(name("colour layers"), F::kR16G16B16A16Float, T::k2DArray, 4, 1, 1, n);
            run(name("depth"), F::kZ32Float, T::k2D, 1, 1, 1, n);
            run(name("depth levels"), F::kZ32Float, T::k2D, 1, 3, 1, n);
            run(name("depth with stencil"), F::kZ24UnormS8Uint, T::k2D, 1, 2, 1, n);
            run(name("stencil"), F::kZ24UnormS8Uint, T::k2D, 1, 1, 1, n, true);
            run(name("stencil levels"), F::kZ32FloatS8X24Uint, T::k2D, 1, 2, 1, n, true);
            run(name("depth layers"), F::kZ24UnormS8Uint, T::k2DArray, 3, 1, 1, n);
        }
        run("samples", F::kR8G8B8A8Unorm, T::k2DMS, 1, 1, 4, false);
        run("depth samples", F::kZ24UnormS8Uint, T::k2DMS, 1, 1, 4, false);
        run("stencil samples", F::kZ24UnormS8Uint, T::k2DMS, 1, 1, 4, false, true);
        std::printf("%u textures sampled by draws into them\n", cases);
    }
};
