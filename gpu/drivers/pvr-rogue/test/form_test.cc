// Host test of the USC model's operand forms: integer and move groups of the encoders with sources over the whole
// register range (index bits 8-10, bank bit 2: shared and vertex input registers up to 2047) run on the model
// against the host's results
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/test/rogue_model.h"
#include "drivers/pvr-rogue/usc.h"

#include <cstdio>
#include <cstdlib>
#include <random>

namespace usr {
void* realloc(void* p, size_t n) { return std::realloc(p, n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace {

namespace U = pvr::rogue::usc;

std::mt19937 g_rng(20261224u);
uint32_t rnd(uint32_t n) { return n ? static_cast<uint32_t>(g_rng() % n) : 0u; }

// A source register: temp below 256, vertex input or shared up to 2047, coefficient below 256
U::Reg any_src(bool low) {
    switch (rnd(low ? 2 : 4)) {
    case 0: return U::temp(static_cast<uint16_t>(rnd(256)));
    case 1: return U::vertex_in(static_cast<uint16_t>(rnd(4) ? rnd(2048) : rnd(256)));
    case 2: return U::coeff(static_cast<uint16_t>(rnd(256)));
    default: return U::shared(static_cast<uint16_t>(rnd(4) ? rnd(2048) : rnd(512)));
    }
}

uint32_t value(const rogue_model::Quad& q, U::Reg r, uint32_t lane) {
    switch (r.bank) {
    case 1: return q.temp[r.num][lane];
    case 2: return q.vtxin[r.num][lane];
    case 3: return q.coeff[r.num];
    default: return q.shared[r.num];
    }
}

enum class Form { kMbyp, kImadd32, kLogical, kShift, kMinMax, kBcsel, kCount };
const char* const kNames[] = {"mbyp", "imadd32", "logical", "shift", "minmax", "bcsel"};

int g_runs = 0, g_fail = 0, g_refused = 0, g_high = 0;

void check(Form f) {
    rogue_model::Quad q{};
    for (auto& t : q.temp)
        for (auto& v : t) v = static_cast<uint32_t>(g_rng());
    for (auto& t : q.vtxin)
        for (auto& v : t) v = static_cast<uint32_t>(g_rng());
    for (auto& v : q.coeff) v = static_cast<uint32_t>(g_rng());
    for (auto& v : q.shared) v = static_cast<uint32_t>(g_rng());
    const U::Reg d = U::temp(static_cast<uint16_t>(rnd(256)));
    // the second source reaches neither coefficients nor shared registers (Mesa pco_internal.h ref_src_map_valid)
    const U::Reg a = any_src(false), b = any_src(true), c = any_src(false);
    uint8_t code[64]{};
    uint32_t n = 0;
    const uint32_t lop = rnd(6), sop = rnd(4);
    static constexpr U::LogicOp kLop[6] = {U::LogicOp::kOr, U::LogicOp::kAnd, U::LogicOp::kXor,
                                           U::LogicOp::kNor, U::LogicOp::kNand, U::LogicOp::kXnor};
    static constexpr U::ShiftOp kSop[4] = {U::ShiftOp::kLsl, U::ShiftOp::kShr, U::ShiftOp::kRol, U::ShiftOp::kAsr};
    const bool max = rnd(2);
    switch (f) {
    case Form::kMbyp: n = U::enc_mbyp(code, d, a); break;
    case Form::kImadd32: n = U::enc_imadd32(code, d, a, b, c); break;
    case Form::kLogical: n = U::enc_logical(code, d, a, b, kLop[lop]); break;
    case Form::kShift: n = U::enc_shift(code, d, a, b, kSop[sop]); break;
    case Form::kMinMax: n = U::enc_minmax(code, d, a, b, max, U::TstType::kU32); break;
    case Form::kBcsel: n = U::enc_bcsel(code, d, a, b, c); break;
    default: break;
    }
    if (!n) return void(++g_refused);
    n += U::enc_ctrl_nop(code + n, true);
    g_high += a.num >= 256 || b.num >= 256 || c.num >= 256 || a.bank == 4 || c.bank == 4;
    // expected values before the group runs, the destination may be a source
    uint32_t want[4];
    for (uint32_t l = 0; l < 4; ++l) {
        const uint32_t x = value(q, a, l), y = value(q, b, l), z = value(q, c, l);
        switch (f) {
        case Form::kMbyp: want[l] = x; break;
        case Form::kImadd32: want[l] = x * y + z; break;
        case Form::kLogical: {
            const uint32_t r[6] = {x | y, x & y, x ^ y, ~(x | y), ~(x & y), ~(x ^ y)};
            want[l] = r[lop];
            break;
        }
        case Form::kShift: {
            const uint32_t s = y & 31u;
            const uint32_t r[4] = {x << s, x >> s, s ? (x << s | x >> (32u - s)) : x,
                                   static_cast<uint32_t>(static_cast<int32_t>(x) >> s)};
            want[l] = r[sop];
            break;
        }
        case Form::kMinMax: want[l] = max ? (x > y ? x : y) : (x < y ? x : y); break;
        case Form::kBcsel: want[l] = x ? y : z; break;
        default: break;
        }
    }
    rogue_model::Memory mem{};
    rogue_model::Usc usc(q, mem);
    ++g_runs;
    if (!usc.run(code, n)) {
        std::printf("FAIL %s r%u <- %u:%u %u:%u %u:%u: model: %s\n", kNames[int(f)], d.num, a.bank, a.num, b.bank, b.num,
                    c.bank, c.num, usc.error.c_str());
        return void(++g_fail);
    }
    for (uint32_t l = 0; l < 4; ++l)
        if (q.temp[d.num][l] != want[l]) {
            std::printf("FAIL %s r%u <- %u:%u %u:%u %u:%u lane %u: %08x want %08x\n", kNames[int(f)], d.num, a.bank, a.num,
                        b.bank, b.num, c.bank, c.num, l, q.temp[d.num][l], want[l]);
            return void(++g_fail);
        }
}

} // namespace

int main(int argc, char** argv) {
    const int n = argc > 1 ? std::atoi(argv[1]) : 3000;
    for (int i = 0; i < n; ++i) check(static_cast<Form>(i % static_cast<int>(Form::kCount)));
    std::printf("rogue form test: %d groups on the model (%d with high or shared operands), %d refused forms, %d failed\n",
                g_runs, g_high, g_refused, g_fail);
    return g_fail ? 1 : 0;
}
