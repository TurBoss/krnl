// Geometry stage of the intel-xe host test: state, layered targets, appended stream output and primitive counters
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Triangles copied to layer PrimitiveID; filler: more outputs a vertex
S::Module layer_gs(uint32_t max_vertices, uint32_t filler = 0) {
    S::Module m;
    m.stage = S::Stage::kGeometry, m.gs_in = m.gs_out = S::GsPrim::kTriangles, m.gs_max_vertices = uint16_t(max_vertices);
    const uint32_t pos = m.input(S::Sem::kPosition), tc = m.input(S::Sem::kGeneric, 0), col = m.input(S::Sem::kColor);
    const uint32_t pid = m.input(S::Sem::kPrimitiveId);
    const uint32_t op = m.output(S::Sem::kPosition), ot = m.output(S::Sem::kGeneric, 0), oc = m.output(S::Sem::kColor);
    const uint32_t ol = m.output(S::Sem::kLayer);
    std::vector<uint32_t> of;
    for (uint32_t i = 0; i < filler; ++i) of.push_back(m.output(S::Sem::kGeneric, uint8_t(i + 1)));
    m.cbuf(0, 1);
    for (uint32_t v = 0; v < max_vertices; ++v) {
        m.emit(S::Op::kAdd, S::odst(op), S::gsrc(v % 3, pos), S::csrc(0, 0));
        m.emit(S::Op::kMov, S::odst(ot), S::gsrc(v % 3, tc));
        m.emit(S::Op::kMov, S::odst(oc), S::gsrc(v % 3, col));
        m.emit(S::Op::kMov, S::odst(ol), S::isrc(pid));
        for (uint32_t o : of) m.emit(S::Op::kMov, S::odst(o), S::gsrc(v % 3, tc));
        m.emit(S::Op::kEmit);
    }
    return m;
}

size_t cmd_at(const std::string& t, const char* name) {
    const size_t a = t.find(std::string(name) + "\n"), b = t.find(std::string(name) + " ");
    return a < b ? a : b;
}

// The partition covers the URB without overlap and within the hardware's limits
void check_urb(const std::string& t, uint32_t gs_rows, uint32_t vs_rows = 8) {
    const size_t v = t.find("3DSTATE_URB_VS"), g = t.find("3DSTATE_URB_GS");
    CHECK(v != std::string::npos && g != std::string::npos);
    const uint64_t vn = hex_field(t, "VS Number of URB Entries", v), vs = hex_field(t, "VS URB Starting Address", v);
    const uint64_t va = hex_field(t, "VS URB Entry Allocation Size", v) + 1;
    const uint64_t gn = hex_field(t, "GS Number of URB Entries", g), gs = hex_field(t, "GS URB Starting Address", g);
    const uint64_t ga = hex_field(t, "GS URB Entry Allocation Size", g) + 1;
    CHECK_EQ(vs, 4u);
    CHECK(vn >= 64 && vn <= 3576 && (va >= 9 || !(vn & 7)));
    CHECK_EQ(va, vs_rows);
    if (!gs_rows) {
        CHECK_EQ(gn, 0u);
        CHECK_EQ(gs, 4u);
        CHECK(vs * 8192 + vn * va * 64 <= 736 * 1024);
        return;
    }
    CHECK_EQ(ga, gs_rows);
    CHECK(gn >= 16 && gn <= 1548 && (ga >= 9 || !(gn & 7)));
    CHECK(vs * 8192 + vn * va * 64 <= gs * 8192);
    CHECK(gs * 8192 + gn * ga * 64 <= 736 * 1024);
    CHECK(gn == 1548 || gn * ga * 64 + vn * va * 64 > 600 * 1024); // most of it is used
}

// Points to the streams 0 to n - 1
S::Module stream_gs(uint32_t n) {
    S::Module m;
    m.stage = S::Stage::kGeometry, m.gs_in = S::GsPrim::kTriangles, m.gs_out = S::GsPrim::kPoints, m.gs_max_vertices = uint16_t(n);
    const uint32_t pos = m.input(S::Sem::kPosition), tc = m.input(S::Sem::kGeneric, 0);
    const uint32_t op = m.output(S::Sem::kPosition), ot = m.output(S::Sem::kGeneric, 0), oc = m.output(S::Sem::kColor);
    for (uint32_t v = 0; v < n; ++v) {
        m.emit(S::Op::kMov, S::odst(op), S::gsrc(v % 3, pos));
        m.emit(S::Op::kMov, S::odst(ot), S::gsrc(v % 3, tc));
        m.emit(S::Op::kMov, S::odst(oc), S::gsrc(v % 3, tc));
        m.emit(S::Op::kEmit).unit = uint8_t(v);
    }
    return m;
}

