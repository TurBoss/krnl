// Sandy Bridge draws with storage buffers in the fragment shader: surfaces, sizes in the constants and what runs the shader
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

struct DrawSeen {
    uint32_t draws = 0, wm = 0, wm6 = 0, wm_len = 0;
    const uint32_t *table = nullptr, *push = nullptr, *surfaces = nullptr;
};

DrawSeen last_draw(uint64_t at) {
    DrawSeen s;
    uint64_t state = 0;
    const uint32_t* c = mem_at(at);
    for (uint32_t len; c[0] != 0x05000000u; c += len) {
        const uint32_t h = c[0];
        len = h >> 29 == 0 ? (h >> 23 < 0x10 ? 1 : (h & 0xff) + 2) : h >> 16 == 0x6904 || h >> 16 == 0x680b ? 1 : (h & 0xff) + 2;
        if (h >> 16 == 0x6101) state = c[2] & ~0xfffu;
        if (h >> 16 == 0x7801) s.table = mem_at(state + c[3]), s.surfaces = mem_at(state);
        if (h >> 16 == 0x7817 && h >> 12 & 1) s.push = mem_at(state + (c[1] & ~31u));
        if (h >> 16 == 0x7814) s.wm = c[5], s.wm6 = c[6], s.wm_len = len;
        s.draws += h >> 16 == 0x7b00;
    }
    return s;
}

// Draws that read and write the same buffer, behind memoryBarrier() or not: how many batches and what is between the draws
void order_batches(Device& d, const P::State& from) {
    for (const uint32_t barrier : {0, 1, 2, 3}) {
        S::Module m;
        m.stage = S::Stage::kFragment, m.sbuf(0, true);
        const uint32_t t = m.temp(2), a = m.input(S::Sem::kGeneric, 0);
        m.emit(S::Op::kF2U, S::rdst(t), S::isrc(a));
        for (uint32_t i = 0; i < barrier; ++i) m.emit(S::Op::kMemBar);
        m.emit(S::Op::kLdG, S::rdst(t + 1), S::swizzled(S::rsrc(t), S::swz_rep(0))).unit = 0;
        m.emit(S::Op::kStG, {S::File::kNone, S::kMaskAll, false, 0, 0, S::kNoRel}, S::rsrc(t), S::rsrc(t + 1)).unit = 0;
        static P::State st;
        st = from, st.fs = d.pipe_shader_create(&d, m), st.fs_ir = &m, st.gfx_sbuf[1][0] = {20u << 20, 4096}, st.ds.depth_test = false;
        P::Draw dr;
        dr.prim = abi::PipePrim::kTriangles, dr.count = 30;
        CHECK(draws_submit(d));
        const unsigned first = g_batches;
        for (uint32_t i = 0; i < 10; ++i) CHECK(st.fs && d.pipe_draw(&d, st, dr));
        CHECK(draws_submit(d));
        uint32_t draws = 0, flushes = 0;
        for (size_t b = g_batch_at.size() - (g_batches - first); b < g_batch_at.size(); ++b) {
            bool seen = false;
            uint32_t since = 0;
            const uint32_t* c = mem_at(g_batch_at[b]);
            for (uint32_t len; c[0] != 0x05000000u; c += len) {
                const uint32_t h = c[0];
                len = h >> 29 == 0 ? (h >> 23 < 0x10 ? 1 : (h & 0xff) + 2) : h >> 16 == 0x6904 || h >> 16 == 0x680b ? 1 : (h & 0xff) + 2;
                since += h >> 16 == 0x7a00;
                if (h >> 16 == 0x7b00) ++draws, flushes += seen ? since : 0, since = 0, seen = true;
            }
        }
        std::printf("order: %u barriers: 10 draws in %u batches, %u primitive commands, %u PIPE_CONTROL between those of a batch\n", barrier,
                    g_batches - first, draws, flushes);
        d.pipe_shader_destroy(&d, st.fs);
    }
}

