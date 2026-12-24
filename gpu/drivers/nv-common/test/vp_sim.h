// Host model of the NV40-format vertex processors of Tegra 2/3 and NV4x: executes instruction words of one vertex
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

// Written from grate docs/vertex-shader-isa.md and the vertex processor model of René Rebe's grate VP test
// (mesa-grate src/gallium/drivers/grate/tests/grate_vp_test.cpp): condition codes, predicated writes, BRA/CAL/RET
// with an 8-entry stack. It decodes the raw words by bit position, independent of the encoder in vp/isa.h.
// Arithmetic is IEEE fp32 with the host's libm for the scalar unit (the hardware precision is unverified).
// Unused temps start as NaN, so reads of values the program did not write show.
// The NV4x configuration (Config::nv40) follows nouveau nv40_vertprog.h and RPCS3's RSX decompiler
// (rpcs3/Emu/RSX/Program/VertexProgramDecompiler.cpp:40-95): a scalar result goes to a temp or to the output,
// never both; 17 result registers. What the hardware does with relative constant reads outside of the constant
// memory is unknown, the model rejects them.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace vpsim {

inline float f(uint32_t u) { float v; std::memcpy(&v, &u, 4); return v; }
inline uint32_t u(float v) { uint32_t x; std::memcpy(&x, &v, 4); return x; }

struct Config {
    uint32_t insns = 256, consts = 1024, exports = 16, branch_bits = 8;
    bool nv40 = false;
};
inline constexpr Config kTegra{}, kNv40{512, 468, 17, 9, true};

struct Machine {
    Config cfg;
    std::vector<uint32_t> words;  // 4 per instruction, word 0 = bits 127..96
    std::vector<float> consts;    // 4 per slot
    float attr[16][4] = {};
    float temp[32][4];
    float exports[17][4] = {};
    uint32_t written = 0;         // export registers written
    uint8_t written_comp[17] = {};
    float cc[2][4] = {};          // "equal to 0" at the start
    int a0[4] = {};
    std::vector<uint32_t> stack;
    uint32_t steps = 0, max_steps = 100000;
    std::string err;

    Machine() {
        for (auto& t : temp)
            for (float& v : t) v = NAN;
    }