// All statistics of a draw: where they are stored, what counts and what must not
void pipeline_stats(sim::Sim& s, FbDev* fb, gpu::pipe::State st, const gpu::pipe::Draw& dr) {
    section("pipeline statistics");
    using T = abi::PipeQueryType;
    Device& d = dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK(caps.features2 & abi::kPipeFeat2PipelineStats);
    constexpr uint32_t kN = 10; // without compute
    constexpr uint32_t regs[kN] = {0x2310, 0x2318, 0x2320, 0x2328, 0x2330, 0x2338, 0x2340, 0x2348, 0x2300, 0x2308};
    constexpr uint32_t kGs = 1u << 3 | 1u << 4, kRaster = 1u << 5 | 1u << 6 | 1u << 7, kAll = (1u << kN) - 1;
    const S::Module ir = stream_gs(1);
    auto* gs = fb->pipe_shader_create(fb, ir);
    gpu::pipe::Query* q[kN];
    for (uint32_t i = 0; i < kN; ++i) {
        q[i] = fb->pipe_query_create(fb, static_cast<T>(static_cast<uint32_t>(T::kIaVertices) + i), 0);
        CHECK(q[i] && fb->pipe_query_begin(fb, q[i]));
    }
    auto* gen = fb->pipe_query_create(fb, T::kPrimsGenerated, 0);
    CHECK(gs && gen && fb->pipe_query_begin(fb, gen));
    uint64_t want[kN] = {}, want_gen = 0, n = 0;
    // begin and end slots by register, filled as the hardware would
    const auto run = [&](uint32_t mask, bool first, bool prims, uint64_t add) {
        CHECK(fb->pipe_draw(fb, st, dr) && gpu_idle(d));
        const std::string r = decode(s, s.rcs.batches.back());
        CHECK_EQ(count(r, "unknown instruction"), 0u);
        const bool on = mask || prims;
        for (const char* c : {"3DSTATE_VF_STATISTICS", "3DSTATE_VS", "3DSTATE_CLIP", "3DSTATE_SF", "3DSTATE_WM "})
            CHECK_STR(field(r, "Statistics Enable", cmd_at(r, c)), on ? "true" : "false");
        if (st.gs) CHECK_STR(field(r, "Statistics Enable", cmd_at(r, "3DSTATE_GS")), on ? "true" : "false");
        uint32_t begun = 0, ended = 0;
        for (size_t at = r.find("MI_STORE_REGISTER_MEM"); at != std::string::npos; at = r.find("MI_STORE_REGISTER_MEM", at + 1)) {
            const uint64_t reg = hex_field(r, "Register Address", at);
            if (reg & 4) continue;
            const bool end = at > r.find("3DPRIMITIVE");
            uint32_t k = 0;
            while (k < kN && regs[k] != reg) ++k;
            CHECK(k < kN);
            uint64_t lo = 0;
            CHECK(s.ppgtt_xlate(hex_field(r, "Memory Address", at), lo));
            auto* v = reinterpret_cast<uint64_t*>(s.lmem + lo);
            if (k < kN) (end ? ended : begun) += 1u << (2 * k);
            *v = end ? 1000 * n + add + k : 1000 * n;
        }
        const auto expect = [&](bool b) {
            uint32_t e = 0;
            for (uint32_t k = 0; k < kN; ++k) e += uint32_t(mask >> k & 1 && b) << (2 * k);
            return e + (uint32_t(prims && b) << 10); // the clipper's register serves both
        };
        CHECK_EQ(ended, expect(true));
        if (first) CHECK_EQ(begun, expect(true));
        ++n;
        for (uint32_t k = 0; k < kN; ++k) want[k] += mask >> k & 1 ? add + k : 0;
        want_gen += prims ? add + 5 : 0;
    };
    st.gs = nullptr, st.gs_ir = nullptr;
    st.count_stats = st.count_prims = true;
    run(kAll & ~kGs, true, true, 10); // no geometry shader of the client
    // a discarded draw reaches the clipper for the other query only
    st.rs.flags |= abi::kPipeRsDiscard;
    for (uint32_t k = 0; k < kN; ++k) CHECK(fb->pipe_query_end(fb, q[k]) && fb->pipe_query_begin(fb, q[k]));
    CHECK(fb->pipe_query_end(fb, gen) && fb->pipe_query_begin(fb, gen));
    run(kAll & ~kGs & ~kRaster, true, true, 20);
    st.rs.flags &= ~abi::kPipeRsDiscard;
    // what the driver or somebody else draws meanwhile
    st.count_stats = st.count_prims = false;
    run(0, false, false, 0);
    st.count_stats = true, st.gs = gs, st.gs_ir = &ir;
    for (uint32_t k = 0; k < kN; ++k) CHECK(fb->pipe_query_end(fb, q[k]) && fb->pipe_query_begin(fb, q[k]));
    run(kAll, true, false, 30);
    for (uint32_t k = 0; k < kN; ++k) {
        uint64_t v = 0;
        CHECK(fb->pipe_query_end(fb, q[k]) && fb->pipe_query_result(fb, q[k], true, v) == QueryState::kReady);
        CHECK_EQ(v, want[k]);
        fb->pipe_query_destroy(fb, q[k]);
    }
    uint64_t v = 0;
    CHECK(fb->pipe_query_end(fb, gen) && fb->pipe_query_result(fb, gen, true, v) == QueryState::kReady);
    CHECK_EQ(v, want_gen);
    fb->pipe_query_destroy(fb, gen);
    fb->pipe_shader_destroy(fb, gs);
}

