// Host test of the Kepler SM30 / SM35 shader compiler: GLSL corpus compiles, code structure, envydis cross-check
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Usage: kep_cg_test [-p piglit-tests-dir] [-e envydis] [-d dump-dir]; see run_kep_cg.sh

#include "core/shader/glsl.h"
#include "drivers/nv-fermi/cg/sm20_cg.h"
#include "drivers/nv-fermi/sm20.h"
#include "drivers/nv-kepler/cg/kep_cg.h"
#include "drivers/nv-kepler/cg/sm30.h"
#include "drivers/nv-kepler/cg/sm35.h"
#include "envydis_norm.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace sl = gpu::shader::glsl;
using gpu::shader::Module;
using gpu::shader::Stage;
using fb::nvf::Insn;
namespace kc = fb::kep::cg;

namespace usr { // the user allocator of krnl on libc
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

static int g_fail = 0, g_checks = 0;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                         \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf("\n");                                                                                         \
        }                                                                                                              \
    } while (0)

// --- Kepler-only forms: words as envydis gf100 -V gk104 decodes them ---
static_assert(kc::texbar(0) == 0xf000000000001de6ull);                          // texbar 0x0 (Mesa emitTEXBAR)
static_assert(kc::texbar(3) == 0xf00000000c001de6ull);                          // texbar 0x3
static_assert(kc::ld_lock(fb::nvf::Reg{2}, fb::nvf::Pred{1}, fb::nvf::Reg{4}, 8) ==
              0xa800000020409d85ull);                                           // ld lock $p1 b32 $r2 s[$r4+0x8]
static_assert(kc::ld_lock(fb::nvf::Reg{2}, fb::nvf::Pred{5}, fb::nvf::Reg{4}, 0) == 0xac00000000409d85ull);
static_assert(kc::st_unlock(fb::nvf::Pred{0}, fb::nvf::Reg{4}, 0, fb::nvf::Reg{3}) ==
              0xb80000000040dc85ull);                                           // st unlock $p0 s[$r4] b32 $r3
static_assert(kc::sched_sm30({0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26}) == 0x2262524232221207ull);

struct Unit {
    Insn w;
    const char* text; // envydis text of the instruction, after the address and the words
};
static const Unit kUnits[] = {
    {kc::texbar(0), "texbar 0x0"},
    {kc::texbar(5), "texbar 0x5"},
    {kc::ld_lock(fb::nvf::Reg{2}, fb::nvf::Pred{1}, fb::nvf::Reg{4}, 8), "ld lock $p1 $r2 s[$r4+0x8]"},
    {kc::ld_lock(fb::nvf::Reg{2}, fb::nvf::Pred{5}, fb::nvf::Reg{4}, 0), "ld lock $p5 $r2 s[$r4]"},
    {kc::st_unlock(fb::nvf::Pred{0}, fb::nvf::Reg{4}, 0, fb::nvf::Reg{3}), "st unlock $p0 s[$r4] $r3"},
    {kc::st_unlock(fb::nvf::Pred{6}, fb::nvf::Reg{63}, 0x40, fb::nvf::Reg{1}), "st unlock $p6 s[0x40] $r1"},
    {kc::tex_handle(fb::nvf::texop(fb::nvf::TexOp::kTex, fb::nvf::Reg{0}, fb::nvf::Reg{4}, fb::nvf::RZ, 3, 3, 0xf,
                                   fb::nvf::TexHwDim::k2d, false, fb::nvf::TexLod::kAuto), 0x27),
     "tex p lauto all dfp $r0:$r1:$r2:$r3 t2d $t39 $s0 $r4:$r5 ()"},
};

// --- program corpus ---
struct Prog {
    std::string name;
    std::vector<std::pair<Stage, std::string>> src; // stages in vs, gs, fs order, or one compute shader
};

