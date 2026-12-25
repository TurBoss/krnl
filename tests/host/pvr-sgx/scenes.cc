// Scenes the pvr-sgx tests run on every core: each leaves a trace of register writes and command memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "scenes.h"

namespace rig {
namespace {

constexpr uint32_t kCol = abi::kPipeClearColor, kDep = abi::kPipeClearDepth, kSten = abi::kPipeClearStencil;
constexpr uint32_t kRed = 0xff0000ffu, kGreen = 0x00ff00ffu, kBlue = 0x0000ffffu, kWhite = 0xffffffffu; // RGBA vertex colours

const char* kVs = "void main() { gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; gl_FrontColor = gl_Color; gl_TexCoord[0] = gl_MultiTexCoord0; }";
const char* kVsLit = "void main() { gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; gl_FrontColor = gl_Color * 0.5 + vec4(0.25); }";
const char* kFsColor = "void main() { gl_FragColor = gl_Color; }";
const char* kFsTex = "uniform sampler2D s; void main() { gl_FragColor = texture2D(s, gl_TexCoord[0].xy); }";
const char* kFsMod = "uniform sampler2D s; void main() { gl_FragColor = texture2D(s, gl_TexCoord[0].xy) * gl_Color; }";
const char* kFsMul = "uniform sampler2D a, b, c, d; void main() { vec2 t = gl_TexCoord[0].xy;"
                     " gl_FragColor = texture2D(a, t) * texture2D(b, t) + texture2D(c, t) * texture2D(d, t); }";
const char* kFsUni = "uniform vec4 k, m; void main() { gl_FragColor = gl_Color * k + m; }";
const char* kFsCube = "uniform samplerCube s; void main() { gl_FragColor = textureCube(s, vec3(gl_TexCoord[0].xy, 1.0)); }";
const char* kFsDep = "uniform sampler2D a, b; void main() { vec4 o = texture2D(a, gl_TexCoord[0].xy); gl_FragColor = texture2D(b, o.xy); }";
const char* kFsKill = "uniform sampler2D s; void main() { vec4 c = texture2D(s, gl_TexCoord[0].xy); if (c.a < 0.5) discard; gl_FragColor = c; }";

std::vector<uint32_t> pattern(uint32_t n) {
    std::vector<uint32_t> p(n);
    for (uint32_t i = 0; i < n; ++i) p[i] = 0xff000000u | (i * 2654435761u >> 8);
    return p;
}

void present(Rig& r, const Image& im) {
    const auto res = r.fb->pipe_raster_present ? r.fb->pipe_raster_present(r.fb.get(), im.s.mem.vram, im.s.pitch, {0, 0, im.s.width, im.s.height})
                                               : fb::FbDev::RasterResult::kDeclined;
    check(res == fb::FbDev::RasterResult::kSubmitted, "present");
    check(r.pipe->wait_idle(), "present wait");
}

bool resolve(Rig& r, const Image& im) { return r.fb->pipe_resolve_host(r.fb.get(), im.s.mem.vram, im.s.mem.size); }

void init(Rig& r) { r.finish("init"); }

void clear_present(Rig& r) {
    Image im(r.w, r.h);
    auto st = r.state(im);
    r.clear(st, kCol, 0xff336699u);
    r.draw(st, program(kVs, kFsColor), quad(-0.5f, -0.5f, 0.5f, 0.5f, 0, kRed));
    present(r, im);
    check(r.scanout()[0] == 0xff336699u, "clear on the scanout: %08x", r.scanout()[0]);
    r.finish("clear and present");
}

// Coloured triangles through the CPU's transform (a scissor inside the target), as the model rasterises them
void color(Rig& r) {
    Image im(r.w, r.h);
    auto st = r.state(im);
    r.clear(st, kCol, 0xff000000u);
    st.scissor_en = true, st.scissor = {16, 16, r.w - 32, r.h - 32};
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 0, 1, 0, kGreen));
    r.draw(st, program(kVs, kFsColor), quad(0, -1, 1, 1, 0, kBlue));
    check(resolve(r, im), "resolve");
    const auto at = [&](uint32_t x, uint32_t y) { return im.px[y * r.w + x]; };
    check(at(40, 100) == 0xff00ff00u, "left half %08x", at(40, 100));
    check(at(r.w - 40, 100) == 0xff0000ffu, "right half %08x", at(r.w - 40, 100));
    check(at(4, 4) == 0xff000000u, "outside of the scissor %08x", at(4, 4));
    r.finish("colour");
}

