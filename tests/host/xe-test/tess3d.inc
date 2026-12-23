// Tessellation stages of the intel-xe host test: packets, URB partition, resources, geometry stage and stream output behind them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

S::Module tess_hs(uint32_t vertices, uint32_t filler = 0, bool id = false) {
    S::Module m;
    m.stage = S::Stage::kTessCtrl, m.patch_vertices = uint8_t(vertices);
    const uint32_t t = m.temp(2);
    m.emit(S::Op::kMov, S::rdst(t, 1), S::isrc(m.input(S::Sem::kInvocationId), 0));
    for (S::Sem sem : {S::Sem::kPosition, S::Sem::kGeneric, S::Sem::kColor}) {
        S::Src p = S::isrc(m.input(sem));
        p.rel = t;
        m.emit(S::Op::kMov, S::odst(m.output(sem)), p);
        for (uint32_t i = 0; sem == S::Sem::kGeneric && i < filler; ++i) m.emit(S::Op::kMov, S::odst(m.output(sem, uint8_t(i + 1))), p);
    }
    m.cbuf(0, 2), m.sampler(3, S::TexTarget::k2D);
    m.emit(S::Op::kTxl, S::rdst(t + 1), S::csrc(0, 1), S::csrc(0, 1)).unit = 3;
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kPatch)), id ? S::isrc(m.input(S::Sem::kPrimitiveId)) : S::rsrc(t + 1));
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kTessOuter)), S::csrc(0, 0));
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kTessInner, 0, 3), 3), S::csrc(0, 0));
    return m;
}

S::Module tess_ds(S::Domain d, S::Spacing sp, bool ccw, bool points, bool id = false) {
    S::Module m;
    m.stage = S::Stage::kTessEval, m.domain = d, m.spacing = sp, m.ccw = ccw, m.point_mode = points;
    const uint32_t tc = m.input(S::Sem::kTessCoord), t = m.temp();
    m.cbuf(1, 1), m.sampler(5, S::TexTarget::k2D);
    m.emit(S::Op::kTxl, S::rdst(t), S::isrc(tc), S::isrc(tc)).unit = 5;
    for (S::Sem sem : {S::Sem::kPosition, S::Sem::kGeneric, S::Sem::kColor}) {
        const uint32_t in = m.input(sem);
        m.emit(S::Op::kMad, S::odst(m.output(sem)), S::gsrc(0, in), S::isrc(tc), sem == S::Sem::kColor ? S::gsrc(1, in) : S::csrc(1, 0));
    }
    m.emit(S::Op::kAdd, S::odst(m.output(S::Sem::kClipDist)), S::rsrc(t), id ? S::isrc(m.input(S::Sem::kPrimitiveId)) : S::isrc(m.input(S::Sem::kPatch)));
    return m;
}

// Dword n of the command decoded at from, "address:  value : Dword n"
uint32_t dword(const std::string& t, size_t from, uint32_t n) {
    const size_t at = t.find(" : Dword " + std::to_string(n) + "\n", from);
    return at == std::string::npos ? 0 : static_cast<uint32_t>(strtoul(t.c_str() + at - 10, nullptr, 0));
}

struct UrbPart {
    uint64_t n, at, rows;
};
// Partition of a batch, checked against the limits of DG1 in Mesa's intel_device_info.c
std::vector<UrbPart> check_tess_urb(const std::string& t) {
    const char* const name[4] = {"VS", "HS", "DS", "GS"};
    const uint64_t lo[4] = {64, 1, 34, 16}, hi[4] = {3576, 1548, 3576, 1548};
    std::vector<UrbPart> u;
    uint64_t end = 4 * 8192;
    for (uint32_t i = 0; i < 4; ++i) {
        const std::string s = name[i];
        const size_t c = cmd_at(t, ("3DSTATE_URB_" + s).c_str());
        CHECK(c != std::string::npos);
        const UrbPart p{hex_field(t, s + " Number of URB Entries", c), hex_field(t, s + " URB Starting Address", c), hex_field(t, s + " URB Entry Allocation Size", c) + 1};
        u.push_back(p);
        if (i == 3 && !p.n) {
            CHECK_EQ(p.at, 4u);
            continue;
        }
        CHECK(p.n >= lo[i] && p.n <= hi[i] && (p.rows >= 9 || !(p.n & 7)));
        CHECK(p.at * 8192 >= end);
        end = p.at * 8192 + p.n * p.rows * 64;
    }
    CHECK(end <= 736 * 1024);
    return u;
}