static std::vector<Prog> builtin_corpus() {
    const char* vs = "#version 150\nin vec4 p; out vec4 c; void main() { gl_Position = p; c = p * 0.5; }\n";
    std::vector<Prog> v;
    auto fs = [&](const char* name, const char* body) { v.push_back({name, {{Stage::kVertex, vs}, {Stage::kFragment, body}}}); };
    auto cs = [&](const char* name, const char* body) { v.push_back({name, {{Stage::kCompute, body}}}); };
    fs("tex2d", "#version 150\nin vec4 c; out vec4 o; uniform sampler2D s; void main() { o = texture(s, c.xy) * c; }\n");
    fs("tex_dep", "#version 150\nin vec4 c; out vec4 o; uniform sampler2D s, t;\n"
                  "void main() { vec4 a = texture(s, c.xy); o = texture(t, a.zw) + a; }\n");
    fs("tex_many", "#version 150\nin vec4 c; out vec4 o; uniform sampler2D s[4];\n"
                   "void main() { o = texture(s[0], c.xy) + texture(s[1], c.yx) + texture(s[2], c.zw) * texture(s[3], c.wz); }\n");
    fs("tex_bias_lod", "#version 150\nin vec4 c; out vec4 o; uniform sampler2D s; uniform samplerCube q;\n"
                       "void main() { o = texture(s, c.xy, c.z) + textureLod(s, c.xy, c.w) + texture(q, c.xyz, 1.0); }\n");
    fs("tex_shadow", "#version 150\nin vec4 c; out vec4 o; uniform sampler2DShadow s; uniform sampler2DArrayShadow a;\n"
                     "uniform samplerCubeShadow q;\n"
                     "void main() { o = vec4(texture(s, c.xyz) + texture(a, c) + texture(q, c), textureLod(s, c.xyz, 1.0), 0, 1); }\n");
    fs("tex_arrays", "#version 150\nin vec4 c; out vec4 o; uniform sampler2DArray a; uniform sampler1DArray b; uniform sampler3D t;\n"
                     "void main() { o = texture(a, c.xyz) + texture(b, c.xy) + texture(t, c.xyz) + textureLod(a, c.xyz, 2.0); }\n");
    fs("tex_offsets", "#version 150\nin vec4 c; out vec4 o; uniform sampler2D s; uniform sampler2DArray a;\n"
                      "void main() { o = textureOffset(s, c.xy, ivec2(1, -2)) + textureLodOffset(a, c.xyz, 1.0, ivec2(-1, 3)) +\n"
                      "  textureGradOffset(s, c.xy, dFdx(c.xy), dFdy(c.xy), ivec2(2, 1)) +\n"
                      "  textureGradOffset(a, c.xyz, dFdx(c.xy), dFdy(c.xy), ivec2(-3, 1)); }\n");
    fs("tex_grad", "#version 150\nin vec4 c; out vec4 o; uniform sampler2D s; uniform samplerCube q; uniform sampler2DShadow d;\n"
                   "void main() { o = textureGrad(s, c.xy, c.zw, c.wz) + textureGrad(q, c.xyz, c.xyz, c.zyx) +\n"
                   "  vec4(textureGrad(d, c.xyz, c.xy, c.yx)); }\n");
    fs("tex_fetch", "#version 150\nin vec4 c; out vec4 o; uniform sampler2D s; uniform sampler2DMS m; uniform sampler2DMSArray ma;\n"
                    "uniform samplerBuffer b; uniform isampler2DArray ia;\n"
                    "void main() { ivec2 i = ivec2(c.xy); o = texelFetch(s, i, 1) + texelFetch(m, i, 2) + texelFetch(ma, ivec3(i, 1), 3) +\n"
                    "  texelFetch(b, i.x) + vec4(texelFetch(ia, ivec3(i, 2), 0)) + texelFetchOffset(s, i, 0, ivec2(1, 1)); }\n");
    fs("tex_size", "#version 150\nin vec4 c; out vec4 o; uniform sampler2D s; uniform samplerCube q; uniform sampler2DArray a;\n"
                   "void main() { o = vec4(textureSize(s, 1), textureSize(q, 0)) + vec4(textureSize(a, 0), 1); }\n");
    fs("tex_gather", "#version 400\nin vec4 c; out vec4 o; uniform sampler2D s; uniform sampler2DShadow d;\n"
                     "void main() { o = textureGather(s, c.xy, 2) + textureGather(d, c.xy, 0.5) + textureGatherOffset(s, c.xy, ivec2(1, 0)) +\n"
                     "  vec4(textureQueryLod(s, c.xy), 0, 0); }\n");
    fs("tex_flow", "#version 150\nin vec4 c; out vec4 o; uniform sampler2D s;\n"
                   "void main() { vec4 a = texture(s, c.xy); if (c.x > 0.5) a = texture(s, a.xy); else discard;\n"
                   "  for (int i = 0; i < int(c.w * 4.0); ++i) { a += texture(s, a.zw); if (a.x > 3.0) break; } o = a; }\n");
    fs("flow", "#version 150\nin vec4 c; out vec4 o; uniform int n;\n"
               "void main() { vec4 a = c; for (int i = 0; i < n; ++i) { if (a.x > 1.0) continue; a = a * a + c;\n"
               "  if (a.y < 0.0) break; } o = a; }\n");
    fs("int_ops", "#version 150\nin vec4 c; out vec4 o; uniform uint u; uniform ivec4 i;\n"
                  "void main() { ivec4 a = i * 3 / (i | 1) + (i >> 2) ^ ivec4(u); uvec4 b = uvec4(a) % uvec4(7u);\n"
                  "  o = vec4(a) + vec4(b) + vec4(min(a, i)) + vec4(max(a.x, 3), abs(i.y), 0, 1) + floor(c) + fract(c) + sqrt(c) +\n"
                  "  exp(c) + log(c) + vec4(ivec4(c * 9.0) / i); }\n");
    v.push_back({"varyings",
                 {{Stage::kVertex, "#version 150\nin vec4 p; out vec4 c; flat out vec4 f; noperspective out vec4 l; centroid out vec4 cc;\n"
                                   "void main() { gl_Position = p; c = p.wzyx; f = p * 2.0; l = p + 1.0; cc = -p; gl_PointSize = p.x; }\n"},
                  {Stage::kFragment, "#version 150\nflat in vec4 f; noperspective in vec4 l; centroid in vec4 cc; in vec4 c; out vec4 o[2];\n"
                                     "void main() { o[0] = f + l + cc + gl_FragCoord + vec4(gl_FrontFacing); o[1] = sin(c) + cos(c);\n"
                                     "  gl_FragDepth = c.z; }\n"}}});
    fs("arrays", "#version 150\nin vec4 c; out vec4 o; uniform vec4 u[16]; uniform int k;\n"
                 "void main() { vec4 t[8]; for (int i = 0; i < 8; ++i) t[i] = u[i + k] * c; o = t[int(c.x * 7.0)] + u[k]; }\n");
    v.push_back({"geometry",
                 {{Stage::kVertex, vs},
                  {Stage::kGeometry, "#version 150\nlayout(triangles) in; layout(triangle_strip, max_vertices = 6) out;\n"
                                     "in vec4 c[]; out vec4 g; uniform sampler2D s;\n"
                                     "void main() { for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position;\n"
                                     "  g = c[i] + textureLod(s, c[i].xy, 0.0); EmitVertex(); } EndPrimitive(); }\n"},
                  {Stage::kFragment, "#version 150\nin vec4 g; out vec4 o; void main() { o = g; }\n"}}});
    v.push_back({"vertex_tex",
                 {{Stage::kVertex, "#version 150\nin vec4 p; out vec4 c; uniform sampler2D s; uniform sampler2DArray a;\n"
                                   "void main() { c = texture(s, p.xy) + textureLod(a, p.xyz, 1.0) + textureGrad(s, p.xy, p.zw, p.wz);\n"
                                   "  gl_Position = p + texelFetch(s, ivec2(p.zw), 0); }\n"},
                  {Stage::kFragment, "#version 150\nin vec4 c; out vec4 o; void main() { o = c; }\n"}}});
    cs("cs_shared_atomics",
       "#version 430\nlayout(local_size_x = 64) in; shared uint s[64]; shared int m;\n"
       "layout(std430, binding = 0) buffer B { uint d[]; };\n"
       "void main() { uint i = gl_LocalInvocationIndex; s[i] = i; atomicAdd(s[(i + 1u) & 63u], 1u); atomicMin(m, int(i));\n"
       "  atomicExchange(s[i ^ 1u], 7u); atomicCompSwap(s[0], 3u, i); atomicOr(s[2], i); barrier();\n"
       "  d[gl_GlobalInvocationID.x] = s[i] + uint(m); }\n");
    cs("cs_buffers",
       "#version 430\nlayout(local_size_x = 8, local_size_y = 8) in; layout(std430, binding = 0) buffer A { vec4 a[]; };\n"
       "layout(std430, binding = 1) buffer C { uint n; vec4 b[]; };\n"
       "void main() { uint i = gl_GlobalInvocationID.y * 64u + gl_GlobalInvocationID.x; b[i] = a[i] * 2.0 + a[i + 1u];\n"
       "  atomicAdd(n, 1u); memoryBarrier(); }\n");
    cs("cs_images",
       "#version 430\nlayout(local_size_x = 16) in; layout(rgba8, binding = 0) uniform image2D im;\n"
       "layout(r32ui, binding = 1) uniform uimage2D ui; layout(rgba32f, binding = 2) uniform image2DArray ia;\n"
       "void main() { ivec2 p = ivec2(gl_GlobalInvocationID.xy); vec4 v = imageLoad(im, p); imageStore(im, p, v.wzyx);\n"
       "  imageAtomicAdd(ui, p, 1u); imageStore(ia, ivec3(p, 1), imageLoad(ia, ivec3(p, 0)) + vec4(imageSize(im), 0, 0)); }\n");
    cs("cs_tex",
       "#version 430\nlayout(local_size_x = 32) in; uniform sampler2D s; layout(std430, binding = 0) buffer B { vec4 d[]; };\n"
       "void main() { uint i = gl_GlobalInvocationID.x; vec4 a = textureLod(s, vec2(i) / 32.0, 0.0);\n"
       "  d[i] = a + texelFetch(s, ivec2(i, 0), 0) + textureLod(s, a.xy, 1.0); }\n");
    return v;
}

