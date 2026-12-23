// Host test: JIT Op::kVoteAny over all lane groups of a run, inactive lanes, votes in flow and loops
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/interp.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace gpu::shader;
namespace ip = gpu::shader::interp;

static int fails, checks;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s: ", __FILE__, __LINE__, #c);                                                         \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
            ++fails;                                                                                                   \
        }                                                                                                              \
    } while (0)

// out.x = any(in.x > a), out.y = 1 / in.y after the vote, in an if on in.z > 0 when `flow`
static Module vote_prog(float a, bool flow, bool rcp) {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t o = m.output(Sem::kGeneric, 0), i = m.input(Sem::kGeneric, 0), t = m.temp(), v = m.temp();
    m.emit(Op::kMov, rdst(v), msrc(m.imm_f(0, 0, 0, 0)));
    if (flow) {
        m.emit(Op::kSlt, rdst(t, 1), msrc(m.imm_f(0, 0, 0, 0)), swizzled(isrc(i), swz_rep(2)));
        m.emit(Op::kIf, {}, rsrc(t, 0));
    }
    m.emit(Op::kSgt, rdst(t, 1), isrc(i), msrc(m.imm_f(a, 0, 0, 0)));
    m.emit(Op::kVoteAny, rdst(t, 2), swizzled(rsrc(t), swz_rep(0)));
    m.emit(Op::kSel, rdst(v, 1), swizzled(rsrc(t), swz_rep(1)), msrc(m.imm_f(1, 0, 0, 0)), msrc(m.imm_f(0, 0, 0, 0)));
    if (rcp) m.emit(Op::kRcp, rdst(v, 2), swizzled(isrc(i), swz_rep(1)));
    if (flow) m.emit(Op::kEndIf);
    m.emit(Op::kMov, odst(o), rsrc(v));
    return m;
}

// Each lane counts up to in.x; the vote stops all with the first one past 3; a reciprocal in the loop
static Module loop_prog() {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t o = m.output(Sem::kGeneric, 0), i = m.input(Sem::kGeneric, 0), n = m.temp(), t = m.temp(), s = m.temp();
    m.emit(Op::kMov, rdst(n), isrc(i));
    m.emit(Op::kMov, rdst(s), msrc(m.imm_f(0, 0, 0, 0)));
    m.emit(Op::kLoop);
    m.emit(Op::kAdd, rdst(n, 1), rsrc(n), msrc(m.imm_f(1, 0, 0, 0)));
    m.emit(Op::kAdd, rdst(s, 1), rsrc(s), msrc(m.imm_f(1, 0, 0, 0)));
    m.emit(Op::kRcp, rdst(s, 2), swizzled(rsrc(s), swz_rep(0)));
    m.emit(Op::kSgt, rdst(t, 1), rsrc(n), msrc(m.imm_f(3, 0, 0, 0)));
    m.emit(Op::kVoteAny, rdst(t, 2), swizzled(rsrc(t), swz_rep(0)));
    m.emit(Op::kIf, {}, swizzled(rsrc(t), swz_rep(1)));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kEndLoop);
    m.emit(Op::kMov, odst(o), rsrc(s));
    return m;
}

struct Run {
    ip::Program* p = nullptr;
    ip::Machine mc;
    float out[ip::kRunLanes][4] = {};
    bool go(const Module& m, const float (*in)[4], uint32_t lanes) {
        p = ip::create(m);
        if (!p || !mc.bind(p)) return false;
        for (uint32_t l = 0; l < ip::kRunLanes; ++l)
            for (uint32_t c = 0; c < 4; ++c) std::memcpy(&mc.in(0, 0, l / 4)->v[c][l % 4], &in[l][c], 4);
        mc.run(lanes, false);
        for (uint32_t l = 0; l < ip::kRunLanes; ++l)
            for (uint32_t c = 0; c < 4; ++c) std::memcpy(&out[l][c], &mc.out(0, l / 4)->v[c][l % 4], 4);
        return true;
    }
};

int main() {
    float in[ip::kRunLanes][4];
    for (uint32_t l = 0; l < ip::kRunLanes; ++l) in[l][0] = float(l), in[l][1] = float(l + 1), in[l][2] = l & 1 ? 1.f : -1.f, in[l][3] = 0;
    for (const bool rcp : {false, true})
        for (const bool flow : {false, true})
            for (const uint32_t lanes : {0xffffu, 0x0fffu, 0x2000u, 0x00f0u, 0x8001u}) {
                Run r;
                CHECK(r.go(vote_prog(12.5f, flow, rcp), in, lanes), "rcp %d flow %d: no program", rcp, flow);
                // Lanes 13..15 pass; only active lanes, in flow those of odd index, take part
                bool any = false;
                for (uint32_t l = 13; l < ip::kRunLanes; ++l) any |= (lanes >> l & 1) && (!flow || (l & 1));
                for (uint32_t l = 0; l < ip::kRunLanes; ++l) {
                    if (!(lanes >> l & 1) || (flow && !(l & 1))) continue;
                    CHECK(r.out[l][0] == (any ? 1.f : 0.f), "rcp %d flow %d lanes %x lane %u: vote %g", rcp, flow, lanes, l, r.out[l][0]);
                    if (rcp) CHECK(std::fabs(r.out[l][1] * float(l + 1) - 1.f) < 1e-6f, "lanes %x lane %u: rcp %g", lanes, l, r.out[l][1]);
                }
            }
    for (const uint32_t lanes : {0xffffu, 0x00ffu, 0x0f00u, 0x0001u}) {
        Run r;
        for (uint32_t l = 0; l < ip::kRunLanes; ++l) in[l][0] = float(l % 5) * -1.f;
        CHECK(r.go(loop_prog(), in, lanes), "loop: no program");
        // The lane starting highest passes 3 first: every lane stops after its count
        float hi = -1e9f;
        for (uint32_t l = 0; l < ip::kRunLanes; ++l)
            if (lanes >> l & 1 && in[l][0] > hi) hi = in[l][0];
        const float steps = 4.f - hi;
        for (uint32_t l = 0; l < ip::kRunLanes; ++l)
            if (lanes >> l & 1) CHECK(r.out[l][0] == steps, "loop lanes %x lane %u: %g iterations, want %g", lanes, l, r.out[l][0], steps);
    }
    printf("VOTE JIT TEST %s (%d checks, %d failed)\n", fails ? "FAILED" : "PASS", checks, fails);
    return fails ? 1 : 0;
}