void test_stores(Device& d, const P::State& from) {
    if (std::getenv("ORDER")) return order_batches(d, from);
    const S::Dst none = {S::File::kNone, S::kMaskAll, false, 0, 0, S::kNoRel};
    CHECK(draws_submit(d));
    for (uint32_t k = 0; k < 16 * 7; ++k) {
        // what may reject: nothing, the depth test, also with 4 samples, with early tests, no depth buffer, no test, a shader with its own depth
        const uint32_t rejects = k / 16;
        const bool color = k & 1, kill = k & 2, plain = k & 4, image = k & 8;
        S::Module m;
        m.stage = S::Stage::kFragment;
        m.sbuf(0, true), m.sbuf(5, true), m.sbuf(13, false); // the one in the middle is not bound
        if (!plain) m.cbuf(0, 1);
        const uint32_t a = m.input(S::Sem::kGeneric, 0), t = m.temp(2);
        m.emit(S::Op::kF2U, S::rdst(t), S::isrc(a));
        if (!plain) m.emit(S::Op::kIAdd, S::rdst(t), S::rsrc(t), S::csrc(0, 0));
        m.emit(S::Op::kLdG, S::rdst(t + 1), S::swizzled(S::rsrc(t), S::swz_rep(0))).unit = 13;
        if (kill) m.emit(S::Op::kKill, {}, S::swizzled(S::rsrc(t), S::swz_rep(1)));
        m.emit(S::Op::kStG, none, S::swizzled(S::rsrc(t), S::swz_rep(0)), S::rsrc(t + 1)).unit = 0;
        m.emit(S::Op::kStG, none, S::swizzled(S::rsrc(t), S::swz_rep(0)), S::rsrc(t + 1)).unit = 5;
        if (image) { // unit 2 is bound, unit 6 is not
            m.image(2, S::TexTarget::k2D, S::TexRet::kUint, true), m.image(6, S::TexTarget::k2D, S::TexRet::kUint, true);
            for (const uint8_t u : {2, 6}) {
                S::Inst& i = m.emit(S::Op::kStImg, none, S::rsrc(t), S::rsrc(t + 1));
                i.unit = u, i.target = S::TexTarget::k2D;
            }
        }
        if (color) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor)), S::rsrc(t + 1));
        if (rejects == 6) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kDepth)), S::rsrc(t + 1));
        m.early_depth = rejects == 3;
        static P::State st;
        st = from;
        st.ds.depth_func = rejects ? abi::PipeCompare::kLess : abi::PipeCompare::kAlways;
        if (rejects == 2) {
            P::Texture f;
            f.target = abi::PipeTexTarget::k2DMS, f.samples = 4, f.width = f.height = 64, f.depth = f.levels = 1;
            f.fmt = st.color[0].fmt = abi::PipeFmt::kB8G8R8A8Unorm, st.color[0].mem = {13u << 20, ms_tex_size(d, f)};
            f.fmt = st.zs.fmt = abi::PipeFmt::kZ24UnormS8Uint, st.zs.mem = {14u << 20, ms_tex_size(d, f)};
            for (P::Surface* t4 : {&st.color[0], &st.zs}) t4->samples = 4, t4->width = t4->height = 64, t4->pitch = 0;
            st.rs.flags |= abi::kPipeRsMultisample;
        }
        if (rejects == 4) st.zs = {};
        if (rejects == 5) st.ds.depth_test = false;
        st.fs = d.pipe_shader_create(&d, m), st.fs_ir = &m;
        CHECK(st.fs);
        if (!st.fs) return;
        const uint32_t cb[4] = {1, 2, 3, 4};
        st.cb[1][0].cpu = reinterpret_cast<const uint8_t*>(cb), st.cb[1][0].bytes = sizeof(cb);
        st.gfx_sbuf[1][0] = {20u << 20, 4096 - 6}, st.gfx_sbuf[1][13] = {21u << 20, 100};
        if (!color) st.ncolor = 0;
        P::Texture& t2 = st.gfx_img[1][2].tex;
        t2.fmt = abi::PipeFmt::kR32Uint, t2.width = 100, t2.height = 40, t2.levels = 1, t2.depth = 1, t2.mem = {24u << 20, 0}, t2.mem.size = native_size(d, t2), t2.driver_layout = k & 1;
        CHECK(t2.mem.size);
        P::Draw dr;
        dr.count = 3;
        const size_t first = g_batch_at.size();
        CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr) && draws_submit(d));
        DrawSeen s;
        for (size_t b = first; b < g_batch_at.size(); ++b)
            if (const DrawSeen x = last_draw(g_batch_at[b]); x.draws) s = x;
        CHECK(s.draws == 1 && s.table && s.push && s.wm_len == 9);
        if (!s.table || !s.push) return;
        CHECK(s.wm >> 19 & 1);                // the shader runs, also without colour
        CHECK((s.wm >> 22 & 1) == kill);
        const bool own = rejects == 1 || rejects == 2, tested = rejects == 3 && kill; // in the shader, see test_tests()
        CHECK((s.wm >> 21 & 1) == (own || rejects == 6) && (s.wm >> 20 & 1) == (own || tested)); // computed depth, from that of the payload
        CHECK((s.wm6 & 1) == 0 && (s.wm6 >> 16 & 3) == (rejects == 2 ? 3 : 0) && (s.wm6 >> 1 & 3) == (rejects == 2 ? 3 : 0)); // per sample
        if (own || tested) {
            d.pipe_shader_destroy(&d, st.fs);
            continue;
        }
        const uint32_t size[3] = {(4096 - 6) & ~3u, 0, 100}, unit[3] = {0, 5, 13};
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t* x = s.surfaces + s.table[eu::kBtBuf + unit[i]] / 4;
            const uint32_t entries = ((x[2] >> 6 & 0x7f) | (x[2] >> 19 & 0x1fff) << 7 | (x[3] >> 21) << 20) + 1;
            CHECK(x[0] >> 29 == 4 && x[0] >> 8 & 1 && x[1] && entries == (size[i] ? (size[i] + 15) / 16 : 1));
        }
        for (uint32_t i = 0; image && i < 2; ++i) {
            const uint32_t* x = s.surfaces + s.table[eu::kBtImage + i] / 4;
            const uint32_t entries = ((x[2] >> 6 & 0x7f) | (x[2] >> 19 & 0x1fff) << 7 | (x[3] >> 21) << 20) + 1;
            CHECK(x[0] >> 29 == 4 && x[0] >> 8 & 1 && x[1] && !(x[3] & 3) && entries == (i ? 1 : t2.driver_layout ? (t2.mem.size + 15) / 16 : 1000));
        }
        if (image) { // as programs without options have the sizes at the same places, look for them
            uint32_t sizes = 0;
            for (uint32_t i = 0; i < 24; ++i) sizes += s.push[4 * i] == 100 && s.push[4 * i + 1] == 40 && s.push[4 * i + 2] == 1;
            CHECK(sizes == 1);
            d.pipe_shader_destroy(&d, st.fs);
            continue;
        }
        eu::CgOptions o;
        o.gen = eu::gen_for(60);
        eu::Program p;
        CHECK(eu::compile(m, o, p, nullptr) && p.stores);
        uint32_t found = 0;
        for (uint32_t i = 0; i < p.push.size(); ++i)
            for (uint32_t u = 0; u < 3; ++u)
                if (p.push[i].binding == eu::kDriverCb && p.push[i].vec4 == eu::kCsSizes + unit[u] / 4)
                    CHECK(s.push[4 * i + unit[u] % 4] == size[u] / 4), ++found;
        CHECK(found >= 3);
        d.pipe_shader_destroy(&d, st.fs);
    }
    std::printf("stores of fragment shaders: %u batches so far\n", g_batches);
}