// [vertex shader] / [fragment shader] / [geometry shader] / [compute shader] sections of a piglit shader_test
static bool parse_shader_test(const std::string& path, Prog& p) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::string text;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) text.append(buf, n);
    std::fclose(f);
    int stage = -1; // index into the Stage of the current section, -2 for other sections
    bool passthrough = false, tess = false;
    std::string cur;
    std::pair<Stage, std::string> st[4];
    bool have[4] = {};
    auto flush = [&]() {
        if (stage >= 0) st[stage].second = cur, have[stage] = true;
        cur.clear();
    };
    for (size_t at = 0; at < text.size();) {
        size_t e = text.find('\n', at);
        if (e == std::string::npos) e = text.size();
        const std::string line = text.substr(at, e - at);
        at = e + 1;
        if (!line.empty() && line[0] == '[') {
            flush();
            stage = -2;
            if (line.rfind("[vertex shader passthrough]", 0) == 0) passthrough = true;
            else if (line.rfind("[vertex shader]", 0) == 0) stage = 0, st[0].first = Stage::kVertex;
            else if (line.rfind("[geometry shader]", 0) == 0) stage = 1, st[1].first = Stage::kGeometry;
            else if (line.rfind("[fragment shader]", 0) == 0) stage = 2, st[2].first = Stage::kFragment;
            else if (line.rfind("[compute shader]", 0) == 0) stage = 3, st[3].first = Stage::kCompute;
            else if (line.find("tessellation") != std::string::npos) tess = true;
            else if (line.find("shader") != std::string::npos && line.find("file") != std::string::npos) tess = true;
            continue;
        }
        if (stage >= 0) cur += line + "\n";
    }
    flush();
    if (tess) return false;
    p.src.clear();
    if (have[3]) {
        p.src.push_back(st[3]);
        return true;
    }
    if (!have[0] && !have[2]) return false;
    if (!have[0]) passthrough = true;
    if (passthrough) p.src.push_back({Stage::kVertex, "#version 130\nin vec4 piglit_vertex; void main() { gl_Position = piglit_vertex; }\n"});
    else p.src.push_back(st[0]);
    if (have[1]) p.src.push_back(st[1]);
    p.src.push_back(have[2] ? st[2] : std::pair<Stage, std::string>{Stage::kFragment, "void main() { gl_FragColor = vec4(1.0); }\n"});
    return true;
}

