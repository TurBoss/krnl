// Fixed-function outputs of the stage before rasterization that no consumer reads are dropped at link
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static uint32_t prune_out(const Module& m, Sem sem, uint8_t index = 0) {
    for (uint32_t i = 0; i < m.outputs.size(); ++i)
        if (m.outputs[i].sem == sem && m.outputs[i].index == index) return i;
    return ~0u;
}
static bool prune_has(const Module& m, Sem sem, uint8_t index = 0) { return prune_out(m, sem, index) != ~0u; }

static std::string prune_log;

// fs_flags go to the fragment shader as libGL sets them; gs: an optional geometry shader
static bool prune_link(const std::string& vs, const std::string& fs, Program& p, const Capture& cap = {}, uint32_t fs_flags = 0,
                       bool separable = false, const std::string& gs = "") {
    Options o;
    o.max_version = 150, o.max_varying_vec4s = 32;
    Shader v, f, g;
    const bool ok = compile(Stage::kVertex, vs.data(), vs.size(), o, v) && compile(Stage::kFragment, fs.data(), fs.size(), o, f) &&
                    (gs.empty() || compile(Stage::kGeometry, gs.data(), gs.size(), o, g));
    prune_log = std::string(L(v.log)) + L(f.log) + L(g.log);
    if (!ok) return false;
    f.flags |= fs_flags;
    const bool linked = link(v, f, nullptr, 0, p, nullptr, 0, cap, gs.empty() ? nullptr : &g, separable);
    prune_log += L(p.log);
    const char* err = nullptr;
    return linked && validate(p.vs, &err) && (!p.has_gs || validate(p.gs, &err)) && (p.vs_full.code.empty() || validate(p.vs_full, &err));
}

// Every output of vs_full that is not a colour, texture coordinate or fog output stays in vs
static bool prune_others_kept(const Program& p) {
    for (const Io& o : p.vs_full.outputs)
        if (o.sem != Sem::kColor && o.sem != Sem::kBackColor && o.sem != Sem::kTexCoord && o.sem != Sem::kFog && !prune_has(p.vs, o.sem, o.index))
            return false;
    return true;
}