// Declarations, buffer selects and counters of every vertex stream
void vertex_streams(sim::Sim& s, FbDev* fb, gpu::pipe::State st, const gpu::pipe::Draw& dr) {
    section("vertex streams");
    Device& d = dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK_EQ(caps.max_vertex_streams, 4u);
    const S::Module ir = stream_gs(4);
    auto* gs = fb->pipe_shader_create(fb, ir);
    CHECK(gs);
    if (!gs) return;
    st.gs = gs, st.gs_ir = &ir;
    const auto run = [&] {
        CHECK(fb->pipe_draw(fb, st, dr) && gpu_idle(d));
        std::string r = decode(s, s.rcs.batches.back());
        CHECK_EQ(count(r, "unknown instruction"), 0u);
        const size_t g = cmd_at(r, "3DSTATE_GS"), x = cmd_at(r, "3DSTATE_STREAMOUT");
        CHECK(has_str(field(r, "Control Data Format", g), "1") || has_str(field(r, "Control Data Format", g), "SID"));
        CHECK_EQ(hex_field(r, "Control Data Header Size", g), 1u);
        CHECK_STR(field(r, "SO Function Enable", x), "true"); // otherwise all streams are rasterized
        CHECK_EQ(hex_field(r, "Render Stream Select", x), 0u);
        for (const char* n : {"Stream 1 Vertex Read Length", "Stream 2 Vertex Read Length", "Stream 3 Vertex Read Length"})
            CHECK_EQ(hex_field(r, n, x), hex_field(r, "Stream 0 Vertex Read Length", x));
        return r;
    };
    const auto enabled = [&](const std::string& r) {
        uint32_t mask = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            const size_t b = cmd_at(r, ("3DSTATE_SO_BUFFER_INDEX_" + std::to_string(i)).c_str());
            CHECK(b != std::string::npos);
            if (field(r, "SO Buffer Enable", b) == "true") mask |= 1u << i;
        }
        return mask;
    };
    const auto list = [&](const std::string& r, const uint32_t (&sel)[4], const uint32_t (&num)[4]) {
        const size_t l = r.find("3DSTATE_SO_DECL_LIST");
        for (uint32_t i = 0; i < 4; ++i) {
            CHECK_EQ(hex_field(r, ("Stream to Buffer Selects [" + std::to_string(i) + "]").c_str(), l), sel[i]);
            CHECK_EQ(hex_field(r, ("Num Entries [" + std::to_string(i) + "]").c_str(), l), num[i]);
        }
    };
    std::string r = run();
    if (getenv("XE_DUMP")) puts(r.substr(r.find("3DSTATE_SO_DECL_LIST"), 4000).c_str());
    CHECK_EQ(enabled(r), 0u);
    list(r, {0, 8, 8, 8}, {0, 1, 1, 1}); // overflow in the disabled buffer counts their primitives
    // stream 1 fills the buffers 0 and 2, stream 3 buffer 1 with a hole, 0 and 2 nothing
    const gpu::pipe::StreamDecl decl[] = {{S::Sem::kPosition, 0, 0, 4, 0, 0, 1}, {S::Sem::kGeneric, 0, 0, 4, 1, 8, 3}, {S::Sem::kColor, 0, 0, 4, 2, 0, 1}};
    st.so.nbuf = 3, st.so.decl = decl, st.so.ndecl = 3;
    st.so.buf[0] = {{90u << 20, 3600}, 16, 1}, st.so.buf[1] = {{91u << 20, 3600}, 24, 3}, st.so.buf[2] = {{92u << 20, 3600}, 16, 1};
    r = run();
    CHECK_EQ(enabled(r), 7u);
    list(r, {0, 5, 8, 2}, {0, 2, 1, 2});
    CHECK_EQ(hex_field(r, "DWord Length", r.find("3DSTATE_SO_DECL_LIST")), 5u);
    using T = abi::PipeQueryType;
    CHECK(!fb->pipe_query_create(fb, T::kPrimsWritten, 4) && !fb->pipe_query_create(fb, T::kSamplesPassed, 1));
    gpu::pipe::Query* q[8];
    for (uint32_t i = 0; i < 8; ++i) {
        q[i] = fb->pipe_query_create(fb, i < 4 ? T::kPrimsGenerated : T::kPrimsWritten, i % 4);
        CHECK(q[i] && fb->pipe_query_begin(fb, q[i]));
    }
    st.count_prims = true;
    r = run();
    constexpr uint32_t regs[8] = {0x2338, 0x5248, 0x5250, 0x5258, 0x5200, 0x5208, 0x5210, 0x5218};
    CHECK_EQ(count(r, "MI_STORE_REGISTER_MEM"), 32u);
    size_t at = 0;
    for (uint32_t i = 0; i < 32; ++i) {
        at = r.find("MI_STORE_REGISTER_MEM", at + 1);
        CHECK_EQ(hex_field(r, "Register Address", at), regs[i / 2 % 8] + i % 2 * 4);
        CHECK((at < r.find("3DPRIMITIVE")) == (i < 16));
        if (i % 2) continue;
        uint64_t lo = 0;
        CHECK(s.ppgtt_xlate(hex_field(r, "Memory Address", at), lo));
        *reinterpret_cast<uint64_t*>(s.lmem + lo) = i < 16 ? 100 : 101 + i / 2 % 8;
    }
    for (uint32_t i = 0; i < 8; ++i) {
        uint64_t v = 0;
        CHECK(fb->pipe_query_end(fb, q[i]) && fb->pipe_query_result(fb, q[i], true, v) == QueryState::kReady);
        CHECK_EQ(v, i + 1u);
        fb->pipe_query_destroy(fb, q[i]);
    }
    st.so = {}, st.count_prims = false;
    for (uint32_t mib : {90u, 91u, 92u}) fb->hw_vram_free(fb, mib << 20, 4096);
    fb->pipe_shader_destroy(fb, gs);
}