static void list_tests(const std::string& dir, std::vector<std::string>& out) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        const std::string p = dir + "/" + n;
        struct stat s;
        if (stat(p.c_str(), &s)) continue;
        if (S_ISDIR(s.st_mode)) list_tests(p, out);
        else if (n.size() > 12 && n.compare(n.size() - 12, 12, ".shader_test") == 0) out.push_back(p);
    }
    closedir(d);
}

static sl::Options glsl_options() {
    sl::Options so;
    so.max_version = 460, so.max_es = 320;
    so.instancing = so.texture_array = so.texture_ms = so.uniform_blocks = so.texture_lod = so.texture_gather = true;
    so.cube_array = so.separate = so.sample_shading = so.vertex_layer = so.derivative_control = true;
    so.tex_offsets = so.storage_buffers = so.atomic_counters = so.images = so.compute = true;
    so.gpu_shader5 = so.fp64 = so.vertex_attrib_64bit = so.shader_precision = so.draw_parameters = true;
    so.max_viewports = 16, so.max_dual_source_draw_buffers = 1;
    for (unsigned s = 0; s < sl::kStages; ++s) so.max_storage_blocks[s] = 8, so.max_counter_buffers[s] = 1,
                                                           so.max_counters[s] = 8, so.max_images[s] = 8;
    so.max_combined_storage_blocks = 16, so.max_storage_bindings = 16, so.max_storage_block_size = 1u << 27;
    so.max_combined_counter_buffers = 1, so.max_combined_counters = 8, so.max_counter_bindings = 1, so.max_counter_buffer_size = 32;
    so.max_combined_images = 8, so.max_image_units = 8, so.max_shader_outputs = 16;
    for (unsigned k = 0; k < 3; ++k) so.max_group_count[k] = 65535, so.max_group_size[k] = k == 2 ? 64 : 1024;
    so.max_group_invocations = 1024, so.max_shared_bytes = 49152, so.max_compute_texture_units = 16;
    return so;
}

