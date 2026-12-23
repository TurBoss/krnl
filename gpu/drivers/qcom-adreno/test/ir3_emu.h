// Host emulator of ir3 compute, vertex and fragment waves for the code generator tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Runs decoded instructions on waves of 64 fibers with per-fiber program counters. Besides results it
// checks the rules the hardware does not enforce: delays and (ss)/(sy) as Mesa's ir3_legalize.c
// models them, (jp) on every point where parked fibers rejoin, the branch stack depth, the register
// footprint and the bounds of every const, register and memory access. Graphics waves get their
// hardware inputs from callbacks: the register file at start, the varyings bary.f interpolates as
// a + i b + j c (flat.b: a) and a texture model; fragment waves run in quads of four fibers (x + 2 y).

#pragma once

#include "drivers/qcom-adreno/ir3_isa.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ir3emu {

using fb::adreno::ir3::Gen;
using fb::adreno::ir3::Instr;
using fb::adreno::ir3::Op;
using fb::adreno::ir3::Type;

constexpr uint32_t kScalars = 256; // r0.x .. r63.w of a fiber

enum class Stage : uint8_t { kCompute, kVertex, kFragment };

// A cat5 instruction of one fiber for the texture model
struct TexCall {
    Op op = Op::kSam;
    Type type = Type::kF32;
    uint8_t wrmask = 0, samp = 0, tex = 0;
    bool is3d = false, a = false, o = false, p = false;
    bool quad = false; // fragment quad with implicit derivatives
    uint32_t lane = 0; // in the quad
};
// Scalar i of cat5 source k (0: first, 1: second) of quad lane q (the fiber itself outside of quads)
using TexRead = std::function<uint32_t(uint32_t k, uint32_t i, uint32_t q)>;
using TexFn = std::function<bool(const TexCall& c, const TexRead& rd, uint32_t out[4], std::string& err)>;

struct Buffer {
    uint64_t iova = 0;
    std::vector<uint8_t>* data = nullptr;
};

struct Group {
    const std::vector<uint32_t>* consts = nullptr; // c0 onwards, constlen * 4 scalars
    uint32_t constlen = 0;                         // vec4
    uint32_t full_regs = 0;                        // vec4 per fiber
    uint32_t branchstack = 0;
    uint32_t local[3] = {1, 1, 1}, id[3] = {0, 0, 0};
    uint32_t local_id_reg = 0xfc, wg_id_reg = 0xfc; // scalar numbers, 0xfc: not written
    std::vector<Buffer> buffers;
    std::vector<uint8_t>* shared = nullptr;
    uint64_t seed = 1; // register garbage, fiber placement and SFU errors
    // Graphics: count invocations in order (fragment shaders: whole quads)
    Stage stage = Stage::kCompute;
    uint32_t count = 0;
    std::function<void(uint32_t inv, uint32_t* regs)> init;                  // kScalars at start
    std::function<void(uint32_t inv, uint32_t loc, uint32_t abc[3])> varying; // of a component location
    TexFn tex;
    std::vector<uint32_t>* out_regs = nullptr; // count * kScalars: the registers at end
    std::vector<uint8_t>* killed = nullptr;    // count
    std::vector<uint32_t> end_regs;            // scalars read after end: no (ss)/(sy) may be pending
};

struct Stats {
    uint64_t instrs = 0, waves = 0, fibers = 0;
    uint32_t max_parked = 0; // distinct parked program counters
    uint64_t divergent = 0;  // instructions run with a partial mask
};

class Emu {
public:
    // Decodes up to and including end; padding after it must be canonical nops
    bool load(const uint32_t* words, size_t n, Gen gen, std::string& err);
    bool run(const Group& g, Stats& st, std::string& err);
    const std::vector<Instr>& code() const { return code_; }

private:
    Gen gen_ = Gen::kA7xx;
    std::vector<Instr> code_;
};

} // namespace ir3emu