static void run_pruning() {
    const std::string vs_all =
        "varying vec4 v;\nvarying vec4 gl_TexCoord[4];\n"
        "void main() {\n gl_Position = gl_Vertex; v = gl_Vertex * 2.0;\n"
        " gl_FrontColor = vec4(0.1); gl_BackColor = vec4(0.2); gl_FrontSecondaryColor = vec4(0.3); gl_BackSecondaryColor = vec4(0.4);\n"
        " for (int i = 0; i < 4; ++i) gl_TexCoord[i] = vec4(float(i));\n"
        " gl_FogFragCoord = 5.0; gl_PointSize = 2.0; gl_ClipVertex = gl_Vertex;\n}\n";
    const std::string fs_some = "varying vec4 v;\nvoid main() { gl_FragColor = v + gl_Color + gl_TexCoord[2]; }\n";
    Program p;
    CHECK(prune_link(vs_all, fs_some, p), "pruned link: %s", prune_log.c_str());
    CHECK(prune_has(p.vs, Sem::kColor, 0) && prune_has(p.vs, Sem::kBackColor, 0) && prune_has(p.vs, Sem::kTexCoord, 2) && prune_has(p.vs, Sem::kGeneric, 0),
          "outputs the fragment shader reads stay, with the back colour of a front colour it reads");
    CHECK(!prune_has(p.vs, Sem::kColor, 1) && !prune_has(p.vs, Sem::kBackColor, 1) && !prune_has(p.vs, Sem::kTexCoord, 0) &&
              !prune_has(p.vs, Sem::kTexCoord, 1) && !prune_has(p.vs, Sem::kTexCoord, 3) && !prune_has(p.vs, Sem::kFog),
          "unread colour, texture coordinate and fog outputs are dropped");
    CHECK(prune_has(p.vs, Sem::kPosition) && prune_has(p.vs, Sem::kPointSize) && prune_others_kept(p) && (p.flags & kPrgClipVertex),
          "position, point size and clip vertex distances stay");
    CHECK(p.vs_full.outputs.size() == p.vs.outputs.size() + 6 && prune_has(p.vs_full, Sem::kFog) && prune_has(p.vs_full, Sem::kTexCoord, 3),
          "vs_full keeps every output for the raster position (%u and %u)", unsigned(p.vs_full.outputs.size()), unsigned(p.vs.outputs.size()));
    // The kept output still carries its value
    if (const uint32_t out = prune_out(p.vs, Sem::kTexCoord, 2); out != ~0u) {
        interp::Program* ip = interp::create(p.vs);
        interp::Machine m;
        CHECK(ip && m.bind(ip), "interpreter");
        if (ip) {
            for (uint32_t i = 0; i < p.vs.inputs.size(); ++i)
                for (uint32_t c = 0; c < 4; ++c) m.in(i)->v[c][0] = fb(1.0f);
            m.run(1, false);
            CHECK(bf(m.out(out)->v[0][0]) == 2.0f && bf(m.out(out)->v[3][0]) == 2.0f, "gl_TexCoord[2] after the drop");
            interp::destroy(ip);
        }
    }
    {
        gpu::Vec<uint8_t> bin;
        Program l;
        Options o;
        o.max_version = 150, o.max_varying_vec4s = 32;
        CHECK(save(p, 7, bin) && load(bin.data(), bin.size(), 7, o, l) && l.vs_full.outputs.size() == p.vs_full.outputs.size() &&
                  l.vs_full.code.size() == p.vs_full.code.size(),
              "a program binary keeps vs_full");
    }
    // The secondary colour alone keeps the secondary back colour
    Program sec;
    CHECK(prune_link(vs_all, "void main() { gl_FragColor = gl_SecondaryColor; }\n", sec) && prune_has(sec.vs, Sem::kColor, 1) &&
              prune_has(sec.vs, Sem::kBackColor, 1) && !prune_has(sec.vs, Sem::kColor, 0) && !prune_has(sec.vs, Sem::kBackColor, 0),
          "secondary colour: %s", prune_log.c_str());
    // An indexed read may reach every texture coordinate
    Program ix;
    CHECK(prune_link(vs_all, "uniform int n;\nvarying vec4 gl_TexCoord[4];\nvoid main() { gl_FragColor = gl_TexCoord[n]; }\n", ix) && prune_has(ix.vs, Sem::kTexCoord, 0) &&
              prune_has(ix.vs, Sem::kTexCoord, 3) && !prune_has(ix.vs, Sem::kColor, 0),
          "indexed texture coordinate read: %s", prune_log.c_str());
    // Writes with a dynamic index: the one the fragment shader reads stays
    Program iw;
    CHECK(prune_link("uniform int n;\nvarying vec4 gl_TexCoord[4];\nvoid main() { gl_Position = gl_Vertex; gl_FrontColor = vec4(1.0); for (int i = 0; i < n; ++i) gl_TexCoord[i] = vec4(float(i)); }\n",
                     "void main() { gl_FragColor = gl_TexCoord[1]; }\n", iw) &&
              prune_has(iw.vs, Sem::kTexCoord, 1) && !prune_has(iw.vs, Sem::kColor, 0) && !prune_has(iw.vs, Sem::kTexCoord, 2),
          "indexed output write: %s", prune_log.c_str());
    // Transform feedback captures what the fragment shader does not read
    {
        const char* names[] = {"gl_TexCoord[1]", "gl_FogFragCoord", "gl_BackSecondaryColor"};
        Program c;
        CHECK(prune_link(vs_all, fs_some, c, Capture{names, 3, false, 64}) && prune_has(c.vs, Sem::kTexCoord, 1) && prune_has(c.vs, Sem::kFog) &&
                  prune_has(c.vs, Sem::kBackColor, 1) && !prune_has(c.vs, Sem::kTexCoord, 3) && !prune_has(c.vs, Sem::kColor, 1),
              "captured outputs stay: %s", prune_log.c_str());
    }
    // Fragment stages the linker does not see read any output
    const std::string fs_none = "void main() { gl_FragColor = vec4(1.0); }\n";
    Program ff, rep, sep, none;
    CHECK(prune_link(vs_all, fs_none, ff, {}, kShFixedFunction) && prune_has(ff.vs, Sem::kFog) && prune_has(ff.vs, Sem::kTexCoord, 3) && ff.vs_full.code.empty(),
          "fixed-function fragment stand-in: %s", prune_log.c_str());
    CHECK(prune_link(vs_all, fs_none, rep, {}, kShReplaced) && prune_has(rep.vs, Sem::kColor, 1) && prune_has(rep.vs, Sem::kTexCoord, 0) && rep.vs_full.code.empty(),
          "fragment stage an ARB program replaces: %s", prune_log.c_str());
    CHECK(prune_link(vs_all, fs_none, sep, {}, 0, true) && prune_has(sep.vs, Sem::kBackColor, 0) && prune_has(sep.vs, Sem::kFog) && sep.vs_full.code.empty(),
          "separable program: %s", prune_log.c_str());
    CHECK(prune_link("void main() { gl_Position = gl_Vertex; }\n", fs_none, none) && none.vs_full.code.empty(), "nothing to drop: %s", prune_log.c_str());
    // With a geometry shader its outputs are dropped; the vertex shader feeds it all
    Program g;
    CHECK(prune_link("#version 150 compatibility\nvoid main() { gl_Position = gl_Vertex; gl_FrontColor = vec4(0.5); gl_TexCoord[0] = vec4(1.0); gl_TexCoord[1] = vec4(2.0); }\n",
                     "#version 150 compatibility\nvoid main() { gl_FragColor = gl_TexCoord[1]; }\n", g, {}, 0, false,
                     "#version 150 compatibility\nlayout(points) in;\nlayout(points, max_vertices = 1) out;\n"
                     "void main() { gl_Position = gl_in[0].gl_Position; gl_FrontColor = gl_in[0].gl_FrontColor;\n"
                     " gl_TexCoord[0] = gl_in[0].gl_TexCoord[0]; gl_TexCoord[1] = gl_in[0].gl_TexCoord[1]; EmitVertex(); }\n") &&
              prune_has(g.gs, Sem::kTexCoord, 1) && !prune_has(g.gs, Sem::kTexCoord, 0) && !prune_has(g.gs, Sem::kColor, 0) &&
              prune_has(g.vs, Sem::kColor, 0) && prune_has(g.vs, Sem::kTexCoord, 0) && g.vs_full.code.empty(),
          "geometry shader outputs: %s", prune_log.c_str());
}