// --- compile and check ---
struct Out {
    std::vector<uint32_t> words; // instructions of all programs, in groups (SM30 or SM35)
    std::vector<size_t> start;   // first word of each program
    std::vector<std::string> names;
};
static Out g_out[2];
static unsigned g_programs = 0, g_stages = 0, g_sm20_fail = 0, g_link_fail = 0, g_texbars = 0, g_tex = 0;

// Group layout, scheduling words, texture handles, no Fermi-only forms
static void check_structure(const std::string& name, unsigned sm, const fb::nvf::Sm20Program& p, size_t hdr) {
    const size_t n = p.code.size() - hdr;
    CHECK(n % 16 == 0 && n >= 16, "%s sm%u: %zu code words, not whole groups", name.c_str(), sm, n);
    for (size_t g = 0; g + 16 <= n; g += 16) {
        const uint64_t s = uint64_t(p.code[hdr + g]) | uint64_t(p.code[hdr + g + 1]) << 32;
        const bool ok = sm == 30 ? (s & 0xf) == 7 && (s >> 60) == 2 : (s & 3) == 0 && (s >> 58) == 2;
        CHECK(ok, "%s sm%u: group %zu scheduling word %016llx", name.c_str(), sm, g / 16, (unsigned long long)s);
        if (sm != 30) continue;
        for (size_t k = 2; k < 16; k += 2) {
            const Insn w = uint64_t(p.code[hdr + g + k]) | uint64_t(p.code[hdr + g + k + 1]) << 32;
            const unsigned u = unsigned(w & 7), o = unsigned(w >> 58);
            if (kc::is_tex(w)) {
                const unsigned h = unsigned(w >> 32) & 0xff;
                ++g_tex;
                CHECK(((w >> 40) & 0x1f) == 0 && h >= fb::kep::kKepTexHandles / 4 && h < fb::kep::kKepBufInfo / 4 &&
                          (p.tex_mask >> (h - fb::kep::kKepTexHandles / 4) & 1),
                      "%s: texture handle form %016llx", name.c_str(), (unsigned long long)w);
            }
            if (u == 6 && o == 0x3c) ++g_texbars;
            CHECK(!(u == 5 && (o == 0x31 || o == 0x33 || o == 0x35 || o == 0x37 || o == 0x3c)), "%s: Fermi-only memory op %016llx",
                  name.c_str(), (unsigned long long)w);
        }
    }
}

