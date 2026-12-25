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
    uint32_t insns = 256, consts = 1024, exports = 16, branch_bits = 8, temps = 32;
    bool nv40 = false, nv30 = false;
};
inline constexpr Config kTegra{}, kNv40{512, 468, 17, 9, 32, true, false}, kNv30{256, 256, 23, 9, 16, true, true};

struct Machine {
    Config cfg;
    std::vector<uint32_t> words;  // 4 per instruction, word 0 = bits 127..96
    std::vector<float> consts;    // 4 per slot
    float attr[16][4] = {};
    float temp[32][4];
    float exports[23][4] = {};
    uint32_t written = 0;         // export registers written
    uint8_t written_comp[23] = {};
    float cc[2][4] = {};          // "equal to 0" at the start
    int a0[4] = {};
    // NV4x SET_INDEXED_CONSTANT_READ_LIMITS (0x1d64): relative reads below rel_lo return 0 (g70-validation.md, ps3 Mesa
    // 3ad791e96b0, RSX and G70); above rel_hi not measured, rejected
    int rel_lo = 0, rel_hi = 1 << 30;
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

    // One instruction, decoded from either layout
    struct Src {
        uint32_t type = 2, reg = 0, swz[4] = {0, 1, 2, 3};
        bool neg = false, abs = false;
    };
    struct Dec {
        uint32_t vop = 0, sop = 0, attr = 0, cidx = 0, addr = 0;
        Src s[3];
        bool attr_rel = false, const_rel = false, out_rel = false;
        uint32_t vtemp = 63, stemp = 63, vtmask = 0, stmask = 0; // temps written (63: none), masks with bit 3 = x
        uint32_t out = 31, vomask = 0, somask = 0;               // result register (31: none)
        bool sat = false, cc_set = false, pred = false;
        uint32_t cond = 7, ccswz[4] = {0, 1, 2, 3}, cc_reg = 0, target = 0;
        bool end = false;
    };
    static Src src_of(uint32_t sr, uint32_t reg_bits, uint32_t swz_top, bool abs) {
        Src x;
        x.type = sr & 3, x.reg = (sr >> 2) & ((1u << reg_bits) - 1), x.neg = sr >> (swz_top + 2) & 1, x.abs = abs;
        for (uint32_t k = 0; k < 4; ++k) x.swz[k] = (sr >> (swz_top - 2 * k)) & 3;
        return x;
    }
    // NV40: sources A 71..55, B 54..38, C 37..21 (17 bits)
    bool decode_nv40(const uint32_t* hw, uint32_t pc, Dec& d) {
        const uint32_t lo[3] = {55, 38, 21};
        for (uint32_t k = 0; k < 3; ++k) d.s[k] = src_of(field(hw, lo[k], 17), 6, 14, field(hw, 117 + k, 1));
        d.vop = field(hw, 86, 5), d.sop = field(hw, 91, 5), d.attr = field(hw, 72, 4), d.cidx = field(hw, 76, 10);
        d.addr = field(hw, 96, 2), d.attr_rel = field(hw, 123, 1), d.const_rel = field(hw, 1, 1), d.out_rel = field(hw, 124, 1);
        d.sat = field(hw, 122, 1), d.pred = field(hw, 109, 1), d.cond = field(hw, 106, 3), d.cc_reg = field(hw, 121, 1);
        for (uint32_t k = 0; k < 4; ++k) d.ccswz[k] = field(hw, 104 - 2 * k, 2);
        if (field(hw, 125, 1) != field(hw, 110, 1)) return fail("condition write enable without set", pc);
        d.cc_set = field(hw, 110, 1);
        const uint32_t vdst = field(hw, 111, 6), sdst = field(hw, 7, 6), vmask = field(hw, 13, 4), smask = field(hw, 17, 4);
        const uint32_t exp = field(hw, 2, 5);
        if ((vdst >= 32 && vdst != 63) || (sdst >= 32 && sdst != 63)) return fail("destination 32..62", pc);
        if (exp != 31 && exp >= cfg.exports) return fail("export beyond the result registers", pc);
        if (cfg.nv40 && exp != 31 && !field(hw, 126, 1) && d.sop && sdst != 63) return fail("scalar result to a temp and an output", pc);
        d.vtemp = vdst, d.vtmask = vmask, d.stemp = sdst, d.stmask = smask, d.out = exp;
        if (exp != 31) (field(hw, 126, 1) ? d.vomask : d.somask) = field(hw, 126, 1) ? vmask : smask;
        d.target = field(hw, 29, cfg.branch_bits), d.end = field(hw, 0, 1);
        return true;
    }
    // NV30: sources 15 bits, A = 72..64 (high) and 63..58, B 57..43, C 42..32 (high) and 31..28
    bool decode_nv30(const uint32_t* hw, uint32_t pc, Dec& d) {
        const uint32_t sa = field(hw, 64, 9) << 6 | field(hw, 58, 6), sb = field(hw, 43, 15), sc = field(hw, 32, 11) << 4 | field(hw, 28, 4);
        const uint32_t sr[3] = {sa, sb, sc};
        for (uint32_t k = 0; k < 3; ++k) d.s[k] = src_of(sr[k], 4, 12, field(hw, 117 + k, 1));
        d.vop = field(hw, 87, 5), d.sop = field(hw, 96, 1) << 4 | field(hw, 92, 4), d.attr = field(hw, 73, 4);
        d.cidx = field(hw, 78, 8), d.addr = field(hw, 97, 2), d.attr_rel = field(hw, 123, 1), d.const_rel = field(hw, 1, 1);
        if (field(hw, 122, 1)) return fail("saturation bit on NV30", pc);
        if (field(hw, 121, 1)) return fail("second condition register on NV30", pc);
        d.cc_set = field(hw, 111, 1), d.pred = field(hw, 110, 1), d.cond = field(hw, 107, 3);
        for (uint32_t k = 0; k < 4; ++k) d.ccswz[k] = field(hw, 105 - 2 * k, 2);
        const uint32_t t = field(hw, 112, 4);
        d.vtmask = field(hw, 20, 4), d.stmask = field(hw, 24, 4), d.vomask = field(hw, 12, 4), d.somask = field(hw, 16, 4);
        if (d.vtmask) d.vtemp = t;
        if (d.stmask) d.stemp = t;
        const bool branch = d.sop == 9 || d.sop == 11 || d.sop == 12;
        if (branch && (d.vomask || d.somask)) return fail("branch with an output write", pc);
        if (d.vomask || d.somask) {
            d.out = field(hw, 2, 5);
            if (d.out >= cfg.exports) return fail("export beyond the result registers", pc);
        }
        d.target = field(hw, 2, 9), d.end = field(hw, 0, 1);
        return true;
    }