void textures(Rig& r) {
    Image im(r.w, r.h);
    const auto a = pattern(64 * 64), b = pattern(50 * 30), mips = pattern(64 * 64 * 2), cube = pattern(32 * 32 * 6), c100 = pattern(100 * 100);
    auto st = r.state(im);
    r.clear(st, kCol, 0xff000000u);
    st.tex[1][0] = texture(a, 64, 64);
    r.draw(st, program(kVs, kFsTex), quad(-1, -1, 0, 0, 0, kWhite));
    st.tex[1][0] = texture(b, 50, 30);
    r.draw(st, program(kVs, kFsMod), quad(0, -1, 1, 0, 0, kRed));
    st.tex[1][0] = texture(mips, 64, 64, 7);
    r.draw(st, program(kVs, kFsTex), quad(-1, 0, 0, 1, 0, kWhite));
    st.tex[1][0] = texture(cube, 32, 32, 1, abi::PipeTexTarget::kCube, 6);
    r.draw(st, program(kVs, kFsCube), quad(0, 0, 1, 1, 0, kWhite));
    st.tex[1][0] = texture(a, 64, 64), st.tex[1][1] = texture(b, 50, 30), st.tex[1][2] = texture(mips, 64, 64, 7), st.tex[1][3] = texture(c100, 100, 100);
    r.draw(st, program(kVs, kFsMul), quad(-1, -1, 1, 1, 0, kWhite));
    r.draw(st, program(kVs, kFsDep), quad(-1, -1, 1, 1, 0, kWhite));
    r.draw(st, program(kVs, kFsKill), quad(-1, -1, 1, 1, 0, kWhite));
    present(r, im);
    r.finish("textures");
}

void uniforms(Rig& r) {
    Image im(r.w, r.h);
    auto st = r.state(im);
    r.clear(st, kCol, 0xff000000u);
    const std::vector<float> k = {1, 0.5f, 0.25f, 1, 0, 0.5f, 0, 1};
    const float mvp[16] = {0.5f, 0, 0, 0, 0, 0.75f, 0, 0, 0, 0, 1, 0, 0.1f, 0.2f, 0, 1};
    r.draw(st, program(kVsLit, kFsUni), quad(-1, -1, 1, 1, 0, kWhite), abi::PipePrim::kTriangles, mvp, &k);
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 1, 1, 0, kWhite), abi::PipePrim::kTriangles, mvp);
    r.draw(st, program(kVs, kFsColor), quad(-0.5f, -1, 1, 1, 0, kRed), abi::PipePrim::kPoints, mvp);
    r.draw(st, program(kVs, kFsColor), quad(-0.5f, -1, 1, 1, 0, kRed), abi::PipePrim::kLines, mvp);
    present(r, im);
    r.finish("uniforms");
}

void depth_stencil(Rig& r) {
    Image im(r.w, r.h), zs(r.w, r.h, F::kZ24UnormS8Uint);
    auto st = r.state(im, &zs);
    r.clear(st, kCol | kDep | kSten, 0xff101010u, 1.0f, 3);
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 1, 1, 0.5f, kRed));
    st.ds.stencil = true;
    st.ds.front = {abi::PipeCompare::kEqual, abi::PipeStencilOp::kKeep, abi::PipeStencilOp::kIncrSat, abi::PipeStencilOp::kReplace, 3, 0xff, 0x0f};
    st.ds.back = st.ds.front;
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 0, 1, 0.25f, kGreen));
    st.ds.back.ref = 5, st.rs.cull = abi::PipeCull::kNone;
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 0, 1, 0.125f, kBlue));
    st.ds.stencil = false, st.rs.flags |= abi::kPipeRsOffsetFill, st.rs.offset_factor = 1, st.rs.offset_units = 2;
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 0, 1, 0.125f, kBlue));
    check(resolve(r, im), "resolve"); // the next pass loads colour and depth
    st.rs.flags &= ~abi::kPipeRsOffsetFill, st.ds.depth_write = false;
    r.draw(st, program(kVs, kFsColor), quad(-0.5f, -1, 0.5f, 1, 0.75f, kBlue));
    check(resolve(r, im) && resolve(r, zs), "resolve");
    r.finish("depth and stencil");
}