static void compile_module(const std::string& name, const Module& m) {
    static fb::nvf::Sm20Image imgs[32];
    for (auto& i : imgs) i.fmt.bits[0] = 32, i.fmt.kind = fb::nv::kImgUint;
    fb::nvf::Sm20Options o;
    o.images = imgs;
    fb::nvf::Sm20Program ref;
    const char* err = nullptr;
    if (!fb::nvf::sm20_compile(m, o, ref, &err)) { // the corpus is what the shared lowering accepts
        ++g_sm20_fail;
        return;
    }
    ++g_stages;
    const size_t hdr = m.stage == Stage::kCompute ? 0 : 20;
    for (unsigned k = 0; k < 2; ++k) {
        const unsigned sm = k ? 35 : 30;
        fb::nvf::Sm20Program p;
        const bool ok = fb::kep::kep_compile(m, sm, o, p, &err);
        CHECK(ok, "%s sm%u: %s", name.c_str(), sm, err ? err : "?");
        if (!ok) continue;
        CHECK(std::memcmp(p.code.data(), ref.code.data(), 4 * hdr) == 0, "%s sm%u: SPH differs from SM20", name.c_str(), sm);
        CHECK(p.tex_mask == ref.tex_mask, "%s sm%u: textures %x, SM20 %x", name.c_str(), sm, p.tex_mask, ref.tex_mask);
        check_structure(name, sm, p, hdr);
        Out& out = g_out[k];
        out.start.push_back(out.words.size()), out.names.push_back(name);
        out.words.insert(out.words.end(), p.code.data() + hdr, p.code.data() + p.code.size());
    }
}

static void compile_prog(const Prog& pr, bool verbose) {
    const sl::Options so = glsl_options();
    sl::Shader sh[4];
    const sl::Shader* by[5] = {};
    for (size_t i = 0; i < pr.src.size(); ++i) {
        const auto& s = pr.src[i];
        if (!sl::compile(s.first, s.second.data(), s.second.size(), so, sh[i])) {
            if (verbose) std::printf("%s: %s", pr.name.c_str(), sh[i].log.size() ? sh[i].log.data() : "compile failed\n");
            ++g_link_fail;
            return;
        }
        by[unsigned(s.first)] = &sh[i];
    }
    sl::Program p;
    const bool cs = pr.src.size() == 1 && pr.src[0].first == Stage::kCompute;
    const bool ok = cs ? sl::link_compute(sh[0], p)
                       : by[unsigned(Stage::kVertex)] && by[unsigned(Stage::kFragment)] &&
                             sl::link(*by[unsigned(Stage::kVertex)], *by[unsigned(Stage::kFragment)], nullptr, 0, p, nullptr, 0, {},
                                      by[unsigned(Stage::kGeometry)]);
    if (!ok) {
        if (verbose) std::printf("%s: %s", pr.name.c_str(), p.log.size() ? p.log.data() : "link failed\n");
        ++g_link_fail;
        return;
    }
    ++g_programs;
    if (cs) return compile_module(pr.name + ":cs", p.vs);
    compile_module(pr.name + ":vs", p.vs);
    if (p.has_gs) compile_module(pr.name + ":gs", p.gs);
    compile_module(pr.name + ":fs", p.fs);
}

// --- envydis ---
static std::vector<std::string> disasm(const std::string& envydis, const std::string& file, unsigned sm) {
    const std::string cmd = envydis + (sm == 30 ? " -m gf100 -V gk104" : " -m gk110") + " -i -n " + file;
    std::vector<std::string> lines;
    FILE* f = popen(cmd.c_str(), "r");
    if (!f) return lines;
    char buf[1024];
    while (std::fgets(buf, sizeof(buf), f)) {
        std::string l = buf;
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        if (!l.empty()) lines.push_back(l); // gk110 separates blocks with empty lines
    }
    pclose(f);
    return lines;
}

static bool write_words(const std::string& path, const uint32_t* w, size_t n) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    for (size_t i = 0; i < n; ++i) { // little-endian file whatever the host order
        const uint8_t b[4] = {uint8_t(w[i]), uint8_t(w[i] >> 8), uint8_t(w[i] >> 16), uint8_t(w[i] >> 24)};
        std::fwrite(b, 1, 4, f);
    }
    return std::fclose(f) == 0;
}