    bool source(const Dec& d, uint32_t k, uint32_t pc, float v[4]) {
        const Src& sr = d.s[k];
        float in[4] = {};
        if (sr.type == 1) {
            if (sr.reg >= cfg.temps) return fail("temporary beyond the register file read", pc);
            std::memcpy(in, temp[sr.reg], sizeof(in));
        } else if (sr.type == 3) {
            int idx = int(d.cidx);
            if (d.const_rel) idx += a0[d.addr];
            if (cfg.nv40 && (idx < 0 || uint32_t(idx) >= cfg.consts)) return fail("constant outside of the constant memory", pc);
            if (d.const_rel && idx > rel_hi) return fail("relative constant read above the indexed read limit", pc);
            if (idx > 1023 || (d.const_rel && idx < rel_lo)) for (float& x : in) x = 0.0f;
            else {
                if (idx < 0) idx = 1;
                if (uint32_t(idx) * 4 >= consts.size()) return fail("constant slot without value", pc);
                std::memcpy(in, &consts[size_t(idx) * 4], sizeof(in));
            }
        } else {
            int idx = int(d.attr);
            if (d.attr_rel) idx += a0[d.addr];
            if (idx < 0 || idx > 15) return fail("attribute index out of range", pc);
            std::memcpy(in, attr[idx], sizeof(in));
        }
        for (uint32_t c = 0; c < 4; ++c) {
            float x = in[sr.swz[c]];
            if (sr.abs) x = std::fabs(x);
            if (sr.neg) x = -x;
            v[c] = x;
        }
        return true;
    }