template <class C> bool in_place(const C&) { return requires(const C& c) { c.any_hiz; }; } // stencil goes into the buffer of the depth

#if __has_include("core/shader/fragtest.h")
bool zero_slot(const Device& d, uint32_t at) {
    for (const QuerySlot* s : {&d.r3d->query[kCountSamples]->pend.back()})
        if (at == s->gtt || at == s->gtt + 8) return true;
    return false;
}

// Draws whose fragment shader does the tests: the buffer of depth and stencil is bound to it and to nothing else
void test_tests(Device& d, const P::State& from) {
    CHECK(draws_submit(d));
    const uint64_t before = d.r3d->shader_tests;
    uint32_t in_shader = 0;
    for (uint32_t k = 0; k < 5 * 16; ++k) {
        const uint32_t kind = k / 16; // linear, float and linear, 4 samples, native with stencil, native without
        const bool early = k & 1, kill = k & 2, rejects = k & 4, query = k & 8;
        S::Module m;
        m.stage = S::Stage::kFragment, m.early_depth = early, m.sbuf(0, true);
        const uint32_t a = m.input(S::Sem::kGeneric, 0), t = m.temp(1);
        m.emit(S::Op::kF2U, S::rdst(t), S::isrc(a));
        m.emit(S::Op::kStG, {S::File::kNone, 1}, S::swizzled(S::rsrc(t), S::swz_rep(0)), S::rsrc(t)).unit = 0;
        if (kill) m.emit(S::Op::kKill, {}, S::swizzled(S::rsrc(t), S::swz_rep(1)));
        m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor)), S::isrc(a));
        static P::State st;
        st = from, st.fs = d.pipe_shader_create(&d, m), st.fs_ir = &m, st.gfx_sbuf[1][0] = {20u << 20, 4096};
        CHECK(st.fs);
        if (!st.fs) return;
        st.count_samples = true, st.ds.stencil = kind != 4, st.ds.depth_func = abi::PipeCompare::kLess, st.ds.front.ref = 0x12, st.ds.front.mask = 0x34, st.ds.front.writemask = 0x56;
        if (rejects) st.ds.front.func = abi::PipeCompare::kEqual;
        st.zs = {.mem = {5u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kZ24UnormS8Uint};
        if (kind == 1) st.zs.fmt = abi::PipeFmt::kZ32FloatS8X24Uint, st.zs.mem = {10u << 20, 256 * 256 * 8}, st.zs.pitch = 2048;
        if (kind == 2) {
            P::Texture f;
            f.target = abi::PipeTexTarget::k2DMS, f.samples = 4, f.width = f.height = 64, f.depth = f.levels = 1;
            f.fmt = st.color[0].fmt = abi::PipeFmt::kB8G8R8A8Unorm, st.color[0].mem = {13u << 20, ms_tex_size(d, f)};
            f.fmt = st.zs.fmt, st.zs.mem = {14u << 20, ms_tex_size(d, f)};
            for (P::Surface* s : {&st.color[0], &st.zs}) s->samples = 4, s->width = s->height = 64, s->pitch = 0;
            st.rs.flags |= abi::kPipeRsMultisample;
        }
        if (kind > 2) {
            if (kind == 4) st.zs.fmt = abi::PipeFmt::kZ32Float;
            st.zs.driver_zs = true, st.zs.pitch = 0, st.zs.tex_width = st.zs.tex_height = 256, st.zs.levels = 1;
            st.zs.mem = {25u << 20, 0}, st.zs.mem.size = native_size(d, native_texture(st.zs));
            CHECK(is_native(st.zs) && st.zs.mem.size);
        }
        P::Query* q = query ? d.pipe_query_create(&d, abi::PipeQueryType::kSamplesPassed, 0) : nullptr;
        CHECK(!query || (q && d.pipe_query_begin(&d, q)));
        P::Draw dr;
        dr.count = 3;
        const size_t first = g_batch_at.size();
        const uint64_t was = d.r3d->shader_tests;
        CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr) && draws_submit(d));
        const bool want = early ? kill : rejects && kind != 4;
        CHECK(d.r3d->shader_tests - was == want);
        if (q) CHECK(reinterpret_cast<HwQuery*>(q)->pend.size() == (early && kill));
        DrawSeen s;
        uint32_t depth = 0, zeros = 0;
        for (size_t b = first; b < g_batch_at.size(); ++b) {
            const DrawSeen x = last_draw(g_batch_at[b]);
            if (!x.draws || !(x.wm >> 19 & 1)) continue;
            const uint32_t* c = mem_at(g_batch_at[b]);
            uint32_t z = 0, n = 0;
            for (uint32_t len; c[0] != 0x05000000u; c += len) {
                const uint32_t h = c[0];
                len = h >> 29 == 0 ? (h >> 23 < 0x10 ? 1 : (h & 0xff) + 2) : h >> 16 == 0x6904 || h >> 16 == 0x680b ? 1 : (h & 0xff) + 2;
                if (h >> 16 == 0x7905) z = c[1] >> 29;
                n += h >> 16 == 0x7a00 && (c[1] >> 14 & 3) == 1 && early && query && want && zero_slot(d, c[2] & ~7u);
            }
            if (s.draws && x.wm6 == s.wm6 && kind == 3) continue;
            uint32_t has = 0; // copies do not have the state
            for (uint32_t i = 0; x.push && i < 24; ++i) has += x.push[4 * i] == (0x12u | 0x34u << 8 | 0x56u << 16);
            if (want && kind != 4 && !has) continue;
            s = x, depth = z, zeros = n;
        }
        CHECK(s.draws == 1 && s.table && s.push);
        if (std::getenv("SHOW")) std::printf("kind %u early %d kill %d rejects %d query %d: draws %u depth %u wm %08x\n", kind, early, kill, rejects, query, s.draws, depth, s.wm6);
        if (want && s.table) {
            ++in_shader;
            const uint32_t* x = s.surfaces + s.table[eu::kBtImage] / 4;
            uint32_t state = 0;
            for (uint32_t i = 0; i < 24; ++i) state += s.push[4 * i] == (0x12u | 0x34u << 8 | 0x56u << 16);
            const uint64_t at = x[1], pool = kPoolAt + st.zs.mem.vram;
            CHECK(depth == 7 && x[0] >> 29 == 4 && x[0] >> 8 & 1 && state >= (kind != 4));
            CHECK((at == pool) == (kind == 2 || kind == 4 || (kind == 3 && in_place(hw_caps(d))))); // the others are copies
            CHECK((s.wm6 >> 1 & 3) == (kind == 2 ? 3 : 0));
            CHECK((s.table[eu::kBtBuf + 31] != s.table[eu::kBtBuf + 30]) == (early && query));
            CHECK(zeros == (early && query ? 2 : 0));
        }
        if (q) CHECK(d.pipe_query_end(&d, q) && reinterpret_cast<HwQuery*>(q)->pend.size() == 1), d.pipe_query_destroy(&d, q);
        d.pipe_shader_destroy(&d, st.fs);
    }
    std::printf("tests in the shader: %u of 80 draws, the driver counted %u\n", in_shader, uint32_t(d.r3d->shader_tests - before));
}
#else
void test_tests(Device&, const P::State&) {} // an older tree
#endif