void blending(Rig& r) {
    Image im(r.w, r.h), rgba(96, 80, F::kR8G8B8A8Unorm);
    auto st = r.state(im);
    r.clear(st, kCol, 0xff808080u);
    st.blend[0].enable = true;
    st.blend[0].src_rgb = st.blend[0].src_a = abi::PipeBlendFactor::kSrcAlpha;
    st.blend[0].dst_rgb = st.blend[0].dst_a = abi::PipeBlendFactor::kOneMinusSrcAlpha;
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 1, 0, 0, 0xff000080u));
    st.blend[0].src_rgb = abi::PipeBlendFactor::kConstColor, st.blend_color[0] = 0.5f;
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 1, 0, 0, 0xff000080u));
    st.blend[0] = {}, st.blend[0].color_mask = 0x5;
    r.draw(st, program(kVs, kFsColor), quad(-1, 0, 1, 1, 0, kWhite));
    present(r, im);
    auto s2 = r.state(rgba); // another target, smaller and of the other byte order
    r.clear(s2, kCol, 0xff204060u);
    r.draw(s2, program(kVs, kFsColor), quad(-1, -1, 0, 0, 0, kGreen));
    check(resolve(r, rgba), "resolve");
    r.finish("blending");
}

void msaa(Rig& r) {
    Image im(160, 120, F::kB8G8R8A8Unorm, 4), zs(160, 120, F::kZ24UnormS8Uint, 4);
    auto st = r.state(im, &zs);
    r.clear(st, kCol | kDep, 0xff000000u);
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 1, 1, 0, kRed));
    check(resolve(r, im), "resolve");
    r.finish("4x MSAA");
}

void queries(Rig& r) {
    Image im(r.w, r.h);
    auto st = r.state(im);
    r.clear(st, kCol, 0xff000000u);
    auto* q = r.fb->pipe_query_create(r.fb.get(), abi::PipeQueryType::kSamplesPassed, 0);
    check(q && r.fb->pipe_query_begin(r.fb.get(), q), "query begin");
    st.scissor_en = true, st.scissor = {0, 0, 64, 64};
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 1, 1, 0, kRed));
    check(r.fb->pipe_query_end(r.fb.get(), q), "query end");
    uint64_t n = 0;
    check(r.fb->pipe_query_result(r.fb.get(), q, true, n) == fb::QueryState::kReady, "query result");
    check(n >= 64 * 64, "%llu samples", static_cast<unsigned long long>(n));
    r.fb->pipe_query_destroy(r.fb.get(), q);
    r.finish("queries");
}

// Parameter memory runs out twice in a scene; then a render that never ends and the frame after it
void recovery(Rig& r) {
    Image im(r.w, r.h);
    auto st = r.state(im);
    r.clear(st, kCol, 0xff000000u);
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 1, 1, 0, kRed));
    r.m.oom_next = 2;
    present(r, im);
    check(r.dev.threed_ooms() == 2, "%u recoveries", r.dev.threed_ooms());
    r.finish("parameter memory");
    r.m.hang_render = true;
    r.clear(st, kCol, 0xff000000u);
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 1, 1, 0, kRed));
    (void)resolve(r, im);
    r.clear(st, kCol, 0xff445566u);
    r.draw(st, program(kVs, kFsColor), quad(-1, -1, 0, 0, 0, kRed));
    present(r, im);
    check(r.scanout()[r.w - 1] == 0xff445566u, "after the recovery %08x", r.scanout()[r.w - 1]);
    r.finish("recovery");
}

// Several frames in a row, rendered in place where the back buffer is display memory
void frames(Rig& r) {
    Image im(r.w, r.h);
    im.s.mem = {reinterpret_cast<uintptr_t>(r.fb->pixels) + r.w * r.h * 4, uint64_t{r.w} * r.h * 4};
    for (uint32_t i = 0; i < 4; ++i) {
        auto st = r.state(im);
        r.clear(st, kCol, 0xff000000u + i);
        for (uint32_t k = 0; k <= i; ++k) r.draw(st, program(kVs, kFsColor), quad(-1, -1, 0, 0, 0, kRed));
        present(r, im);
        check(r.scanout()[r.w - 1] == 0xff000000u + i, "frame %u: %08x", i, r.scanout()[r.w - 1]);
    }
    r.finish("frames");
}

} // namespace

const std::vector<Scene>& scenes() {
    static const std::vector<Scene> all = {
        {"init", init}, {"present", clear_present}, {"color", color}, {"textures", textures}, {"uniforms", uniforms}, {"depth", depth_stencil},
        {"blend", blending}, {"msaa", msaa}, {"queries", queries}, {"recovery", recovery}, {"frames", frames},
    };
    return all;
}

} // namespace rig