static const std::string* program_of(const Out& o, size_t word) {
    size_t k = 0;
    while (k + 1 < o.start.size() && o.start[k + 1] <= word) ++k;
    return o.start.empty() ? nullptr : &o.names[k];
}

static void envydis_units(const std::string& envydis, const std::string& dir) {
    std::vector<uint32_t> w;
    for (const Unit& u : kUnits) w.push_back(uint32_t(u.w)), w.push_back(uint32_t(u.w >> 32));
    const std::string f = dir + "/units30.bin";
    CHECK(write_words(f, w.data(), w.size()), "write %s", f.c_str());
    const auto lines = disasm(envydis, f, 30);
    CHECK(lines.size() == std::size(kUnits), "units: %zu lines from envydis", lines.size());
    for (size_t i = 0; i < lines.size() && i < std::size(kUnits); ++i)
        CHECK(envy::text(lines[i]) == kUnits[i].text, "unit %zu: envydis '%s', want '%s'", i, envy::text(lines[i]).c_str(), kUnits[i].text);
}

static void envydis_corpus(const std::string& envydis, const std::string& dir) {
    std::vector<std::string> text30;
    for (unsigned k = 0; k < 2; ++k) {
        const unsigned sm = k ? 35 : 30;
        const std::string f = dir + (k ? "/corpus35.bin" : "/corpus30.bin");
        CHECK(write_words(f, g_out[k].words.data(), g_out[k].words.size()), "write %s", f.c_str());
        const auto lines = disasm(envydis, f, sm);
        CHECK(lines.size() * 2 == g_out[k].words.size(), "sm%u: %zu envydis lines for %zu words", sm, lines.size(), g_out[k].words.size());
        unsigned bad = 0, benign = 0;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (!k) text30.push_back(envy::text(lines[i]));
            const int b = k ? envy::problem35(lines[i], i < text30.size() ? text30[i] : "") : envy::problem(lines[i], sm);
            benign += b == 1;
            if (b == 2 && ++bad <= 20) {
                const std::string* p = program_of(g_out[k], 2 * i);
                std::printf("FAIL envydis sm%u %s: %s%s%s\n", sm, p ? p->c_str() : "?", lines[i].c_str(), k ? " / sm30: " : "",
                            k && i < text30.size() ? text30[i].c_str() : "");
            }
        }
        g_checks += 1, g_fail += bad != 0;
        std::printf("envydis sm%u: %zu instructions, %u undecoded, %u known benign\n", sm, lines.size(), bad, benign);
    }
    CHECK(g_out[0].words.size() == g_out[1].words.size() && g_out[0].start == g_out[1].start, "sm30 and sm35 layouts differ");
}

int main(int argc, char** argv) {
    std::string piglit, envydis, dump = "tmp/kep-cg-test";
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "-p")) piglit = argv[i + 1];
        else if (!std::strcmp(argv[i], "-e")) envydis = argv[i + 1];
        else if (!std::strcmp(argv[i], "-d")) dump = argv[i + 1];
    }
    for (const Prog& p : builtin_corpus()) {
        const unsigned before = g_programs;
        compile_prog(p, true);
        CHECK(g_programs == before + 1, "builtin %s does not compile or link", p.name.c_str());
    }
    const unsigned builtin_stages = g_stages;
    CHECK(g_sm20_fail == 0, "%u builtin stages refused by sm20_compile", g_sm20_fail);
    if (!piglit.empty()) {
        std::vector<std::string> tests;
        list_tests(piglit, tests);
        for (const std::string& t : tests) {
            Prog p;
            p.name = t.substr(piglit.size() + 1);
            if (parse_shader_test(t, p)) compile_prog(p, false);
        }
        std::printf("piglit: %zu shader_tests, %u programs linked, %u not compiled or linked by the GLSL frontend\n", tests.size(),
                    g_programs - unsigned(builtin_corpus().size()), g_link_fail);
    }
    std::printf("corpus: %u programs, %u stages (%u builtin), %u stages refused by sm20_compile too; %u textures, %u TEXBAR\n",
                g_programs, g_stages, builtin_stages, g_sm20_fail, g_tex, g_texbars);
    if (!envydis.empty()) {
        mkdir(dump.c_str(), 0755);
        envydis_units(envydis, dump);
        envydis_corpus(envydis, dump);
    }
    std::printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