// V2P1 7.5.3.3: no hierarchical depth for stencil tests of draws that discard or compute depth. Kinds of draws since the last call.
struct HizSeen {
    uint32_t hiz = 0, plain = 0, wrong = 0, batches = 0, ops = 0;
};
HizSeen hiz_seen() {
    static size_t next = 0;
    HizSeen r;
    for (; next < g_batch_at.size(); ++next, ++r.batches) {
        uint64_t dynamic = 0;
        bool hiz = false, late = false, stencil = false, op = false;
        const uint32_t* c = mem_at(g_batch_at[next]);
        for (uint32_t len; c[0] != 0x05000000u; c += len) {
            const uint32_t h = c[0];
            len = h >> 29 == 0 ? (h >> 23 < 0x10 ? 1 : (h & 0xff) + 2) : h >> 16 == 0x6904 || h >> 16 == 0x680b ? 1 : (h & 0xff) + 2;
            if (h >> 16 == 0x6101) dynamic = c[3] & ~0xfffu;
            if (h >> 16 == 0x7905) hiz = c[1] >> 22 & 1;
            if (h >> 16 == 0x7814) late = c[5] >> 21 & 3, op = c[4] >> 27 & 0xb;
            if (h >> 16 == 0x780e) stencil = *mem_at(dynamic + (c[2] & ~63u)) >> 31;
            if (h >> 16 == 0x7b00) r.wrong += hiz && late && stencil, r.ops += op, (hiz ? r.hiz : r.plain) += !op;
        }
    }
    return r;
}