    static uint32_t bit(uint32_t w, uint32_t lo, uint32_t n) { return (w >> lo) & ((1u << n) - 1); }
    // Field of the 128-bit instruction at bit position pos (as in the ISA document)
    static uint32_t field(const uint32_t* hw, uint32_t pos, uint32_t n) {
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t p = pos + i;
            v |= ((hw[3 - p / 32] >> (p % 32)) & 1) << i;
        }
        return v;
    }
    bool fail(const char* what, uint32_t pc) {
        char b[160];
        std::snprintf(b, sizeof(b), "%s at %u", what, pc);
        err = b;
        return false;
    }

    // 17-bit source fields: A bits 71..55, B 54..38, C 37..21
    bool source(const uint32_t* hw, uint32_t pos, uint32_t pc, float v[4]) {
        const uint32_t lo = pos == 0 ? 55 : pos == 1 ? 38 : 21, sr = field(hw, lo, 17);
        const uint32_t type = sr & 3, reg = (sr >> 2) & 63;
        float in[4] = {};
        if (type == 1) {
            if (reg >= 32) return fail("temporary 32..63 read", pc);
            std::memcpy(in, temp[reg], sizeof(in));
        } else if (type == 3) {
            int idx = int(field(hw, 76, 10));
            if (field(hw, 1, 1)) idx += a0[field(hw, 96, 2)];
            if (cfg.nv40 && (idx < 0 || uint32_t(idx) >= cfg.consts)) return fail("constant outside of the constant memory", pc);
            if (idx > 1023) for (float& x : in) x = 0.0f;
            else {
                if (idx < 0) idx = 1;
                if (uint32_t(idx) * 4 >= consts.size()) return fail("constant slot without value", pc);
                std::memcpy(in, &consts[size_t(idx) * 4], sizeof(in));
            }
        } else {
            int idx = int(field(hw, 72, 4));
            if (field(hw, 123, 1)) idx += a0[field(hw, 96, 2)];
            if (idx < 0 || idx > 15) return fail("attribute index out of range", pc);
            std::memcpy(in, attr[idx], sizeof(in));
        }
        for (uint32_t k = 0; k < 4; ++k) {
            float x = in[(sr >> (14 - 2 * k)) & 3];
            if (field(hw, 117 + pos, 1)) x = std::fabs(x);
            if (sr >> 16 & 1) x = -x;
            v[k] = x;
        }
        return true;
    }

    bool test(const uint32_t* hw, uint32_t k) const {
        const uint32_t code = field(hw, 106, 3);
        const float c = cc[field(hw, 121, 1)][field(hw, 104 - 2 * k, 2)];
        return ((code & 1) && c < 0) || ((code & 2) && c == 0) || ((code & 4) && c > 0);
    }

    // mask in hardware order: bit 3 = x
    void write(const uint32_t* hw, float* dst, uint32_t mask, const float* v, bool sat) const {
        const bool predicated = field(hw, 109, 1);
        for (uint32_t k = 0; k < 4; ++k)
            if ((mask & (8 >> k)) && (!predicated || test(hw, k))) dst[k] = sat ? std::fmin(std::fmax(v[k], 0.0f), 1.0f) : v[k];
    }

    bool run() {
        const uint32_t n = uint32_t(words.size() / 4);
        if (!n) return fail("empty program", 0);
        if (n > cfg.insns) return fail("program longer than the instruction memory", n);
        for (uint32_t pc = 0; pc < n;) {
            const uint32_t* hw = &words[size_t(pc) * 4];
            if (++steps > max_steps) return fail("step limit", pc);
            const uint32_t vop = field(hw, 86, 5), sop = field(hw, 91, 5);
            const bool sat = field(hw, 122, 1);
            float a[4], b[4], c[4], r[4] = {}, s[4] = {};
            if (!source(hw, 0, pc, a) || !source(hw, 1, pc, b) || !source(hw, 2, pc, c)) return false;
            const uint32_t vdst = field(hw, 111, 6), sdst = field(hw, 7, 6);
            const uint32_t vmask = field(hw, 13, 4), smask = field(hw, 17, 4), exp = field(hw, 2, 5);
            if ((vdst >= 32 && vdst != 63) || (sdst >= 32 && sdst != 63)) return fail("destination 32..62", pc);
            if (exp != 31 && exp >= cfg.exports) return fail("export beyond the result registers", pc);
            if (cfg.nv40 && exp != 31 && !field(hw, 126, 1) && sop && sdst != 63) return fail("scalar result to a temp and an output", pc);
            switch (vop) {
            case 0: break;
            case 1: std::memcpy(r, a, sizeof(r)); break;
            case 2: for (int k = 0; k < 4; ++k) r[k] = a[k] * b[k]; break;
            case 3: for (int k = 0; k < 4; ++k) r[k] = a[k] + c[k]; break;
            case 4: for (int k = 0; k < 4; ++k) r[k] = a[k] * b[k] + c[k]; break;
            case 5: r[0] = r[1] = r[2] = r[3] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; break;
            case 6: r[0] = r[1] = r[2] = r[3] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + b[3]; break;
            case 7: r[0] = r[1] = r[2] = r[3] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; break;
            case 9: for (int k = 0; k < 4; ++k) r[k] = std::fmin(a[k], b[k]); break;
            case 10: for (int k = 0; k < 4; ++k) r[k] = std::fmax(a[k], b[k]); break;
            case 11: for (int k = 0; k < 4; ++k) r[k] = a[k] < b[k]; break;
            case 12: for (int k = 0; k < 4; ++k) r[k] = a[k] >= b[k]; break;
            case 13: break;
            case 14: for (int k = 0; k < 4; ++k) r[k] = a[k] - std::floor(a[k]); break;
            case 15: for (int k = 0; k < 4; ++k) r[k] = std::floor(a[k]); break;
            case 16: for (int k = 0; k < 4; ++k) r[k] = a[k] == b[k]; break;
            case 18: for (int k = 0; k < 4; ++k) r[k] = a[k] > b[k]; break;
            case 19: for (int k = 0; k < 4; ++k) r[k] = a[k] <= b[k]; break;
            case 20: for (int k = 0; k < 4; ++k) r[k] = a[k] != b[k]; break;
            case 22: for (int k = 0; k < 4; ++k) r[k] = float((a[k] > 0) - (a[k] < 0)); break;
            default: return fail("unmodelled vector op", pc);
            }
            switch (sop) {
            case 0: case 9: case 11: case 12: break;
            case 1: std::memcpy(s, c, sizeof(s)); break;
            case 2: s[0] = 1.0f / c[0]; break;
            case 4: s[0] = 1.0f / std::sqrt(c[0]); break;
            case 13: s[0] = std::log2(c[0]); break;
            case 14: s[0] = std::exp2(c[0]); break;
            case 15: s[0] = std::sin(c[0]); break;
            case 16: s[0] = std::cos(c[0]); break;
            default: return fail("unmodelled scalar op", pc);
            }
            if (sop >= 2 && sop != 9 && sop != 11 && sop != 12) s[1] = s[2] = s[3] = s[0];
            if (field(hw, 125, 1) != field(hw, 110, 1)) return fail("condition write enable without set", pc);
            // the order of a condition update and a test in one instruction is unknown
            if (field(hw, 110, 1) && (field(hw, 109, 1) || sop == 9 || sop == 11 || sop == 12))
                return fail("condition update and test in one instruction", pc);
            if (field(hw, 110, 1)) {
                const float* res = vop ? r : s;
                const uint32_t m = vop ? vmask : smask;
                for (uint32_t k = 0; k < 4; ++k)
                    if (m & (8 >> k)) cc[field(hw, 121, 1)][k] = res[k];
            }
            if (vop == 13) {
                if (vdst & 1) return fail("ARL with an odd destination", pc);
                for (uint32_t k = 0; k < 4; ++k)
                    if (vmask & (8 >> k)) a0[k] = int(std::floor(a[k]));
            } else if (vop && vdst < 32) {
                write(hw, temp[vdst], vmask, r, sat);
            }
            const bool flow = sop == 9 || sop == 11 || sop == 12;
            if (sop && !flow && sdst < 32) write(hw, temp[sdst], smask, s, sat);
            if (exp != 31) {
                const bool vec = field(hw, 126, 1);
                int e = int(exp);
                if (field(hw, 124, 1)) e += a0[field(hw, 96, 2)];
                if (e < 0 || uint32_t(e) >= cfg.exports) return fail("relative export out of range", pc);
                write(hw, exports[e], vec ? vmask : smask, vec ? r : s, sat);
                written |= 1u << e;
                const uint32_t m = vec ? vmask : smask;
                for (uint32_t k = 0; k < 4; ++k)
                    if (m & (8 >> k)) written_comp[e] |= uint8_t(1u << k);
            }
            const bool end = field(hw, 0, 1);
            if (flow) { // the condition of x decides; the address is in bits 36..29
                if (field(hw, 109, 1)) return fail("branch with the predication bit", pc);
                if (test(hw, 0)) {
                    if (end) return fail("branch on the end instruction", pc);
                    if (sop == 12) {
                        if (stack.empty()) return fail("RET without CAL", pc);
                        pc = stack.back();
                        stack.pop_back();
                        continue;
                    }
                    if (sop == 11) {
                        if (stack.size() >= 8) return fail("stack overflow", pc);
                        stack.push_back(pc + 1);
                    }
                    const uint32_t target = field(hw, 29, cfg.branch_bits);
                    if (target >= n) return fail("branch target outside of the program", pc);
                    pc = target;
                    continue;
                }
            }
            if (end) {
                if (pc != n - 1) return fail("end bit before the last instruction", pc);
                return true;
            }
            ++pc;
        }
        return fail("no end bit", n);
    }
};