    bool test(const Dec& d, uint32_t k) const {
        const float c = cc[d.cc_reg][d.ccswz[k]];
        return ((d.cond & 1) && c < 0) || ((d.cond & 2) && c == 0) || ((d.cond & 4) && c > 0);
    }

    // mask in hardware order: bit 3 = x
    void write(const Dec& d, float* dst, uint32_t mask, const float* v) const {
        for (uint32_t k = 0; k < 4; ++k)
            if ((mask & (8 >> k)) && (!d.pred || test(d, k))) dst[k] = d.sat ? std::fmin(std::fmax(v[k], 0.0f), 1.0f) : v[k];
    }

    bool run() {
        const uint32_t n = uint32_t(words.size() / 4);
        if (!n) return fail("empty program", 0);
        if (n > cfg.insns) return fail("program longer than the instruction memory", n);
        for (uint32_t pc = 0; pc < n;) {
            const uint32_t* hw = &words[size_t(pc) * 4];
            if (++steps > max_steps) return fail("step limit", pc);
            Dec d;
            if (!(cfg.nv30 ? decode_nv30(hw, pc, d) : decode_nv40(hw, pc, d))) return false;
            const uint32_t vop = d.vop, sop = d.sop;
            float a[4], b[4], c[4], r[4] = {}, s[4] = {};
            if (!source(d, 0, pc, a) || !source(d, 1, pc, b) || !source(d, 2, pc, c)) return false;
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
            const bool flow = sop == 9 || sop == 11 || sop == 12;
            // the order of a condition update and a test in one instruction is unknown
            if (d.cc_set && (d.pred || flow)) return fail("condition update and test in one instruction", pc);
            if (d.cc_set) {
                const float* res = vop ? r : s;
                const uint32_t m = vop ? (d.vtmask | d.vomask) : (d.stmask | d.somask);
                for (uint32_t k = 0; k < 4; ++k)
                    if (m & (8 >> k)) cc[d.cc_reg][k] = res[k];
            }
            if (vop == 13) {
                if (!cfg.nv30 && (d.vtemp & 1)) return fail("ARL with an odd destination", pc);
                for (uint32_t k = 0; k < 4; ++k)
                    if (d.vtmask & (8 >> k)) a0[k] = int(std::floor(a[k]));
            } else if (vop && d.vtemp < 32) {
                if (d.vtemp >= cfg.temps) return fail("temporary beyond the register file written", pc);
                write(d, temp[d.vtemp], d.vtmask, r);
            }
            if (sop && !flow && d.stemp < 32) {
                if (d.stemp >= cfg.temps) return fail("temporary beyond the register file written", pc);
                if (cfg.nv30 && vop && vop != 13 && d.vtmask && (d.vtmask & d.stmask)) return fail("both units write one component", pc);
                write(d, temp[d.stemp], d.stmask, s);
            }
            if (d.out != 31) {
                int e = int(d.out);
                if (d.out_rel) e += a0[d.addr];
                if (e < 0 || uint32_t(e) >= cfg.exports) return fail("relative export out of range", pc);
                if (d.vomask && d.somask && (d.vomask & d.somask)) return fail("both units write one output component", pc);
                if (d.vomask) write(d, exports[e], d.vomask, r);
                if (d.somask) write(d, exports[e], d.somask, s);
                written |= 1u << e;
                for (uint32_t k = 0; k < 4; ++k)
                    if ((d.vomask | d.somask) & (8 >> k)) written_comp[e] |= uint8_t(1u << k);
            }
            if (flow) { // the condition of x decides
                if (d.pred) return fail("branch with the predication bit", pc);
                if (test(d, 0)) {
                    if (d.end) return fail("branch on the end instruction", pc);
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
                    if (d.target >= n) return fail("branch target outside of the program", pc);
                    pc = d.target;
                    continue;
                }
            }
            if (d.end) {
                if (pc != n - 1) return fail("end bit before the last instruction", pc);
                return true;
            }
            ++pc;
        }
        return fail("no end bit", n);
    }
};

