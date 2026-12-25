// amd-r300: vertex shaders on the card: PVS programs, the vertex fetcher on the draw's buffers, clipper and viewport
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/amd-r300/r300_fs.h"
#include "drivers/amd-r300/r300_pipe.h"

namespace fb::r300::tcl {

struct Vs; // a vertex shader compiled for the PVS

// nullptr without memory; a shader the PVS cannot run gives Vs with its reason in why(); wpos: with a copy of the
// position for gl_FragCoord; depth_clamp: the position's z 0, the position in texcoord kDepthTex
// psize: the point size also in texcoord kPsizeTex; grid: the point size rounded (GL 2.1 3.4.1 without sprites);
// linear: outputs feeding noperspective inputs, written times the position's w (the program divides by 1 / w)
Vs* create(const gpu::shader::Module& vs, bool r500, bool wpos, bool depth_clamp, bool psize, bool grid, const gpu::Vec<uint32_t>& linear);
constexpr uint8_t kDepthTex = 0xfb, kPsizeTex = 0xfa;
void destroy(Vs* v);
const char* why(const Vs* v); // nullptr: the PVS runs it

// Whether the card runs the draw's vertex stage, else the reason
bool wants_wpos(const fs::Program& f); // whether the fragment program reads gl_FragCoord
bool usable(const R300Dev* d, const pipe::State& st, const pipe::Draw& dr, const Vs* v, const fs::Program& f, const char*& why);
// The draw with the registers of plan() for targets, textures and the fragment program; false before anything was
// sent: out of memory, or vertices past the end of a buffer
bool draw(R300Dev* d, const pipe::State& st, const pipe::Draw& dr, const Vs& v, const fs::Program& f, const Regs& base);

} // namespace fb::r300::tcl