// Draws that must not have hierarchical depth between others and clears
void test_discard(Device& d, const P::State& from) {
    using F = abi::PipeFmt;
    CHECK(draws_submit(d));
    CHECK(!hiz_seen().wrong || !in_place(hw_caps(d)));
    S::Module m[3]; // plain, with discard, with its own depth
    P::Shader* fs[3] = {};
    static P::State st;
    for (uint32_t k = 0; k < 3; ++k) {
        m[k].stage = S::Stage::kFragment;
        const uint32_t a = m[k].input(S::Sem::kGeneric, 0);
        if (k == 1) m[k].emit(S::Op::kKill, {}, S::swizzled(S::isrc(a), S::swz_rep(1)));
        if (k == 2) m[k].emit(S::Op::kMov, S::odst(m[k].output(S::Sem::kDepth)), S::swizzled(S::isrc(a), S::swz_rep(2)));
        m[k].emit(S::Op::kMov, S::odst(m[k].output(S::Sem::kColor)), S::isrc(a));
        fs[k] = d.pipe_shader_create(&d, m[k]);
        CHECK(fs[k]);
    }
    st = from, st.ds = {}, st.ds.depth_test = st.ds.depth_write = true, st.ds.depth_func = abi::PipeCompare::kLess;
    st.ds.front.zpass = abi::PipeStencilOp::kReplace, st.ds.front.writemask = 0xff, st.ds.back = st.ds.front;
    for (const F f : {F::kZ24UnormS8Uint, F::kZ32FloatS8X24Uint}) {
        P::Surface& z = st.zs = {.width = 256, .height = 256, .fmt = f};
        z.driver_zs = true, z.tex_width = z.tex_height = 256, z.levels = 1;
        z.mem = {25u << 20, 0}, z.mem.size = native_size(d, native_texture(z));
        const bool has = f == F::kZ24UnormS8Uint;
        P::Draw dr;
        dr.count = 3;
        // what: program, +4 stencil test, or 8 clear of both, 9 of depth, 10 of stencil, 11 a scissored clear of both
        constexpr struct {
            uint8_t what;
            bool hiz, copy; // the draw has it; stencil moves
        } steps[] = {{8, true, false}, {4, true, false}, {1, true, false}, {2, true, false}, {5, false, true}, {5, false, false}, {4, false, false}, {0, false, false},
                     {6, false, false}, {9, false, false}, {10, false, false}, {4, false, false}, {8, true, false}, {4, true, false}, {6, false, true}, {11, false, false},
                     {4, false, false}, {8, true, false}, {0, true, false}, {5, false, true}};
        for (const auto& x : steps) {
            CHECK(draws_submit(d)), (void)hiz_seen();
            bool ok;
            if (x.what >= 8) {
                P::Clear c;
                c.mask = (x.what != 10 ? abi::kPipeClearDepth : 0u) | (x.what != 9 ? abi::kPipeClearStencil : 0u) | abi::kPipeClearNoMasks, c.depth = 1, c.stencil = 3;
                st.scissor_en = x.what == 11, st.scissor = {16, 16, 64, 64};
                ok = d.pipe_clear(&d, st, c);
                st.scissor_en = false;
            } else {
                st.fs = fs[x.what & 3], st.fs_ir = &m[x.what & 3], st.ds.stencil = x.what & 4;
                ok = d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr);
            }
            ok = ok && draws_submit(d);
            const HizSeen s = hiz_seen();
            const bool hiz = x.hiz && has;
            ok = ok && !s.wrong && (x.what == 8 ? (s.ops > 0) == has : x.what < 8 ? (s.hiz == 1) == hiz && s.plain == !hiz + (x.copy && has) : !s.hiz);
            if (!ok) ++g_fail;
            if (!ok || std::getenv("SHOW")) std::printf("%s discard, format %u, step %u: %u with and %u without hierarchical depth, %u operations, %u wrong\n", ok ? "  " : "FAIL", uint32_t(f),
                                 uint32_t(&x - steps), s.hiz, s.plain, s.ops, s.wrong);
        }
        shadows_free(d, st.zs.mem);
    }
    for (P::Shader* f : fs) d.pipe_shader_destroy(&d, f);
}