// Text of an instruction for failure dumps
inline std::string disasm(const uint32_t* hw, uint32_t branch_bits = 8) {
    static const char* const vn[32] = {"nop", "mov", "mul", "add", "mad", "dp3", "dph", "dp4", "dst", "min", "max",
                                       "slt", "sge", "arl", "frc", "flr", "seq", "sfl", "sgt", "sle", "sne", "str",
                                       "ssg", "arr", "ara", "v25", "v26", "v27", "v28", "v29", "v30", "v31"};
    static const char* const sn[32] = {"nop", "mov", "rcp", "rcc", "rsq", "exp", "log", "lit", "s8", "bra", "s10",
                                       "cal", "ret", "lg2", "ex2", "sin", "cos", "s17", "s18", "pusha", "popa", "s21",
                                       "s22", "s23", "s24", "s25", "s26", "s27", "s28", "s29", "s30", "s31"};
    auto F = [&](uint32_t pos, uint32_t n) { return Machine::field(hw, pos, n); };
    auto src = [&](uint32_t pos) {
        const uint32_t lo = pos == 0 ? 55 : pos == 1 ? 38 : 21, sr = F(lo, 17), type = sr & 3;
        std::string t = sr >> 16 & 1 ? "-" : "";
        if (F(117 + pos, 1)) t += "|";
        char b[32];
        if (type == 1) std::snprintf(b, sizeof(b), "r%u", (sr >> 2) & 63);
        else if (type == 3 && F(1, 1)) std::snprintf(b, sizeof(b), "c[A0.%c+%u]", "xyzw"[F(96, 2)], F(76, 10));
        else if (type == 3) std::snprintf(b, sizeof(b), "c[%u]", F(76, 10));
        else if (type == 0) std::snprintf(b, sizeof(b), "u");
        else if (F(123, 1)) std::snprintf(b, sizeof(b), "a[A0.%c+%u]", "xyzw"[F(96, 2)], F(72, 4));
        else std::snprintf(b, sizeof(b), "a[%u]", F(72, 4));
        t += b;
        t += '.';
        for (int k = 0; k < 4; ++k) t += "xyzw"[(sr >> (14 - 2 * k)) & 3];
        if (F(117 + pos, 1)) t += "|";
        return t;
    };
    auto mask = [](uint32_t m) {
        std::string t;
        for (int k = 0; k < 4; ++k) t += m & (8 >> k) ? "xyzw"[k] : '_';
        return t;
    };
    const uint32_t vop = F(86, 5), sop = F(91, 5);
    char b[256];
    std::string t;
    std::snprintf(b, sizeof(b), "%08x %08x %08x %08x ", hw[0], hw[1], hw[2], hw[3]);
    t = b;
    if (F(109, 1)) t += "(" + std::string(&"fl\0lt\0eq\0le\0gt\0ne\0ge\0tr"[3 * F(106, 3)]) + ") ";
    if (F(110, 1)) t += "(cc) ";
    if (F(122, 1)) t += "sat ";
    if (vop) {
        std::snprintf(b, sizeof(b), "%s r%u.%s, %s, %s, %s", vn[vop], F(111, 6), mask(F(13, 4)).c_str(), src(0).c_str(),
                      src(1).c_str(), src(2).c_str());
        t += b;
    }
    if (sop == 9 || sop == 11 || sop == 12) {
        std::snprintf(b, sizeof(b), " | %s(%s) %u", sn[sop], &"fl\0lt\0eq\0le\0gt\0ne\0ge\0tr"[3 * F(106, 3)], F(29, branch_bits));
        t += b;
    } else if (sop) {
        std::snprintf(b, sizeof(b), " | %s r%u.%s, %s", sn[sop], F(7, 6), mask(F(17, 4)).c_str(), src(2).c_str());
        t += b;
    }
    if (F(2, 5) != 31) {
        std::snprintf(b, sizeof(b), " -> o%u%s(%s)", F(2, 5), F(124, 1) ? "+A0" : "", F(126, 1) ? "vec" : "sca");
        t += b;
    }
    if (F(0, 1)) t += " END";
    return t;
}

} // namespace vpsim
