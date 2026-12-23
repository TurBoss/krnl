// GLSL ES 3.00 and 3.10: what compiles and links, defaults and constants
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static Options es3_options(uint32_t es) {
    Options o = g46_options(true, true);
    o.max_version = 330, o.max_es = es, o.compute = o.storage_buffers = true, o.max_storage_blocks[0] = o.max_storage_blocks[1] = o.max_storage_blocks[uint32_t(Stage::kCompute)] = 4;
    o.max_storage_bindings = o.max_combined_storage_blocks = 8, o.max_storage_block_size = 1u << 27, o.max_group_invocations = 128, o.max_shared_bytes = 32768, o.max_compute_texture_units = 16;
    for (uint32_t i = 0; i < 3; ++i) o.max_group_count[i] = 65535, o.max_group_size[i] = 128;
    o.uniform_blocks = true, o.max_block_size = 16384, o.max_uniform_bindings = 36, o.tex_offsets = o.texture_lod = o.texture_gather = o.instancing = true;
    o.texture_ms = o.texture_array = true, o.max_draw_buffers = 8;
    return o;
}

static void run_es3() {
    const Stage V = Stage::kVertex, F = Stage::kFragment, C = Stage::kCompute;
    const std::string e = "#version 300 es\n", n = "#version 310 es\n", p = "precision mediump float;\n";
    const std::string o = p + "out vec4 c; void main() { c = vec4(0); ", ov = "void main() { gl_Position = vec4(0); ";
    const struct { Stage st; std::string src; uint32_t es; bool ok; int line; } t[] = {
#define E3(st, src, ok) {st, src, 310, ok, __LINE__}
        E3(F, e + o + "}", true), E3(V, e + ov + "}", true), E3(F, n + o + "}", true), {F, n + o + "}", 300, false, __LINE__}, {F, e + o + "}", 100, false, __LINE__},
        E3(F, "#version 300\n" + o + "}", false), E3(F, "#version 320 es\n" + o + "}", false), E3(F, "#version 330 es\n" + o + "}", false), E3(F, "#version 300 core\n" + o + "}", false),
        // Predefined macros, directives
        E3(V, e + "#if __VERSION__ != 300 || GL_ES != 1 || !defined(GL_FRAGMENT_PRECISION_HIGH) || defined(GL_core_profile) || defined(GL_ARB_gpu_shader5)\n#error\n#endif\n" + ov + "}", true),
        E3(V, n + "#if __VERSION__ != 310\n#error\n#endif\n" + ov + "}", true), E3(V, e + "#if UNDEFINED\n#endif\n" + ov + "}", false), E3(V, e + "#ifdef UNDEFINED\n#endif\n" + ov + "}", true),
        E3(V, e + "#define J(a, b) a##b\n" + ov + "}", false), E3(V, e + "#define A 1\n#define A 2\n" + ov + "}", false), E3(V, e + "#define GL_x 1\n" + ov + "}", false),
        E3(V, e + "#extension GL_ARB_gpu_shader5 : require\n" + ov + "}", false), E3(V, e + "#extension GL_ARB_gpu_shader5 : enable\n" + ov + "}", true),
        E3(F, e + "#pragma STDGL invariant(all)\n" + o + "}", false), E3(V, e + "#pragma STDGL invariant(all)\n" + ov + "}", true),
        E3(V, e + "int a\\\nb; " + ov + "}", true), E3(V, e + ov + "int " + std::string(1024, 'a') + "; }", true), E3(V, e + ov + "int " + std::string(1025, 'a') + "; }", false),
        // Reserved words
        E3(V, e + ov + "int attribute; }", false), E3(V, e + "varying vec4 v; " + ov + "}", false), E3(V, e + ov + "double d; }", false), E3(V, e + ov + "int sample; }", false),
        E3(V, e + ov + "int texture2D; }", true), E3(V, e + ov + "int goto; }", false), E3(V, e + ov + "int a__b; }", true), E3(V, e + ov + "int gl_a; }", false),
        // Precision
        E3(F, e + "out vec4 c; void main() { c = vec4(0); }", false), E3(F, e + "out highp vec4 c; void main() { c = vec4(0); }", true), E3(F, e + o + "float x; }", true),
        E3(F, e + "out highp vec4 c; void main() { float x = 1.0; c = vec4(x); }", false), E3(F, e + "out highp vec4 c; void main() { { precision lowp float; float x; } c = vec4(0); }", true),
        E3(F, e + "out highp vec4 c; void main() { { precision lowp float; } float x; c = vec4(0); }", false), E3(F, e + o + "int i; uint u; }", true),
        E3(F, e + "uniform sampler3D s; " + o + "}", false), E3(F, e + "uniform sampler2D s; " + o + "}", true), E3(F, e + "uniform isampler2D s; " + o + "}", false),
        E3(F, e + "precision lowp sampler3D; uniform sampler3D s; " + o + "}", true), E3(F, e + "uniform lowp sampler2DArray s; " + o + "}", true), E3(V, e + "uniform sampler2DShadow s; " + ov + "}", false),
        E3(V, e + "precision highp vec3; " + ov + "}", false), E3(V, e + "precision highp bool; " + ov + "}", false), E3(V, e + "uniform highp bool b; " + ov + "}", false), E3(V, e + "float f; vec4 g; " + ov + "}", true),
        // Conversions and operators
        E3(V, e + ov + "float x = 1; }", false), E3(V, e + ov + "float x = 1.0f; }", true), E3(V, e + ov + "float x = float(1) * 2; }", false), E3(V, e + ov + "uint u = 1u; u <<= 2; int i = 5 % 3; }", true),
        E3(V, e + ov + "uint u = 1; }", false), E3(V, e + "float f(float a) { return a; } " + ov + "f(1); }", false), E3(V, e + ov + "gl_Position.x = max(1.0, 2); }", false),
        E3(V, e + ov + "int a[2] = int[2](1, 2); int b[2]; b = a; if (a == b) b = int[](3, 4); int l = a.length(); }", true), E3(V, e + ov + "int a[2] = int[3](1, 2, 3); }", false),
        E3(V, e + ov + "int a[]; }", false), E3(V, e + ov + "int a[] = int[](1, 2); }", true), E3(V, e + ov + "int a[2][3]; }", false), E3(V, n + ov + "int a[2][3] = int[2][3](int[3](1, 2, 3), int[3](4, 5, 6)); }", true),
        E3(V, e + ov + "int[2] a[3]; }", false), E3(V, n + ov + "int[2] a[3]; }", true), E3(V, e + ov + "const int k = (1, 2); }", false), E3(V, e + ov + "int a[(1, 2)]; }", false),
        E3(V, e + ov + "int l[2] = int[2](1, 2); l.length; }", false), E3(V, e + ov + "int i = { 1 }; }", false), E3(V, e + "struct S { float a; }; " + ov + "S s = S(1.0), u = s; if (s == u) s.a = 2.0; }", true),
        // Declarations
        E3(V, e + "uniform float u = 1.0; " + ov + "}", false), E3(V, e + "uniform float u; float g = u; " + ov + "}", false), E3(V, e + "const float k = sin(1.0); float g = k; " + ov + "}", true),
        E3(V, e + "in vec4 a; layout(location = 3) in mat3 b; in ivec2 i; in uint u; " + ov + "}", true), E3(V, e + "in bool b; " + ov + "}", false), E3(V, e + "in vec4 a[2]; " + ov + "}", false),
        E3(V, e + "struct S { vec4 a; }; in S s; " + ov + "}", false), E3(V, e + "flat out int i; smooth out vec4 v; centroid out vec4 w; flat out ivec2 a[2]; " + ov + "}", true), E3(V, e + "out int i; " + ov + "}", false),
        E3(V, e + "noperspective out vec4 v; " + ov + "}", false), E3(V, e + "flat centroid out vec4 v; " + ov + "}", true), E3(V, e + "struct S { vec4 a; }; out S s; " + ov + "}", true),
        E3(V, e + "struct T { vec4 a; }; struct S { T a; }; out S s; " + ov + "}", false), E3(V, e + "struct S { vec4 a[2]; }; out S s; " + ov + "}", false), E3(V, e + "struct S { vec4 a; }; out S s[2]; " + ov + "}", false),
        E3(F, e + p + "flat in uint u; in vec3 v[2]; struct S { vec4 a; }; in S s; out vec4 c; void main() { c = v[1].xyzz + s.a; }", true), E3(F, e + p + "in int u; out vec4 c; void main() { c = vec4(u); }", false),
        E3(V, e + "invariant gl_Position; invariant out vec4 v; " + ov + "}", true), E3(F, e + p + "invariant in vec4 v; out vec4 c; void main() { c = v; }", false),
        E3(V, e + "layout(location = 0) out vec4 v; " + ov + "}", false), E3(V, n + "layout(location = 0) out vec4 v; " + ov + "}", true), E3(V, e + "layout(location = 0) uniform vec4 v; " + ov + "}", false),
        E3(V, n + "layout(location = 2) uniform highp vec4 v; " + ov + "}", true), E3(V, e + "const in vec4 v; " + ov + "}", false), E3(V, e + "out centroid vec4 v; " + ov + "}", false), E3(V, n + "highp out vec4 v; " + ov + "}", true),
        E3(V, e + "in vec4 a, a; " + ov + "}", false), E3(V, e + "void f(const in float a) {} " + ov + "f(1.0); }", true), E3(V, e + "int f() { return 1; } int f; " + ov + "}", false),
        E3(V, e + "float sin(float a) { return a; } " + ov + "}", false), E3(V, e + "float bitCount(float a) { return a; } " + ov + "}", true), E3(V, n + "float bitCount(float a) { return a; } " + ov + "}", false),
        E3(V, e + "void f(int a[2]) {} int[2] g() { return int[2](1, 2); } " + ov + "f(g()); }", true), E3(V, e + ov + "float f(float x); }", false), E3(V, e + "void main(int a) {}", false),
        // Fragment outputs
        E3(F, e + p + "out vec4 a; out vec4 b; void main() { a = b = vec4(0); }", false), E3(F, e + p + "layout(location = 1) out vec4 a; layout(location = 0) out vec4 b; void main() { a = b = vec4(0); }", true),
        E3(F, e + p + "out vec4 a[3]; void main() { a[1] = vec4(0); }", true), E3(F, e + p + "out vec4 a[3]; void main() { for (int i = 0; i < 3; i++) a[i] = vec4(0); }", false), E3(F, e + p + "out mat2 a; void main() { a = mat2(0); }", false),
        E3(F, e + "out highp ivec2 a; void main() { a = ivec2(1); gl_FragDepth = 0.5; }", true), E3(F, e + "void main() { gl_FragColor = vec4(0); }", false), E3(F, e + "void main() { gl_FragData[0] = vec4(0); }", false),
        // Uniform blocks
        E3(V, e + "layout(std140, column_major) uniform B { vec4 a; layout(row_major) mat4 m; } b[2]; " + ov + "gl_Position = b[1].a; }", true), E3(V, e + "uniform B { sampler2D s; }; " + ov + "}", false),
        E3(V, e + "layout(std140, binding = 1) uniform B { vec4 a; }; " + ov + "}", false), E3(V, n + "layout(std140, binding = 1) uniform B { vec4 a; }; " + ov + "gl_Position = a; }", true), E3(V, e + "out B { vec4 a; }; " + ov + "}", false),
        E3(V, e + "layout(STD140) uniform B { vec4 a; }; " + ov + "}", false), E3(V, e + "uniform B { float a[]; }; " + ov + "}", false), E3(V, e + "uniform B { vec4 a; } b[2]; uniform int i; " + ov + "gl_Position = b[i].a; }", false),
        // Samplers
        E3(F, e + "uniform sampler2D s[2]; uniform int i; " + o + "c = texture(s[i], vec2(0)); }", false), E3(F, e + "uniform sampler2D s[2]; " + o + "c = texture(s[1], vec2(0)) + textureLod(s[0], vec2(0), 1.0) + texelFetch(s[0], ivec2(0), 0) + textureProj(s[0], vec3(1)) + textureOffset(s[0], vec2(0), ivec2(1)); }", true),
        E3(F, e + "uniform sampler2D s; " + o + "c = texture2D(s, vec2(0)); }", false), E3(F, e + "uniform samplerCube s; " + o + "c = textureGrad(s, vec3(0), vec3(1), vec3(0)) + vec4(textureSize(s, 0), 0, 0); }", true),
        E3(F, e + "uniform highp sampler1D s; " + o + "}", false), E3(F, e + "uniform highp sampler2DRect s; " + o + "}", false), E3(F, e + "uniform highp samplerBuffer s; " + o + "}", false), E3(F, e + "uniform highp sampler2DMS s; " + o + "}", false),
        E3(F, n + "uniform highp sampler2DMS s; " + o + "c = texelFetch(s, ivec2(0), 1) + vec4(textureSize(s), 0, 0); }", true), E3(F, n + "uniform highp sampler2DMSArray s; " + o + "}", false), E3(F, n + "uniform highp samplerCubeArray s; " + o + "}", false),
        E3(F, n + "uniform sampler2D s; uniform highp sampler2DShadow d; " + o + "c = textureGather(s, vec2(0)) + textureGather(s, vec2(0), 2) + textureGatherOffset(s, vec2(0), ivec2(1), 1) + textureGather(d, vec2(0), 0.5); }", true),
        E3(F, e + "uniform sampler2D s; " + o + "c = textureGather(s, vec2(0)); }", false), E3(F, n + "uniform sampler2D s; uniform ivec2 i; " + o + "c = textureGatherOffset(s, vec2(0), i); }", false),
        E3(F, n + "uniform sampler2D s; " + o + "c = textureGatherOffsets(s, vec2(0), ivec2[4](ivec2(0), ivec2(0), ivec2(0), ivec2(0))); }", false), E3(F, n + "uniform sampler2D s; " + o + "c = vec4(textureQueryLevels(s)); }", false),
        E3(F, n + "uniform sampler2D s; " + o + "c = vec4(textureQueryLod(s, vec2(0)), 0, 0); }", false), E3(F, n + "layout(binding = 2) uniform sampler2D s; " + o + "c = texture(s, vec2(0)); }", true), E3(F, e + "layout(binding = 2) uniform sampler2D s; " + o + "}", false),
        // Built-in functions
        E3(F, e + o + "c.x = sinh(1.0) + trunc(1.5) + roundEven(0.5) + determinant(mat2(1)) + inverse(mat3(2))[0][0] + float(isnan(1.0)) + intBitsToFloat(1) + float(packHalf2x16(vec2(1))) + dFdx(1.0) + modf(1.5, c.y); }", true),
        E3(F, e + o + "c.xy = unpackSnorm2x16(1u) + unpackUnorm2x16(2u) + outerProduct(vec2(1), vec2(2))[0] + mix(vec2(0), vec2(1), bvec2(true, false)); }", true),
        E3(F, e + o + "int i; c.x = frexp(1.0, i); }", false), E3(F, n + o + "highp int i; c.x = frexp(1.0, i) + ldexp(1.0, 2) + float(bitCount(3) + findMSB(3) + bitfieldExtract(7, 0, 2)) + unpackUnorm4x8(1u).x; }", true),
        E3(F, e + o + "c.x = fma(1.0, 1.0, 1.0); }", false), E3(F, n + o + "c.x = fma(1.0, 1.0, 1.0); }", false), E3(F, e + o + "c.x = noise1(1.0); }", false), E3(F, e + o + "c.x = ftransform().x; }", false),
        E3(F, n + o + "c.x = float(mix(1, 2, true) + mix(ivec2(1), ivec2(2), bvec2(true)).x) + float(mix(1u, 2u, false)) + float(mix(true, false, true)); }", true), E3(F, e + o + "c.x = float(mix(1, 2, true)); }", false),
        E3(F, n + p + "in vec4 v; out vec4 c; void main() { c = interpolateAtCentroid(v); }", false), E3(F, n + o + "highp uint m, l; umulExtended(3u, 4u, m, l); c.x = float(uaddCarry(1u, 2u, m)); }", true),
        // Built-in variables and constants
        E3(V, e + ov + "gl_PointSize = float(gl_VertexID + gl_InstanceID) + gl_DepthRange.far; int i = gl_MaxVertexAttribs + gl_MaxVertexUniformVectors + gl_MaxVertexOutputVectors + gl_MaxDrawBuffers + gl_MinProgramTexelOffset; }", true),
        E3(V, e + ov + "int i = gl_MaxVaryingVectors; }", false), E3(V, e + ov + "int i = gl_MaxImageUnits; }", false), E3(V, n + ov + "int i = gl_MaxImageUnits + gl_MaxComputeWorkGroupCount.x + gl_MaxCombinedAtomicCounters + gl_MaxVertexImageUniforms; }", true),
        E3(V, e + ov + "gl_ClipDistance[0] = 1.0; }", false), E3(V, e + ov + "gl_Position = gl_Vertex; }", false), E3(F, e + o + "c.xy = gl_PointCoord; if (gl_FrontFacing) discard; }", true), E3(F, e + o + "c.x = float(gl_PrimitiveID); }", false), E3(F, e + o + "c.x = float(gl_SampleID); }", false),
        // Images, storage blocks, counters, compute
        E3(F, n + "layout(rgba8, binding = 0) writeonly uniform highp image2D i; " + o + "imageStore(i, ivec2(0), vec4(1)); c.xy = vec2(imageSize(i)); }", true), E3(F, n + "layout(rgba8, binding = 0) uniform highp image2D i; " + o + "}", false),
        E3(F, n + "layout(r32f) uniform highp image2D i; " + o + "c = imageLoad(i, ivec2(0)); }", true), E3(F, n + "writeonly uniform highp image2D i; " + o + "}", false), E3(F, n + "layout(rg8) readonly uniform highp image2D i; " + o + "}", false),
        E3(F, n + "layout(rgba8) readonly uniform image2D i; " + o + "}", false), E3(F, n + "layout(r32ui) uniform highp uimage2D i; " + o + "imageAtomicAdd(i, ivec2(0), 1u); }", false), E3(F, e + "layout(r32f) uniform highp image2D i; " + o + "}", false),
        E3(F, n + "layout(std430, binding = 1) buffer B { highp vec4 a; highp float b[]; } s; " + o + "s.b[1] = float(s.b.length()); atomicAdd(s.a.x, 1.0); }", false), E3(F, n + "layout(std430, binding = 1) buffer B { highp int a; highp float b[]; } s; " + o + "s.b[1] = float(s.b.length()); atomicAdd(s.a, 1); }", true),
        E3(F, n + "layout(binding = 0, offset = 4) uniform highp atomic_uint a; " + o + "c.x = float(atomicCounterIncrement(a) + atomicCounter(a)); memoryBarrierBuffer(); }", true), E3(F, n + "layout(binding = 0) uniform mediump atomic_uint a; " + o + "}", false),
        E3(C, n + "layout(local_size_x = 4) in; shared int s; void main() { atomicAdd(s, 1); barrier(); memoryBarrierShared(); groupMemoryBarrier(); uvec3 g = gl_WorkGroupSize + gl_GlobalInvocationID + gl_NumWorkGroups; }", true),
        E3(C, e + "layout(local_size_x = 4) in; void main() {}", false), E3(C, n + "void main() {}", true), E3(C, n + "layout(local_size_x = 4) in; in vec4 a; void main() {}", false),
#undef E3
    };
    for (const auto& c : t) {
        Shader sh;
        CHECK(compile(c.st, c.src.data(), c.src.size(), es3_options(c.es), sh) == c.ok, "line %d should %s: %s\n%s", c.line, c.ok ? "compile" : "fail", L(sh.log), c.src.substr(0, 600).c_str());
        Shader core; // the same under a core context
        Options oc = es3_options(c.es);
        oc.compat = false;
        CHECK(compile(c.st, c.src.data(), c.src.size(), oc, core) == c.ok, "line %d differs without the compatibility profile: %s", c.line, L(core.log));
    }
    const std::string vu = "uniform mediump float u; out vec4 v; " + ov + "v = vec4(u); }", fu = p + "in vec4 v; out vec4 c; void main() { c = v * u; } ";
    const struct { std::string vs, fs; bool ok; int line; } l[] = {
        {e + vu, e + "uniform mediump float u; " + fu, true, __LINE__}, {e + vu, e + "uniform highp float u; " + fu, false, __LINE__}, {e + vu, n + "uniform mediump float u; " + fu, false, __LINE__},
        {"#version 330\n" + vu, e + "uniform mediump float u; " + fu, false, __LINE__}, {vu.substr(0, 0) + "attribute vec4 a; void main() { gl_Position = a; }", e + o + "}", false, __LINE__},
        {e + "struct S { mediump float a; }; uniform S u; out vec4 v; " + ov + "v = vec4(u.a); }", e + "struct S { highp float a; }; uniform S u; " + p + "in vec4 v; out vec4 c; void main() { c = v * u.a; }", false, __LINE__},
        {e + "out highp vec4 v; " + ov + "v = vec4(0); }", e + "in lowp vec4 v; out lowp vec4 c; void main() { c = v; }", true, __LINE__}, {e + "centroid out highp vec4 v; " + ov + "v = vec4(0); }", e + "in lowp vec4 v; out lowp vec4 c; void main() { c = v; }", true, __LINE__},
        {e + "flat out highp vec4 v; " + ov + "v = vec4(0); }", e + "in lowp vec4 v; out lowp vec4 c; void main() { c = v; }", false, __LINE__}, {e + "invariant out highp vec4 v; " + ov + "v = vec4(0); }", e + "in lowp vec4 v; out lowp vec4 c; void main() { c = v; }", true, __LINE__},
        {e + "layout(location = 1) in vec4 a; layout(location = 1) in vec4 b; void main() { gl_Position = a + b; }", e + o + "}", false, __LINE__}, {e + "layout(location = 1) in vec4 a; layout(location = 2) in vec4 b; void main() { gl_Position = a + b; }", e + o + "}", true, __LINE__},
        {e + ov + "}", e + p + "in vec4 v; out vec4 c; void main() { c = v; }", false, __LINE__}, {e + "layout(std140) uniform B { mediump vec4 a; }; " + ov + "gl_Position = a; }", e + "layout(std140) uniform B { highp vec4 a; }; " + o + "c = a; }", true, __LINE__},
    };
    for (const auto& c : l) {
        Shader vs, fs;
        Program pr;
        const bool cv = compile(V, c.vs.data(), c.vs.size(), es3_options(310), vs), cf = compile(F, c.fs.data(), c.fs.size(), es3_options(310), fs);
        CHECK(cv && cf, "line %d: %s%s", c.line, L(vs.log), L(fs.log));
        if (cv && cf) CHECK(link(vs, fs, nullptr, 0, pr) == c.ok, "line %d should %s: %s", c.line, c.ok ? "link" : "fail", L(pr.log));
    }
    // GL_ARB_ES3_1_compatibility in desktop shaders, the same in GLSL ES 3.10
    const std::string x = "#extension GL_ARB_ES3_1_compatibility : require\n", im = "#extension GL_ARB_shader_image_load_store : require\n", d3 = "#version 330\n", d45 = "#version 450\n";
    const std::string he = "out highp vec4 c; void main() { c = gl_HelperInvocation ? vec4(1) : vec4(0); }";
    const std::string mi = "out vec4 c; void main() { ivec2 i = mix(ivec2(1), ivec2(2), bvec2(true, false)); uint u = mix(1u, 2u, i.x == 2); bool b = mix(true, false, i.y == 1); c = vec4(i, u, b); }";
    const std::string xf = "layout(r32f) uniform highp image2D i; out vec4 c; void main() { c = vec4(imageAtomicExchange(i, ivec2(0), 1.0)); }";
    const struct { std::string src; uint32_t es; bool ok; int line; } s[] = {
        {d3 + x + he, 310, true, __LINE__}, {d3 + he, 310, false, __LINE__}, {d45 + he, 310, true, __LINE__}, {d3 + x + he, 300, false, __LINE__}, {d45 + he, 300, false, __LINE__},
        {n + he, 310, true, __LINE__}, {e + he, 310, false, __LINE__}, {d3 + x + mi, 310, true, __LINE__}, {d3 + mi, 310, false, __LINE__}, {d45 + mi, 310, true, __LINE__}, {d45 + mi, 300, true, __LINE__},
        {d3 + x + im + xf, 310, true, __LINE__}, {d3 + im + xf, 310, false, __LINE__}, {d45 + xf, 310, true, __LINE__}, {n + xf, 310, false, __LINE__},
        {d3 + x + im + "layout(r32f) uniform image2D i; out vec4 c; void main() { c = vec4(imageAtomicAdd(i, ivec2(0), 1.0)); }", 310, false, __LINE__},
        {d3 + x + im + "layout(r32f) uniform image2D i; out vec4 c; void main() { c = vec4(imageAtomicCompSwap(i, ivec2(0), 1.0, 2.0)); }", 310, false, __LINE__},
        {d3 + x + im + "layout(r16f) uniform image2D i; out vec4 c; void main() { c = vec4(imageAtomicExchange(i, ivec2(0), 1.0)); }", 310, false, __LINE__},
        {d3 + x + "#if GL_ARB_ES3_1_compatibility != 1\n#error\n#endif\nout vec4 c; void main() { int a[gl_MaxSamples]; c = vec4(a.length()); gl_HelperInvocation; }", 310, true, __LINE__},
        {d3 + x + "out vec4 c; void main() { gl_HelperInvocation = true; }", 310, false, __LINE__},
    };
    for (const auto& c : s) {
        Shader fs;
        Options op = es3_options(c.es);
        op.max_version = 460;
        CHECK(compile(F, c.src.data(), c.src.size(), op, fs) == c.ok, "line %d should %s: %s", c.line, c.ok ? "compile" : "fail", L(fs.log));
    }
    // Units of different versions
    Shader u;
    const std::string a = e + "void f() {}", b = n + "void f(); " + ov + "f(); }", b3 = e + "void f(); " + ov + "f(); }";
    const char *s2[] = {a.data(), b.data()}, *s3[] = {a.data(), b3.data()};
    const size_t n2[] = {a.size(), b.size()}, n3[] = {a.size(), b3.size()};
    CHECK(!compile_units(V, s2, n2, 2, es3_options(310), u), "units of two ES versions");
    CHECK(compile_units(V, s3, n3, 2, es3_options(310), u), "%s", L(u.log));
}
