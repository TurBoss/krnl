// Frontend bugs the piglit corpus found on the host: what compiles and links
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void run_piglit_fixes() {
    const Stage F = Stage::kFragment;
    Options o = g46_options(true, true);
    o.texture_gather = o.fp64 = true;
    const struct { Stage st; const char* src; bool ok; int line; } t[] = {
#define CP(st, src, ok) {st, src, ok, __LINE__}
        // GLSL 4.00 section 8.9.1: textureQueryLod is core, textureQueryLOD stays the extension's name
        CP(F, "#version 400\nuniform sampler2D s; in vec2 c; out vec4 r; void main() { r.xy = textureQueryLod(s, c); }", true),
        CP(F, "#version 400\nuniform isamplerCubeArray s; in vec3 c; out vec4 r; void main() { r.xy = textureQueryLod(s, c); }", true),
        CP(F, "#version 330\nuniform sampler2D s; in vec2 c; out vec4 r; void main() { r.xy = textureQueryLod(s, c); }", false),
        CP(F, "#version 330\n#extension GL_ARB_texture_query_lod : require\nuniform sampler2D s; in vec2 c; out vec4 r; void main() { r.xy = textureQueryLOD(s, c); }", true),
        // GLSL 4.40 section 4.10 and GL_ARB_shader_image_load_store: no qualifier may be dropped; GLSL 4.50 lets restrict go
        CP(F, "#version 150\n#extension GL_ARB_shader_image_load_store : require\nlayout(rgba32f) restrict uniform image2D x; void f(image2D y) {} void main() { f(x); }", false),
        CP(F, "#version 440\nlayout(rgba32f) restrict uniform image2D x; void f(image2D y) {} void main() { f(x); }", false),
        CP(F, "#version 450\nlayout(rgba32f) restrict uniform image2D x; void f(image2D y) {} void main() { f(x); }", true),
        CP(F, "#version 450\nlayout(rgba32f) coherent uniform image2D x; void f(image2D y) {} void main() { f(x); }", false),
        CP(F, "#version 150\n#extension GL_ARB_shader_image_load_store : require\nlayout(rgba32f) uniform image2D x; void f(restrict image2D y) {} void main() { f(x); }", true),
        // GL_ARB_enhanced_layouts: "if applied to an aggregate containing a double, the offset must also be a multiple of 8"
        CP(Stage::kVertex, "#version 150\n#extension GL_ARB_enhanced_layouts : require\n#extension GL_ARB_gpu_shader_fp64 : require\nlayout(xfb_offset = 4) out block { vec4 a; dvec3 b; }; void main() {}", false),
        CP(Stage::kVertex, "#version 150\n#extension GL_ARB_enhanced_layouts : require\n#extension GL_ARB_gpu_shader_fp64 : require\nlayout(xfb_offset = 8) out block { vec4 a; dvec3 b; }; void main() {}", true),
        CP(Stage::kVertex, "#version 150\n#extension GL_ARB_enhanced_layouts : require\nlayout(xfb_offset = 4) out block { vec4 a; vec3 b; }; void main() {}", true),
#undef CP
    };
    for (const auto& c : t) {
        Shader sh;
        const bool ok = compile(c.st, c.src, strlen(c.src), o, sh);
        CHECK(ok == c.ok, "piglit_fix_cases.inc:%d: %s: %s", c.line, c.ok ? "should compile" : "should fail", L(sh.log));
    }
}