void test_tessellation(sim::Sim& s, FbDev* fb) {
    section("tessellation stages");
    Device& d = dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK((caps.features2 & abi::kPipeFeat2Tessellation) && caps.max_patch_vertices == 32 && caps.max_tess_level == 64);
    CHECK(caps.max_tess_vec4s == 32 && caps.max_patch_vec4s == 32 && 2 + caps.max_tess_total_vec4s <= 2048);
    constexpr uint32_t kW = 100, kH = 70;
    const S::Module vs_ir = draw_vs(), fs_ir = draw_fs(), gs_ir = layer_gs(3);
    gpu::pipe::State st;
    st.vs = fb->pipe_shader_create(fb, vs_ir), st.vs_ir = &vs_ir;
    st.fs = fb->pipe_shader_create(fb, fs_ir), st.fs_ir = &fs_ir;
    st.color[0].mem = {80u << 20, 512 * kH}, st.color[0].width = kW, st.color[0].height = kH, st.color[0].pitch = 512;
    st.color[0].fmt = abi::PipeFmt::kR8G8B8A8Unorm, st.ncolor = 1;
    st.vp = {0, 0, kW, kH, 0, 1}, st.rs.flags = abi::kPipeRsFrontCcw, st.rs.clip_mask = 5;
    const float k[8] = {3, 4, 5, 6, 7, 8, 9, 10}, e[4] = {.5f, .25f, .125f, 1};
    for (uint32_t i = 0; i < gpu::pipe::kStages; ++i) st.cb[i][0].cpu = reinterpret_cast<const uint8_t*>(k), st.cb[i][0].bytes = sizeof(k);
    st.cb[gpu::pipe::kStageTes][1].cpu = reinterpret_cast<const uint8_t*>(e), st.cb[gpu::pipe::kStageTes][1].bytes = sizeof(e);
    auto texture = [&](uint32_t stage, uint32_t unit, uint32_t w, uint32_t mib) {
        gpu::pipe::Texture& t = st.tex[stage][unit].tex;
        t.mem = {uint64_t{mib} << 20, uint64_t{w} * 4 * 16}, t.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t.target = abi::PipeTexTarget::k2D;
        t.width = w, t.height = 16, t.levels = 1, t.serial = mib, t.pitch = w * 4;
    };
    texture(gpu::pipe::kStageTcs, 3, 64, 85), texture(gpu::pipe::kStageTes, 5, 128, 86);
    st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
    st.nattrib = 2;
    gpu::pipe::Draw dr;
    dr.prim = abi::PipePrim::kPatches, dr.instances = 1;

    eu::Program vp, hp, dp;
    const char* err = nullptr;
    CHECK(eu::compile(vs_ir, {}, vp, &err));
    auto compile = [&](const S::Module& h, const S::Module& e) {
        eu::CgOptions o;
        o.prev_vue = &vp.vue, o.patch_vertices = st.patch_vertices, o.domain = e.domain;
        CHECK(eu::compile(h, o, hp, &err));
        eu::CgOptions x;
        x.prev_patch = &hp.patch;
        CHECK(eu::compile(e, x, dp, &err));
    };
    auto bind = [&](const S::Module& h, const S::Module& e) {
        st.tcs = fb->pipe_shader_create(fb, h), st.tcs_ir = &h, st.tes = fb->pipe_shader_create(fb, e), st.tes_ir = &e;
        CHECK(st.tcs && st.tes);
        return st.tcs && st.tes;
    };
    auto unbind = [&] { fb->pipe_shader_destroy(fb, st.tcs), fb->pipe_shader_destroy(fb, st.tes), st.tcs = st.tes = nullptr, st.tcs_ir = st.tes_ir = nullptr; };
    auto draw = [&] {
        CHECK(fb->pipe_draw_supported(fb, st, dr));
        CHECK(fb->pipe_draw(fb, st, dr) && gpu_idle(d));
        const std::string t = decode(s, s.rcs.batches.back());
        CHECK_EQ(count(t, "unknown instruction"), 0u);
        return t;
    };
    auto same_code = [&](const std::string& t, size_t at, const eu::Program& p) {
        uint32_t size = 0;
        const void* code = dec_lookup(&s, true, hex_field(t, "Instruction Base Address") + hex_field(t, "Kernel Start Pointer", at), &size);
        CHECK(code && !memcmp(code, p.code.data(), p.code.size() * 4));
    };
    auto enabled = [](const std::string& t, size_t at) { return field(t, "Enable", t.find("\n    Enable: ", at)); };
    auto floats = [&](uint64_t at) {
        uint32_t size = 0;
        return static_cast<const float*>(dec_lookup(&s, true, at, &size));
    };

    const char* const domains[] = {"TRI", "QUAD", "ISOLINE"}, *const parts[] = {"INTEGER", "ODD_FRACTIONAL", "EVEN_FRACTIONAL"};
    const uint32_t sizes[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 14, 15, 32, 1};
    const uint32_t threshold[] = {0, 0, 5, 5, 4, 4, 3, 3, 2, 2, 1, 1, 0};
    uint32_t run = 0;
    for (uint32_t dom = 0; dom < 3; ++dom)
        for (uint32_t sp = 0; sp < 3; ++sp)
            for (uint32_t mode = 0; mode < 4; ++mode, ++run) {
                const bool ccw = mode & 1, points = mode & 2, id = run & 1;
                const uint32_t n = sizes[run % 13], out = run % 3 == 2 ? 32 : 3 + run % 3;
                const S::Module h = tess_hs(out, 0, id), e = tess_ds(S::Domain(dom), S::Spacing(sp), ccw, points, !id);
                st.patch_vertices = n, dr.count = 2 * n;
                compile(h, e);
                if (!bind(h, e)) return;
                const std::string t = draw();
                const size_t hc = cmd_at(t, "3DSTATE_HS"), tc = cmd_at(t, "3DSTATE_TE"), dc = cmd_at(t, "3DSTATE_DS"), pc = cmd_at(t, "3DPRIMITIVE");
                CHECK(hc < tc && tc < dc && dc < pc && pc != std::string::npos);
                CHECK_STR(enabled(t, hc), "true");
                CHECK_STR(field(t, "Include Vertex Handles", hc), "true");
                CHECK_STR(field(t, "Include Primitive ID", hc), id ? "true" : "false");
                CHECK(has_str(field(t, "Dispatch Mode", hc), "8_PATCH"));
                CHECK_EQ(hex_field(t, "Instance Count", hc), out - 1);
                CHECK_EQ(hex_field(t, "Maximum Number of Threads", hc), 335u);
                CHECK_EQ(hex_field(t, "Patch Count Threshold", hc), threshold[run % 13]);
                CHECK_EQ(hex_field(t, "Vertex URB Entry Read Length", hc), 0u);
                CHECK_EQ(hp.grf_start, 2 + id + n);
                CHECK_EQ(hex_field(t, "Dispatch GRF Start Register For URB Data", hc) | hex_field(t, "Dispatch GRF Start Register For URB Data [5]", hc) << 5, hp.grf_start);
                CHECK_EQ(hex_field(t, "Binding Table Entry Count", hc), eu::kBtTex + 4);
                CHECK(has_str(field(t, "Sampler Count", hc), "1"));
                same_code(t, hc, hp);
                CHECK_STR(field(t, "TE Enable", tc), "true");
                CHECK(has_str(field(t, "TE Domain", tc), domains[dom]));
                CHECK(has_str(field(t, "Partitioning", tc), parts[sp]));
                CHECK(has_str(field(t, "Output Topology", tc), points ? "POINT" : dom == 2 ? "LINE" : ccw ? "TRI_CW" : "TRI_CCW"));
                CHECK_EQ(dword(t, tc, 1) >> 22 & 3, dom ? 2u : 3u); // PatchHeaderLayout, which the decoder does not print
                CHECK(atof(field(t, "Maximum Tessellation Factor Odd", tc).c_str()) == 63 && atof(field(t, "Maximum Tessellation Factor Not Odd", tc).c_str()) == 64);
                CHECK_STR(enabled(t, dc), "true");
                CHECK(has_str(field(t, "Dispatch Mode", dc), "SIMD8_SINGLE_PATCH"));
                CHECK_STR(field(t, "Compute W Coordinate Enable", dc), dom ? "false" : "true");
                CHECK_EQ(dword(t, dc, 7) >> 9 & 1, id ? 1u : 0u); // PrimitiveIDNotRequired
                CHECK_EQ(hex_field(t, "Maximum Number of Threads", dc), 545u);
                CHECK_EQ(hex_field(t, "Dispatch GRF Start Register For URB Data", dc), 5u);
                CHECK_EQ(hex_field(t, "Patch URB Entry Read Length", dc), 0u);
                CHECK_EQ(hex_field(t, "User Clip Distance Clip Test Enable Bitmask", dc), 5u);
                CHECK(has_str(field(t, "Sampler Count", dc), "2"));
                same_code(t, dc, dp);
                CHECK_EQ(hex_field(t, "User Clip Distance Clip Test Enable Bitmask", cmd_at(t, "3DSTATE_VS")), 0u);
                CHECK(has_str(field(t, "Primitive Topology Type", cmd_at(t, "3DSTATE_VF_TOPOLOGY")), std::to_string(31 + n).c_str()));
                CHECK(has_str(field(t, "Primitive Topology Type", pc), std::to_string(31 + n).c_str()));
                CHECK_STR(field(t, "Viewport XY Clip Test Enable", cmd_at(t, "3DSTATE_CLIP")), points || dom == 2 ? "false" : "true");
                const auto u = check_tess_urb(t);
                CHECK(u.size() == 4 && u[1].rows == hp.gs_entry_rows && u[2].rows == 8 && !u[3].n);
                CHECK(has_str(field(t, "Deref Block Size", cmd_at(t, "3DSTATE_SF")), u[2].n < 324 ? "1" : "0"));
                unbind();
            }

    // constants, textures and samplers are those of their stage
    const S::Module h = tess_hs(3), tri = tess_ds(S::Domain::kTriangles, S::Spacing::kEqual, true, false);
    st.patch_vertices = 3, dr.count = 6;
    compile(h, tri);
    if (!bind(h, tri)) return;
    std::string t = draw();
    const uint64_t surf = hex_field(t, "Surface State Base Address"), dyn = hex_field(t, "Dynamic State Base Address");
    const struct {
        const char *stage, *table, *sampler;
        uint32_t unit, width, slot, push;
        const float* data;
        const eu::Program* prog;
    } bound[2] = {{"HS", "Pointer to HS Binding Table", "Pointer to HS Sampler State", 3, 64, 0, hp.push_regs, k, &hp},
                  {"DS", "Pointer to DS Binding Table", "Pointer to DS Sampler State", 5, 128, 1, dp.push_regs, e, &dp}};
    for (const auto& b : bound) {
        const std::string name = b.stage;
        const size_t c = cmd_at(t, ("3DSTATE_CONSTANT_" + name).c_str()), bt = cmd_at(t, ("3DSTATE_BINDING_TABLE_POINTERS_" + name).c_str());
        const size_t sm = cmd_at(t, ("3DSTATE_SAMPLER_STATE_POINTERS_" + name).c_str());
        CHECK(c != std::string::npos && bt != std::string::npos && sm != std::string::npos);
        CHECK(b.push > 0);
        CHECK_EQ(hex_field(t, "Read Length[3]", c), b.push);
        const size_t at = t.find("Buffer[3]: ", c);
        CHECK(at != std::string::npos);
        if (at != std::string::npos) {
            const float* f = floats(strtoull(t.c_str() + at + 11, nullptr, 0));
            CHECK(b.prog->push[0].binding == b.slot && f && !memcmp(f, b.data + 4 * b.prog->push[0].vec4, 16));
        }
        uint32_t size = 0;
        const auto* table = static_cast<const uint32_t*>(dec_lookup(&s, true, surf + hex_field(t, b.table, bt), &size));
        CHECK(table);
        if (!table) continue;
        const auto* rss = static_cast<const uint32_t*>(dec_lookup(&s, true, surf + table[eu::kBtTex + b.unit], &size));
        CHECK(rss && (rss[2] & 0x3fff) == b.width - 1 && rss[2] >> 16 == 15);
        CHECK(dec_lookup(&s, true, dyn + hex_field(t, b.sampler, sm) + 16 * b.unit, &size));
    }

    // a draw without the stages goes on in the same batch and turns them off
    const size_t warm = s.rcs.batches.size();
    CHECK(fb->pipe_draw(fb, st, dr));
    gpu::pipe::State plain = st;
    plain.tcs = plain.tes = nullptr, plain.tcs_ir = plain.tes_ir = nullptr;
    gpu::pipe::Draw pd = dr;
    pd.prim = abi::PipePrim::kTriangles;
    CHECK(fb->pipe_draw(fb, plain, pd) && fb->pipe_draw(fb, st, dr) && gpu_idle(d));
    CHECK_EQ(s.rcs.batches.size(), warm + 1);
    t = decode(s, s.rcs.batches.back());
    CHECK_EQ(count(t, "3DPRIMITIVE"), 3u);
    size_t at = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        at = t.find("3DSTATE_HS", at + 1);
        CHECK_STR(enabled(t, at), i == 1 ? "false" : "true");
        CHECK_STR(field(t, "TE Enable", at), i == 1 ? "false" : "true");
        CHECK_STR(enabled(t, t.find("3DSTATE_DS", at)), i == 1 ? "false" : "true");
    }

    // a geometry shader reads what the evaluation shader writes and takes over clipping
    auto* gs = fb->pipe_shader_create(fb, gs_ir);
    CHECK(gs);
    st.gs = gs, st.gs_ir = &gs_ir;
    t = draw();
    eu::Program gp;
    eu::CgOptions go;
    go.prev_vue = &dp.vue;
    CHECK(eu::compile(gs_ir, go, gp, &err));
    size_t gc = cmd_at(t, "3DSTATE_GS");
    CHECK_STR(enabled(t, gc), "true");
    same_code(t, gc, gp);
    CHECK_EQ(hex_field(t, "User Clip Distance Clip Test Enable Bitmask", cmd_at(t, "3DSTATE_DS")), 0u);
    const auto u = check_tess_urb(t);
    CHECK(u.size() == 4 && u[3].rows == gp.gs_entry_rows && u[3].n >= 16);
    st.gs = nullptr, st.gs_ir = nullptr;

    // stream output of the evaluation shader
    const gpu::pipe::StreamDecl decl[2] = {{S::Sem::kColor, 0, 0, 4, 0, 0}, {S::Sem::kPosition, 0, 0, 4, 0, 16}};
    st.so.nbuf = 1, st.so.decl = decl, st.so.ndecl = 2, st.so.buf[0] = {{90u << 20, 3200}, 32};
    t = draw();
    uint32_t slot = 0;
    for (uint32_t i = 0; i < dp.vue.size(); ++i)
        if (dp.vue[i].sem == S::Sem::kColor) slot = i + 2;
    const size_t list = t.find("3DSTATE_SO_DECL_LIST");
    CHECK(slot && list != std::string::npos);
    CHECK_EQ(hex_field(t, "Register Index", list), slot);
    CHECK_EQ(hex_field(t, "Stream 0 Vertex Read Length", cmd_at(t, "3DSTATE_STREAMOUT")), (dp.vue_slots + 1) / 2 - 1);
    fb->hw_vram_free(fb, 90u << 20, 4096);
    st.so = {};
    unbind();

    // the largest patch: 32 vertices of 32 vec4s do not fit in the limits of the API, 31 and the patch values do in the entry
    const S::Module big = tess_hs(32, 28);
    st.patch_vertices = 32, dr.count = 32;
    compile(big, tri);
    if (bind(big, tri)) {
        t = draw();
        const auto b = check_tess_urb(t);
        CHECK(b.size() == 4 && b[1].rows == hp.gs_entry_rows && b[1].rows > 240);
        unbind();
    }
    CHECK_EQ(hp.patch.owords(), 2 + 1 + 32 * 31u);

    // multisampled target
    gpu::pipe::Texture tx;
    tx.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tx.target = abi::PipeTexTarget::k2DMS, tx.width = kW, tx.height = kH, tx.samples = 4;
    st.color[0].mem.size = fb->pipe_tex_size(fb, tx), st.color[0].samples = 4, st.rs.flags |= abi::kPipeRsMultisample;
    st.patch_vertices = 3, dr.count = 3;
    if (bind(h, tri)) {
        t = draw();
        CHECK(has_str(field(t, "Number of Multisamples", cmd_at(t, "3DSTATE_MULTISAMPLE")), "2"));
        CHECK_STR(enabled(t, cmd_at(t, "3DSTATE_DS")), "true");
        unbind();
    }
    fb->pipe_shader_destroy(fb, gs), fb->pipe_shader_destroy(fb, st.vs), fb->pipe_shader_destroy(fb, st.fs);
    fb->hw_wait_idle(fb);
    for (uint32_t mib : {80u, 85u, 86u}) fb->hw_vram_free(fb, mib << 20, 1u << 20);
}

