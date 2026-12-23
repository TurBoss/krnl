// Value webs and their kinds (float, integer, boolean) for backends whose registers hold floats only
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include "core/vec.h"

// The IR reuses temps for values of different types. A forward pass over the structured control flow numbers the
// values (SSA with phis at joins and loop heads); the phis that reach a use join their values into webs. Each
// web gets a kind (float, integer kept as float, boolean as 1.0 / 0.0) from the operations that make and read it,
// immediates and constants are converted to the kind of their use. Webs read or written together by one
// operand share a virtual register at their IR components.
namespace gpu::shader::webs {

enum Kd : uint8_t { kUnk, kF, kI, kB };

constexpr uint32_t kNone = 0xffffffffu;
constexpr uint32_t kUses = 16; // per IR instruction: 3 sources x (4 positions + relative index), relative dst

// Positions of source k an IR operation reads
uint8_t ir_reads(const Inst& in, uint32_t k);
// Arithmetic shift right by 31 of every component: the IR boolean "negative"
bool sign_test(const Module& m, const Inst& in);

struct Uf {
    Vec<uint32_t> p;
    uint32_t find(uint32_t x) {
        while (p[x] != x) x = p[x] = p[p[x]];
        return x;
    }
    void unite(uint32_t a, uint32_t b) {
        a = find(a), b = find(b);
        if (a != b) p[b] = a;
    }
};

struct Front {
    const Module& m;
    const char* why = nullptr;
    uint32_t nt = 0, nids = 0;
    Vec<uint8_t> pinned, is_phi, used;
    Vec<uint32_t> reads; // per value: its uses, phis that reach one included
    Vec<uint32_t> def, use, edges, in_var, cur, pool;
    Uf web, kuf, grp;
    Vec<uint8_t> kind;
    Vec<uint32_t> vreg_of_root;
    uint32_t vregs = 0;

    explicit Front(const Module& mod) : m(mod) {}

    // number(), kinds() and groups(); the reason is in why on failure
    bool run();
    bool number();
    bool kinds();
    void groups();

    uint32_t vreg(uint32_t value) { return vreg_of_root[grp.find(value)]; }
    Kd kd(uint32_t value) { return static_cast<Kd>(kind[kuf.find(value)]); }
    // Value read by position p of source k of instruction i, p = 4 the relative index; use[i * kUses + 15] relative dst
    uint32_t& u(uint32_t i, uint32_t k, uint32_t p) { return use[i * kUses + k * 5 + p]; }

private:
    struct Frame {
        Op op;
        uint32_t saved; // pool offset: state at the If, or at the Else the end of the then branch
        bool saved_dead, has_else;
        uint32_t head; // Loop: first phi id
        uint32_t brk, cnt;
        bool brk_has, cnt_has;
    };
    bool fail(const char* w) {
        if (!why) why = w;
        return false;
    }
    uint32_t id(bool phi = false) {
        is_phi.push(phi ? 1 : 0);
        return nids++;
    }
    uint32_t state() {
        const uint32_t o = static_cast<uint32_t>(pool.size());
        pool.resize(o + nt * 4);
        return o;
    }
    void copy(uint32_t to, const uint32_t* from) {
        for (uint32_t c = 0; c < nt * 4; ++c) pool[to + c] = from[c];
    }
    void phi_edge(uint32_t phi, uint32_t op) {
        edges.push(phi);
        edges.push(op);
    }
    void join(uint32_t* a, const uint32_t* b);
    void accumulate(uint32_t acc, bool& has, const uint32_t* s) {
        if (!has) copy(acc, s), has = true;
        else join(&pool[acc], s);
    }
};

} // namespace gpu::shader::webs