void test_geometry(sim::Sim& s, FbDev* fb) {
    section("geometry stage and layered targets");
    Device& d = dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK((caps.features & abi::kPipeFeatGeometry) && caps.max_gs_vertices == 256 && caps.max_gs_vec4s == 256);
    CHECK(caps.max_gs_inputs == 32 && caps.max_gs_outputs == 32 && caps.max_varyings == 32);
    constexpr uint32_t kLayers = 5, kW = 100, kH = 70, kStride = 512 * kH + 1024;
    const S::Module vs_ir = draw_vs(), fs_ir = draw_fs(), gs_ir = layer_gs(3), big_ir = layer_gs(60, 12);
    gpu::pipe::State st;
    st.vs = fb->pipe_shader_create(fb, vs_ir), st.vs_ir = &vs_ir;
    st.fs = fb->pipe_shader_create(fb, fs_ir), st.fs_ir = &fs_ir;
    auto* gs = fb->pipe_shader_create(fb, gs_ir);
    auto* big = fb->pipe_shader_create(fb, big_ir);
    CHECK(st.vs && st.fs && gs && big);
    if (!gs || !big) return;
    st.gs = gs, st.gs_ir = &gs_ir, st.ncolor = 1;
    auto target = [&](gpu::pipe::Surface& t, uint32_t mib, abi::PipeFmt f) {
        t.mem = {uint64_t{mib} << 20, uint64_t{kStride} * (kLayers - 1) + 512 * kH};
        t.width = kW, t.height = kH, t.pitch = 512, t.fmt = f, t.layers = kLayers, t.layer_stride = kStride;
    };
    target(st.color[0], 80, abi::PipeFmt::kR8G8B8A8Unorm), target(st.zs, 84, abi::PipeFmt::kZ24UnormS8Uint);
    st.ds.depth_test = st.ds.depth_write = st.ds.stencil = true;
    st.ds.front.writemask = st.ds.back.writemask = 0xff;
    st.vp = {0, 0, kW, kH, 0, 1}, st.rs.flags = abi::kPipeRsFrontCcw;
    float k[8] = {1, 1, 1, 1};
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(k), st.cb[0][0].bytes = sizeof(k);
    st.cb[1][0] = st.cb[0][0], st.cb[gpu::pipe::kStageGs][0] = st.cb[0][0];
    st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
    st.nattrib = 2;
    gpu::pipe::Draw dr;
    dr.count = 15, dr.instances = 1;
    CHECK(fb->pipe_draw_supported(fb, st, dr));

    fb->hw_wait_idle(fb);
    size_t from = s.rcs.batches.size();
    const size_t npos = d.r3d->stream_pos.size();
    CHECK(fb->pipe_draw(fb, st, dr));
    std::string all = decode_since(s, from), t = decode(s, s.rcs.batches.back());
    CHECK_EQ(count(all, "unknown instruction"), 0u);
    check_batch(t, 1);
    eu::Program vp, gp;
    const char* err = nullptr;
    CHECK(eu::compile(vs_ir, {}, vp, &err));
    eu::CgOptions o;
    o.prev_vue = &vp.vue;
    CHECK(eu::compile(gs_ir, o, gp, &err));
    {
        const size_t g = cmd_at(t, "3DSTATE_GS");
        CHECK(g != std::string::npos);
        CHECK_STR(field(t, "Enable", t.find("\n    Enable: ", g)), "true");
        CHECK_STR(field(t, "Dispatch Mode", g), "3 (SIMD8)");
        CHECK_STR(field(t, "Include Vertex Handles", g), "true");
        CHECK_STR(field(t, "Include Primitive ID", g), "true");
        CHECK_STR(field(t, "Expected Vertex Count", g), "3");
        CHECK_STR(field(t, "Static Output", g), "true");
        CHECK_STR(field(t, "Static Output Vertex Count", g), "3");
        CHECK_EQ(hex_field(t, "Output Vertex Size", g), (gp.vue_slots + 1) / 2 * 2 - 1);
        CHECK_EQ(hex_field(t, "Control Data Header Size", g), gp.gs_ctl_hwords);
        CHECK_EQ(hex_field(t, "Dispatch GRF Start Register For URB Data", g), gp.grf_start & 15);
        CHECK_EQ(hex_field(t, "Dispatch GRF Start Register For URB Data [5:4]", g), gp.grf_start >> 4);
        CHECK_EQ(hex_field(t, "Maximum Number of Threads", g), 335u);
        CHECK(has_str(field(t, "Output Topology", g), "5"));
        CHECK(has_str(field(t, "Reorder Mode", g), "TRAILING"));
        CHECK_EQ(hex_field(t, "Vertex URB Entry Output Read Offset", g), 1u);
        CHECK_EQ(hex_field(t, "Vertex URB Entry Output Length", g), (gp.vue_slots + 1) / 2 - 1);
        uint32_t size = 0;
        const void* code = dec_lookup(&s, true, hex_field(t, "Instruction Base Address") + hex_field(t, "Kernel Start Pointer", g), &size);
        CHECK(code && !memcmp(code, gp.code.data(), gp.code.size() * 4));
        const size_t c = cmd_at(t, "3DSTATE_CONSTANT_GS");
        CHECK(c != std::string::npos && gp.push_regs);
        check_urb(t, gp.gs_entry_rows);
        CHECK_STR(field(t, "Force Zero RTA Index Enable", cmd_at(t, "3DSTATE_CLIP")), "false");
        CHECK(has_str(field(t, "Deref Block Size", cmd_at(t, "3DSTATE_SF")), "Per Poly") ||
              has_str(field(t, "Deref Block Size", cmd_at(t, "3DSTATE_SF")), "1"));
    }
    std::vector<uint64_t> up;
    const uint32_t rows = (kH + 31) & ~31u;
    uint64_t tiles = 0;
    {
        const auto sf = ps_surfaces(s, t, 0);
        CHECK(!sf.empty());
        if (sf.empty()) return;
        CHECK_STR(field(sf[0], "Tile Mode"), "3 (YMAJOR)");
        CHECK_STR(field(sf[0], "Surface Array"), "true");
        CHECK_EQ(hex_field(sf[0], "Depth"), kLayers - 1);
        CHECK_EQ(hex_field(sf[0], "Render Target View Extent"), kLayers - 1);
        CHECK_EQ(hex_field(sf[0], "Surface QPitch"), rows / 4);
        CHECK_EQ(hex_field(sf[0], "Surface Pitch") + 1, 512u);
        tiles = hex_field(sf[0], "Surface Base Address");
        for (const char* n : {"3DSTATE_DEPTH_BUFFER", "3DSTATE_STENCIL_BUFFER"}) {
            const size_t z = t.find(n);
            CHECK(has_str(field(t, "Surface Type", z), "SURFTYPE_2D"));
            CHECK_EQ(hex_field(t, "Depth", t.find("\n    Depth: ", z)), kLayers - 1);
            CHECK_EQ(hex_field(t, "Render Target View Extent", z), kLayers - 1);
            CHECK_EQ(hex_field(t, "Surface QPitch", z), rows / 4);
        }
        // colour, depth and stencil come from the linear texels, layer by layer
        for (uint32_t i = 0; i + 1 < count(all, "3DPRIMITIVE"); ++i) {
            const auto u = ps_surfaces(s, all, i);
            CHECK(!u.empty());
            if (!u.empty()) up.push_back(hex_field(u[0], "Surface Base Address"));
            if (getenv("XE_DUMP") && !u.empty()) printf("rt %s %s %s %s\n", field(u[0], "Surface Base Address").c_str(), field(u[0], "Surface Format").c_str(), field(u[0], "Tile Mode").c_str(), field(u[0], "Surface Pitch").c_str());
        }
        CHECK_EQ(up.size(), 3 * kLayers);
        for (uint32_t i = 0; up.size() == 3 * kLayers && i < 3 * kLayers; ++i)
            CHECK_EQ(up[i] - up[i / kLayers * kLayers], uint64_t{i % kLayers} * rows * (i < 2 * kLayers ? 512 : 128));
    }
    {
        // the layers return to the linear texels
        const uint32_t copies = s.eng.fast_copies + s.eng.block_copies;
        from = s.rcs.batches.size();
        fb->hw_wait_idle(fb);
        const std::string r = decode_since(s, from);
        std::vector<uint64_t> lin;
        for (uint32_t i = 0; i < count(r, "3DPRIMITIVE"); ++i) {
            const auto u = ps_surfaces(s, r, i);
            CHECK(!u.empty() && has_str(field(u[0], "Tile Mode"), "LINEAR"));
            if (!u.empty()) lin.push_back(hex_field(u[0], "Surface Base Address"));
        }
        CHECK_EQ(lin.size() + (s.eng.fast_copies + s.eng.block_copies - copies), 3 * kLayers);
        for (uint32_t i = 0; i < lin.size(); ++i) CHECK_EQ(lin[i] - lin[0], uint64_t{i % kLayers} * kStride + (lin[i / kLayers * kLayers] - lin[0]));
    }
    {
        // a larger entry needs another partition, smaller ones and draws without geometry shader do not
        CHECK(fb->pipe_draw(fb, st, dr));
        CHECK(gpu_idle(d));
        const size_t warm = s.rcs.batches.size();
        for (uint32_t i = 0; i < 2; ++i) CHECK(fb->pipe_draw(fb, st, dr));
        st.gs = nullptr, st.gs_ir = nullptr;
        CHECK(fb->pipe_draw(fb, st, dr));
        st.gs = big, st.gs_ir = &big_ir;
        CHECK(fb->pipe_draw(fb, st, dr));
        st.gs = gs, st.gs_ir = &gs_ir;
        CHECK(fb->pipe_draw(fb, st, dr));
        CHECK(gpu_idle(d));
        CHECK_EQ(s.rcs.batches.size(), warm + 2);
        if (s.rcs.batches.size() != warm + 2) return;
        const std::string a = decode(s, s.rcs.batches[warm]), b = decode(s, s.rcs.batches[warm + 1]);
        CHECK_EQ(count(a, "3DPRIMITIVE"), 3u);
        CHECK_EQ(count(b, "3DPRIMITIVE"), 2u);
        CHECK_EQ(count(b, "3DSTATE_URB_GS"), 1u);
        eu::Program bp;
        CHECK(eu::compile(big_ir, o, bp, &err));
        CHECK(bp.gs_entry_rows > 8 * gp.gs_entry_rows);
        check_urb(a, gp.gs_entry_rows), check_urb(b, bp.gs_entry_rows);
        // without a layer output everything goes to the first one
        const size_t last = a.rfind("3DSTATE_CLIP");
        CHECK_STR(field(a, "Force Zero RTA Index Enable", last), "true");
    }
    {
        // 32 varyings behind clip distances: larger vertex entries, attributes in slot order from 16 on
        S::Module wv, wf;
        wv.stage = S::Stage::kVertex, wf.stage = S::Stage::kFragment;
        const uint32_t in = wv.input(S::Sem::kGeneric, 0), o = wf.output(S::Sem::kColor), tmp = wf.temp();
        wf.emit(S::Op::kMov, S::rdst(tmp), S::isrc(wf.input(S::Sem::kGeneric, 31)));
        wv.emit(S::Op::kMov, S::odst(wv.output(S::Sem::kPosition)), S::isrc(in));
        wv.emit(S::Op::kMov, S::odst(wv.output(S::Sem::kClipDist)), S::isrc(in));
        for (uint32_t i = 0; i < 32; ++i) {
            wv.emit(S::Op::kMov, S::odst(wv.output(S::Sem::kGeneric, uint8_t(i))), S::isrc(in));
            if (i < 31) wf.emit(S::Op::kAdd, S::rdst(tmp), S::rsrc(tmp), S::isrc(wf.input(S::Sem::kGeneric, uint8_t(i), S::Interp::kFlat)));
        }
        wf.emit(S::Op::kMov, S::odst(o), S::rsrc(tmp));
        gpu::pipe::State w = st;
        w.gs = nullptr, w.gs_ir = nullptr, w.vs_ir = &wv, w.fs_ir = &wf;
        w.vs = fb->pipe_shader_create(fb, wv), w.fs = fb->pipe_shader_create(fb, wf);
        CHECK(w.vs && w.fs && fb->pipe_draw(fb, w, dr));
        CHECK(gpu_idle(d));
        const std::string r = decode(s, s.rcs.batches.back());
        check_urb(r, 0, 9); // 36 slots
        const size_t b = cmd_at(r, "3DSTATE_SBE");
        CHECK_EQ(hex_field(r, "Number of SF Output Attributes", b), 32u);
        CHECK_EQ(hex_field(r, "Vertex URB Entry Read Offset", b), 2u);
        CHECK_EQ(hex_field(r, "Vertex URB Entry Read Length", b), 16u);
        CHECK_EQ(hex_field(r, "Constant Interpolation Enable", b), 0x7fffffffu);
        fb->pipe_shader_destroy(fb, w.vs), fb->pipe_shader_destroy(fb, w.fs);
    }
    {
        // clears reach every layer
        gpu::pipe::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil, c.depth = 1;
        from = s.rcs.batches.size();
        CHECK(fb->pipe_clear(fb, st, c));
        const std::string r = decode_since(s, from);
        std::vector<uint64_t> a;
        for (uint32_t i = 0; i < count(r, "3DPRIMITIVE"); ++i) {
            const auto u = ps_surfaces(s, r, i);
            if (u.empty() || !has_str(u[0], "SURFTYPE_2D")) continue;
            CHECK_EQ(hex_field(u[0], "Render Target View Extent"), 0u);
            const uint64_t at = hex_field(u[0], "Surface Base Address");
            if (at >= tiles && at < tiles + uint64_t{512} * rows * kLayers) a.push_back(at);
        }
        CHECK_EQ(a.size(), kLayers);
        for (uint32_t i = 0; i < a.size(); ++i) CHECK_EQ(a[i], tiles + uint64_t{i} * 512 * rows);
    }
    {
        // stream output: the second draw goes on at the stored position, a new recording takes the place over
        const gpu::pipe::StreamDecl decl[3] = {{S::Sem::kPosition, 0, 0, 4, 0, 0}, {S::Sem::kLayer, 0, 0, 1, 0, 16}, {S::Sem::kGeneric, 0, 0, 4, 0, 20}};
        st.so.nbuf = 1, st.so.decl = decl, st.so.ndecl = 3, st.so.buf[0] = {{90u << 20, 3600}, 36};
        uint64_t pos[4];
        for (uint32_t i = 0; i < 4; ++i) {
            st.so.append = i == 1 || i == 2;
            if (i == 3) st.so.buf[0].mem = {(90u << 20) + 360, 3240}; // the rest of the buffer
            CHECK(fb->pipe_draw(fb, st, dr));
            CHECK(gpu_idle(d));
            const std::string r = decode(s, s.rcs.batches.back());
            const size_t b = r.find("3DSTATE_SO_BUFFER");
            CHECK_EQ(hex_field(r, "Stream Offset", r.find("\n    Stream Offset: ", b)), st.so.append ? 0xffffffffu : 0u);
            CHECK_STR(field(r, "Stream Offset Write Enable", b), "true");
            CHECK_STR(field(r, "Stream Output Buffer Offset Address Enable", b), "true");
            pos[i] = hex_field(r, "Stream Output Buffer Offset Address", r.find("\n    Stream Output Buffer Offset Address: ", b));
            CHECK(pos[i] && !(pos[i] & 3));
            const size_t l = r.find("3DSTATE_SO_DECL_LIST");
            CHECK(l != std::string::npos);
            if (!i && getenv("XE_DUMP")) puts(r.substr(l, 6000).c_str()), puts(r.substr(cmd_at(r, "3DSTATE_CLIP"), 1500).c_str());
        }
        CHECK(pos[0] == pos[1] && pos[1] == pos[2]);
        CHECK_EQ(d.r3d->stream_pos.size(), npos + 1);
        st.so.append = true, st.so.buf[0].mem = {91u << 20, 3600};
        CHECK(!fb->pipe_draw(fb, st, dr)); // never recorded there
        fb->hw_vram_free(fb, 90u << 20, 4096);
        CHECK_EQ(d.r3d->stream_pos.size(), npos);
        st.so = {};
    }
    {
        // primitive counters around the draw, and the rasterizer discarding after the clipper counted
        using T = abi::PipeQueryType;
        auto *g = fb->pipe_query_create(fb, T::kPrimsGenerated, 0), *w = fb->pipe_query_create(fb, T::kPrimsWritten, 0);
        CHECK(g && w && fb->pipe_query_begin(fb, g) && fb->pipe_query_begin(fb, w));
        st.count_prims = true, st.rs.flags |= abi::kPipeRsDiscard;
        uint64_t slot[2] = {};
        for (uint32_t n = 0; n < 2; ++n) {
            CHECK(fb->pipe_draw(fb, st, dr));
            CHECK(gpu_idle(d));
            const std::string r = decode(s, s.rcs.batches.back());
            CHECK_EQ(count(r, "MI_STORE_REGISTER_MEM"), n ? 4u : 8u);
            CHECK_STR(field(r, "Rendering Disable", cmd_at(r, "3DSTATE_STREAMOUT")), "false");
            CHECK(has_str(field(r, "\n    Clip Mode", cmd_at(r, "3DSTATE_CLIP")), "REJECT_ALL"));
            if (n) continue;
            const uint32_t regs[4] = {0x2338, 0x233c, 0x5200, 0x5204};
            size_t at = 0;
            for (uint32_t i = 0; i < 8; ++i) {
                at = r.find("MI_STORE_REGISTER_MEM", at + 1);
                CHECK_EQ(hex_field(r, "Register Address", at), regs[i % 4]);
                const uint64_t a = hex_field(r, "Memory Address", at);
                if (i < 4 && !(i & 1)) slot[i / 2] = a;
                CHECK_EQ(a, slot[i % 4 / 2] + (i & 1) * 4 + i / 4 * 8);
                CHECK((at < r.find("3DPRIMITIVE")) == (i < 4));
            }
        }
        for (uint32_t i = 0; i < 2; ++i) {
            uint64_t lo = 0;
            CHECK(slot[i] && s.ppgtt_xlate(slot[i], lo));
            auto* c = reinterpret_cast<uint64_t*>(s.lmem + lo);
            c[0] = 0xfffffffeull, c[1] = 0x100000000ull + i * 7;
        }
        uint64_t v = 0;
        CHECK(fb->pipe_query_end(fb, g) && fb->pipe_query_end(fb, w));
        CHECK((fb->pipe_query_result(fb, g, true, v) == QueryState::kReady) && v == 2);
        CHECK((fb->pipe_query_result(fb, w, true, v) == QueryState::kReady) && v == 9);
        fb->pipe_query_destroy(fb, g), fb->pipe_query_destroy(fb, w);
        st.count_prims = false, st.rs.flags &= ~abi::kPipeRsDiscard;
    }
    vertex_streams(s, fb, st, dr);
    pipeline_stats(s, fb, st, dr);
    {
        // multisampled layers: a slice per sample, depth and stencil interleaved
        gpu::pipe::Texture tx;
        tx.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tx.target = abi::PipeTexTarget::k2DMSArray, tx.width = kW, tx.height = kH;
        tx.depth = kLayers, tx.samples = 4;
        st.zs = {}, st.color[0].mem.size = fb->pipe_tex_size(fb, tx), st.color[0].samples = 4, st.color[0].depth = kLayers;
        st.color[0].layer = 0, st.ds = {};
        CHECK(st.color[0].mem.size);
        CHECK(fb->pipe_draw(fb, st, dr));
        CHECK(gpu_idle(d));
        auto u = ps_surfaces(s, decode(s, s.rcs.batches.back()), 0);
        CHECK(!u.empty());
        if (!u.empty()) {
            CHECK_EQ(hex_field(u[0], "Depth"), kLayers - 1);
            CHECK_EQ(hex_field(u[0], "Surface QPitch"), rows / 4);
            CHECK(has_str(field(u[0], "Number of Multisamples"), "MULTISAMPLECOUNT_4"));
        }
        gpu::pipe::Clear c;
        c.mask = abi::kPipeClearColor;
        from = s.rcs.batches.size();
        CHECK(fb->pipe_clear(fb, st, c));
        const std::string r = decode_since(s, from);
        CHECK_EQ(count(r, "3DPRIMITIVE"), 4 * kLayers);
        for (uint32_t i = 0; i < 4 * kLayers; ++i) {
            u = ps_surfaces(s, r, i);
            CHECK(!u.empty() && hex_field(u[0], "Surface Base Address") == d.scanout.gtt + (80u << 20) + uint64_t{i} * 512 * rows);
        }
    }
    {
        // a range of multisampled layers starts inside the image
        st.color[0].layer = 2, st.color[0].layers = 2;
        CHECK(fb->pipe_draw(fb, st, dr) && gpu_idle(d));
        const auto u = ps_surfaces(s, decode(s, s.rcs.batches.back()), 0);
        CHECK(!u.empty());
        if (!u.empty()) {
            CHECK_EQ(hex_field(u[0], "Surface Base Address"), d.scanout.gtt + (80u << 20) + uint64_t{2 * 4} * 512 * rows);
            CHECK_EQ(hex_field(u[0], "Depth"), 1u);
            CHECK_EQ(hex_field(u[0], "Render Target View Extent"), 1u);
        }
    }
    for (uint32_t runs : {1u, 4u, 32u}) {
        // a thread per group of invocations, which Instance Control counts
        S::Module im = layer_gs(3);
        im.gs_invocations = uint8_t(runs);
        if (runs > 1) im.emit(S::Op::kMov, S::odst(3), S::isrc(im.input(S::Sem::kInvocationId)));
        auto* ig = fb->pipe_shader_create(fb, im);
        CHECK(ig);
        if (!ig) continue;
        st.gs = ig, st.gs_ir = &im;
        CHECK(fb->pipe_draw(fb, st, dr) && gpu_idle(d));
        const std::string r = decode(s, s.rcs.batches.back());
        CHECK_EQ(hex_field(r, "Instance Control", cmd_at(r, "3DSTATE_GS")), runs - 1);
        CHECK_STR(field(r, "Dispatch Mode", cmd_at(r, "3DSTATE_GS")), "3 (SIMD8)");
        fb->pipe_shader_destroy(fb, ig);
    }
    fb->pipe_shader_destroy(fb, gs), fb->pipe_shader_destroy(fb, big);
    fb->pipe_shader_destroy(fb, st.vs), fb->pipe_shader_destroy(fb, st.fs);
    fb->hw_wait_idle(fb);
    for (uint32_t mib : {80u, 84u}) fb->hw_vram_free(fb, mib << 20, 4u << 20);
}
