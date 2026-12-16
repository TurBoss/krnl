// GL_ARB_vertex_program / GL_ARB_fragment_program assembly front end producing shader IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"

// compile() parses one "!!ARBvp1.0" or "!!ARBfp1.0" program and lowers it to a validated module.
//
// Every program parameter (PARAM declarations and parameters used inline) occupies one vec4 slot of
// constant buffer binding 0; Program::params describes each slot's source so libGL can fill it.
//
// Vertex attributes are Sem::kGeneric inputs with index = location: vertex.position 0, normal 2,
// color.primary 3, color.secondary 4, fogcoord 5, texcoord[n] 8+n, attrib[n] n (generic attributes
// alias the conventional ones at these locations). Fragment attributes and all results use the
// fixed-function semantics: color kColor 0/1, back color kBackColor 0/1, texcoord[n] kTexCoord n,
// fogcoord kFog, position kPosition / kFragCoord, pointsize kPointSize, depth kDepth, color[n] kColor n.
// Texture image unit n is IR sampler unit n.
namespace gpu::shader::arb {

// GL state bound to a parameter (ARB_vertex_program section 2.14.1.4, ARB_fragment_program 3.11.4.4)
enum class StateKind : uint8_t {
    kMatrix,      // a: kMat*, index: texture unit / program matrix, b: bit 0 inverse, bit 1 transpose, c: row
    kMaterial,    // a: face (0 front, 1 back), b: 0 ambient, 1 diffuse, 2 specular, 3 emission, 4 shininess
    kLight,       // index: light, b: 0 ambient, 1 diffuse, 2 specular, 3 position, 4 attenuation, 5 spot.direction, 6 half
    kLightModelAmbient,
    kLightModelScene, // a: face
    kLightProd,   // index: light, a: face, b: 0 ambient, 1 diffuse, 2 specular
    kTexGen,      // index: unit, a: 0 eye, 1 object, b: coordinate s, t, r, q
    kFogColor,
    kFogParams,   // (density, start, end, 1 / (end - start))
    kClipPlane,   // index: plane
    kPointSize,   // (size, min, max, fade threshold)
    kPointAtten,  // (constant, linear, quadratic, 1)
    kTexEnvColor, // index: unit
    kDepthRange,  // (near, far, far - near, 1)
};
enum : uint8_t { kMatModelView, kMatProjection, kMatMvp, kMatTexture, kMatProgram };

struct State {
    StateKind kind = StateKind::kMatrix;
    uint8_t a = 0, b = 0, c = 0;
    uint16_t index = 0;
    bool operator==(const State& o) const {
        return kind == o.kind && a == o.a && b == o.b && c == o.c && index == o.index;
    }
};

enum class ParamKind : uint8_t { kConst, kEnv, kLocal, kState };

struct Param {
    ParamKind kind = ParamKind::kConst;
    uint32_t index = 0; // program.env / program.local index
    State state;
    float v[4] = {0, 0, 0, 0}; // kConst value
};

// Implementation limits checked while parsing (GL_MAX_PROGRAM_*_ARB)
struct Limits {
    uint32_t instructions = 16384, alu = 16384, tex = 16384, tex_indirections = 16384;
    uint32_t temps = 256, params = 1024, attribs = 16, address = 1;
    uint32_t param_slots = 1041; // constant slots including the state position invariance, clipping and fog add
    uint32_t env = 256, local = 256;
    uint32_t tex_coords = 8, tex_units = 16, lights = 8, clip_planes = 6, draw_buffers = 8;
    uint32_t program_matrices = 8;
    bool rect = true; // ARB_texture_rectangle RECT targets
};

// Usage of a compiled program (GL_PROGRAM_*_ARB queries)
struct Usage {
    uint32_t instructions = 0, alu = 0, tex = 0, tex_indirections = 0;
    uint32_t temps = 0, params = 0, attribs = 0, address = 0;
};

enum class Fog : uint8_t { kNone, kExp, kExp2, kLinear };

struct Program {
    bool ok = false;
    Stage stage = Stage::kVertex;
    Module m;
    Vec<Param> params;            // constant slot i
    Usage use;
    uint32_t err_pos = 0;         // byte offset of the first error
    Vec<char> err;                // NUL-terminated "line L, column C: message"
    uint32_t attr_conv = 0;       // vertex attribute locations read through conventional bindings
    uint32_t attr_generic = 0;    // ... through vertex.attrib[n]
    uint32_t tex_units = 0;       // texture image units sampled
    bool position_invariant = false;
    bool draw_buffers = false;    // OPTION ARB_draw_buffers
    bool origin_upper_left = false, pixel_center_integer = false; // OPTION ARB_fragment_coord_*
    Fog fog = Fog::kNone;
};

// Parses and lowers a program; returns out.ok. The source need not be NUL-terminated.
bool compile(Stage stage, const char* src, size_t len, const Limits& lim, Program& out);

} // namespace gpu::shader::arb
