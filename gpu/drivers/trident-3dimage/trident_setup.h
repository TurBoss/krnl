// Trident 3DImage 9750 / 9850: edge setup blocks of a triangle
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Two encoders: the vendor HAL's (port of mesa-remeber trident_setup.c, vertices rounded to whole pixels, checked bit exact
// against tools/trident-setup-vectors.h) and the GL one, whose edges and attributes follow GL's pixel centres under the
// edge walk model of docs/TRIDENT.md: X(k) = x0 + D * floor((E + k * S - S / 2) / 2048), S = 2048 I + B.

#pragma once

#include <stdint.h>

namespace fb::trident {

// Window position, depth in [0, 1], 1/w, 0xAARRGGBB, texture coordinates, specular RGB with the fog factor in alpha
struct SetupVertex {
    float x, y, z, rhw;
    uint32_t argb;
    float u, v;
    uint32_t spec;
};

struct SetupState {
    bool z = false;
    bool color = false;     // untextured or texture modulate
    bool color_rgb = false; // colour without the alpha word
    bool flat = false;      // colour of provoking, no gradients
    uint32_t provoking = 0;
    bool tex = false, perspective = false;
    bool clamp = false; // no rebasing of the texture coordinates
    uint32_t log2w = 0, log2h = 0, levels = 1;
    uint32_t lod_shift = 0; // enlarged texture: levels finer than sent
    bool fog = false;       // fog factor in a colour: split for perspective
    bool spec_add = false;  // the secondary colour added to the colour, split where GL's sum clamps
    uint32_t level = 0;     // GL encoder: the level the W word selects
    float tex_drift = 1.0f; // GL encoder: texels the coordinates may drift by from the rounding of their steps
};

// Words of the largest triangle: two blocks with all attributes and the close word
constexpr uint32_t kSetupMaxWords = 1 + 3 + 3 + 3 + 2 + 5 + 3 + 4 + 1;
// Textured triangles larger than this are split, as the vendor does: 8.8 texel gradients stay within a quarter texel
constexpr float kSetupMaxTexExtent = 64.0f;
// GL encoder: a step or start does not fit its field, pieces of fewer rows or columns
constexpr uint32_t kSetupRows = ~0u, kSetupCols = ~0u - 1;

// Words of one triangle, 0 when no pixel is drawn, kSetupRows / kSetupCols when a gradient does not fit its field, GL's
// level in the LOD word; hal: the HAL's words, wrapped gradients and its LOD formula
uint32_t setup_vendor(const SetupState& st, const SetupVertex v[3], uint32_t* out, bool hal = false);
// Edges of v; attributes from the planes through the vertices `planes` (v if null), colour channels of the bits in sat
// at 255; tex_err: texels the texture coordinates drift by across the triangle from the rounding of their steps
uint32_t setup_gl(const SetupState& st, const SetupVertex v[3], uint32_t* out, double* tex_err = nullptr, const SetupVertex* planes = nullptr, uint32_t sat = 0);
// The colour of a vertex with the secondary colour added, the channels of sat (bit 0 blue) at 255
uint32_t setup_color(const SetupState& st, const SetupVertex& v, uint32_t sat);

// Vertex setup of the vendor's small triangles: the mode word and three vertex records (whole pixel positions); 0 when
// the vendor takes the edge setup (vertices more than 32 pixels apart, Z or texture word spreads beyond 0x4000), or
// unless hal (the vendor's decision only) when the engine's level is not GL's or W would reach 0 on the walk
constexpr uint32_t kVtxMaxWords = 1 + 3 * 5;
uint32_t setup_vtx(const SetupState& st, const SetupVertex v[3], uint32_t* out, bool hal = false);

// Vertices at the whole pixels of the vendor's setup with GL's attributes there: planes at the pixel centre (the
// vendor samples at the corner)
void setup_snap(const SetupState& st, SetupVertex v[3], const SetupVertex planes[3], bool spec);

// Pieces of a triangle the setup takes, flat colours kept: emit per piece, planes == v for a piece with its own vertex
// attributes; it returns kSetupRows / kSetupCols for pieces of fewer rows or columns, else 0. False: a piece too small
// to cut was dropped. planes: those of the whole triangle v is a part of (clipped)
using SetupEmit = uint32_t (*)(void* ctx, const SetupVertex* v, const SetupVertex* planes, uint32_t sat);
bool setup_pieces(const SetupState& st, const SetupVertex v[3], bool gl, SetupEmit emit, void* ctx, const SetupVertex* planes = nullptr);

// Number of attribute words of a first block for the state
uint32_t setup_attr_words(const SetupState& st);

} // namespace fb::trident