// Text of an instruction for failure dumps
inline std::string disasm(const uint32_t* hw, const Config& cfg = kTegra) {
    static const char* const vn[32] = {"nop", "mov", "mul", "add", "mad", "dp3", "dph", "dp4", "dst", "min", "max",
                                       "slt", "sge", "arl", "frc", "flr", "seq", "sfl", "sgt", "sle", "sne", "str",
                                       "ssg", "arr", "ara", "v25", "v26", "v27", "v28", "v29", "v30", "v31"};
    static const char* const sn[32] = {"nop", "mov", "rcp", "rcc", "rsq", "exp", "log", "lit", "s8", "bra", "s10",
                                       "cal", "ret", "lg2", "ex2", "sin", "cos", "s17", "s18", "pusha", "popa", "s21",
                                       "s22", "s23", "s24", "s25", "s26", "s27", "s28", "s29", "s30", "s31"};
    static const char* const cn[8] = {"fl", "lt", "eq", "le", "gt", "ne", "ge", "tr"};
    Machine m;
    m.cfg = cfg;
    Machine::Dec d;
    char b[256];
    std::snprintf(b, sizeof(b), "%08x %08x %08x %08x ", hw[0], hw[1], hw[2], hw[3]);
    std::string t = b;
    if (!(cfg.nv30 ? m.decode_nv30(hw, 0, d) : m.decode_nv40(hw, 0, d))) return t + "<" + m.err + ">";
    auto src = [&](uint32_t k) {
        const Machine::Src& x = d.s[k];
        std::string r = x.neg ? "-" : "";
        if (x.abs) r += "|";
        if (x.type == 1) std::snprintf(b, sizeof(b), "r%u", x.reg);
        else if (x.type == 3 && d.const_rel) std::snprintf(b, sizeof(b), "c[A0.%c+%u]", "xyzw"[d.addr], d.cidx);
        else if (x.type == 3) std::snprintf(b, sizeof(b), "c[%u]", d.cidx);
        else if (x.type == 0) std::snprintf(b, sizeof(b), "u");
        else if (d.attr_rel) std::snprintf(b, sizeof(b), "a[A0.%c+%u]", "xyzw"[d.addr], d.attr);
        else std::snprintf(b, sizeof(b), "a[%u]", d.attr);
        r += b;
        r += '.';
        for (int c = 0; c < 4; ++c) r += "xyzw"[x.swz[c]];
        if (x.abs) r += "|";
        return r;
    };
    auto mask = [](uint32_t mk) {
        std::string r;
        for (int c = 0; c < 4; ++c) r += mk & (8 >> c) ? "xyzw"[c] : '_';
        return r;
    };
    if (d.pred) t += "(" + std::string(cn[d.cond]) + ") ";
    if (d.cc_set) t += "(cc) ";
    if (d.sat) t += "sat ";
    if (d.vop) {
        std::snprintf(b, sizeof(b), "%s r%u.%s, %s, %s, %s", vn[d.vop], d.vtemp, mask(d.vtmask).c_str(), src(0).c_str(),
                      src(1).c_str(), src(2).c_str());
        t += b;
        if (d.vomask) t += " -> o" + std::to_string(d.out) + "." + mask(d.vomask);
    }
    if (d.sop == 9 || d.sop == 11 || d.sop == 12) {
        std::snprintf(b, sizeof(b), " | %s(%s) %u", sn[d.sop], cn[d.cond], d.target);
        t += b;
    } else if (d.sop) {
        std::snprintf(b, sizeof(b), " | %s r%u.%s, %s", sn[d.sop], d.stemp, mask(d.stmask).c_str(), src(2).c_str());
        t += b;
        if (d.somask) t += " -> o" + std::to_string(d.out) + "." + mask(d.somask);
    }
    if (d.end) t += " END";
    return t;
}

} // namespace vpsim