// Storage buffers and images of both stages: surfaces, sizes pushed, order of draws
void test_tess_stores(sim::Sim& s, FbDev* fb) {
    section("stores and images of tessellation stages");
    Device& d = dev(fb);
    const S::Dst none{S::File::kNone, 15, false, 0, 0, S::kNoRel};
    const S::Module vs_ir = draw_vs(), fs_ir = draw_fs();
    S::Module h = tess_hs(3), e = tess_ds(S::Domain::kTriangles, S::Spacing::kEqual, true, false);
    for (S::Module* m : {&h, &e}) {
        const uint8_t buf = m == &h ? 4 : 6, img = m == &h ? 1 : 7;
        m->sbuf(buf, true), m->image(img, S::TexTarget::k2D, S::TexRet::kFloat, true);
        m->emit(S::Op::kStG, none, S::msrc(m->imm_u(0, 0, 0, 0)), S::msrc(m->imm_u(1, 2, 3, 4))).unit = buf;
        S::Inst& i = m->emit(S::Op::kStImg, none, S::msrc(m->imm_u(1, 2, 0, 0)), S::msrc(m->imm_f(1, 0, 1, 0)));
        i.unit = img, i.target = S::TexTarget::k2D;
    }
    gpu::pipe::State st;
    st.vs = fb->pipe_shader_create(fb, vs_ir), st.vs_ir = &vs_ir, st.fs = fb->pipe_shader_create(fb, fs_ir), st.fs_ir = &fs_ir;
    st.tcs = fb->pipe_shader_create(fb, h), st.tcs_ir = &h, st.tes = fb->pipe_shader_create(fb, e), st.tes_ir = &e;
    CHECK(st.vs && st.fs && st.tcs && st.tes);
    if (!st.vs || !st.fs || !st.tcs || !st.tes) return;
    st.vp = {0, 0, 100, 70, 0, 1}, st.patch_vertices = 3;
    st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16}, st.nattrib = 2;
    auto bind = [&](uint32_t stage, uint32_t buf, uint32_t img, uint32_t mib, uint32_t w) {
        st.gfx_sbuf[stage][buf] = {uint64_t{mib} << 20, 4096};
        gpu::pipe::Texture& t = st.gfx_img[stage][img].tex;
        t.mem = {uint64_t{mib + 1} << 20, uint64_t{w} * 32 * 4}, t.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t.target = abi::PipeTexTarget::k2D;
        t.width = w, t.height = 32, t.depth = t.levels = 1;
    };
    bind(gpu::pipe::kStageTcs, 4, 1, 100, 64), bind(gpu::pipe::kStageTes, 6, 7, 104, 48);
    gpu::pipe::Draw dr;
    dr.prim = abi::PipePrim::kPatches, dr.count = 3;
    CHECK(gpu_idle(d));
    auto batches = [&](auto&& f) {
        const size_t b0 = s.rcs.batches.size();
        f();
        CHECK(gpu_idle(d));
        return s.rcs.batches.size() - b0;
    };
    auto draw = [&] { CHECK(fb->pipe_draw_supported(fb, st, dr) && fb->pipe_draw(fb, st, dr)); };
    CHECK_EQ(batches(draw), 1u);
    const std::string t = decode(s, s.rcs.batches.back());
    CHECK_EQ(count(t, "unknown instruction"), 0u);
    const uint64_t surf = hex_field(t, "Surface State Base Address");
    const struct {
        const char *stage, *table;
        const S::Module& m;
        uint32_t buf, img, mib, width;
    } want[2] = {{"HS", "Pointer to HS Binding Table", h, 4, 1, 100, 64}, {"DS", "Pointer to DS Binding Table", e, 6, 7, 104, 48}};
    eu::Program vp, hp, dp;
    const char* err = nullptr;
    CHECK(eu::compile(vs_ir, {}, vp, &err));
    eu::CgOptions ho, eo;
    ho.prev_vue = &vp.vue, ho.patch_vertices = 3;
    CHECK(eu::compile(h, ho, hp, &err));
    eo.prev_patch = &hp.patch;
    CHECK(eu::compile(e, eo, dp, &err));
    for (const auto& w : want) {
        const std::string name = w.stage;
        uint32_t size = 0;
        CHECK_EQ(hex_field(t, "Binding Table Entry Count", cmd_at(t, ("3DSTATE_" + name).c_str())), eu::kBtImage + 1);
        const auto* table = static_cast<const uint32_t*>(
            dec_lookup(&s, true, surf + hex_field(t, w.table, cmd_at(t, ("3DSTATE_BINDING_TABLE_POINTERS_" + name).c_str())), &size));
        CHECK(table);
        if (!table) continue;
        auto state = [&](uint32_t bti) {
            const auto* ss = static_cast<const uint32_t*>(dec_lookup(&s, true, surf + table[bti], &size));
            char* x = ss ? xe_dec_struct("RENDER_SURFACE_STATE", ss) : nullptr;
            const std::string r = x ? x : "";
            free(x);
            return r;
        };
        CHECK_EQ(hex_field(state(eu::kBtBuf + w.buf), "Surface Base Address"), pool_gtt(d) + (uint64_t{w.mib} << 20));
        const std::string im = state(eu::kBtImage);
        CHECK(has_str(im, "R8G8B8A8_UNORM") && has_str(im, "SURFTYPE_BUFFER"));
        CHECK_EQ(hex_field(im, "Surface Base Address"), pool_gtt(d) + (uint64_t{w.mib + 1} << 20));
        const eu::Program& p = w.mib == 100 ? hp : dp;
        uint32_t at = ~0u;
        for (uint32_t q = 0; q < p.push.size(); ++q)
            if (p.push[q].binding == eu::kDriverCb && p.push[q].vec4 == 1 + w.img) at = q;
        const auto* c = static_cast<const uint32_t*>(
            dec_lookup(&s, true, hex_field(t, "Buffer[3]", cmd_at(t, ("3DSTATE_CONSTANT_" + name).c_str())) + 16 * uint64_t{at}, &size));
        CHECK(at != ~0u && c && c[0] == w.width && c[1] == 32 && c[2] == 1 && c[3] == w.width);
    }
    // draws that use the same memory are kept apart
    CHECK_EQ(batches([&] { draw(), draw(); }), 2u);
    CHECK_EQ(batches([&] { draw(), bind(gpu::pipe::kStageTcs, 4, 1, 108, 64), bind(gpu::pipe::kStageTes, 6, 7, 112, 48), draw(); }), 1u);
    CHECK_EQ(batches([&] { draw(), bind(gpu::pipe::kStageTcs, 4, 1, 116, 64), draw(); }), 2u);
    for (gpu::pipe::Shader* x : {st.vs, st.fs, st.tcs, st.tes}) fb->pipe_shader_destroy(fb, x);
    fb->hw_wait_idle(fb);
}
