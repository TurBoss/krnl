// R300 to R500 programmable vertex shader model for the host test, from R5xx_Acceleration_v1.5 chapter 7.5
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// Decodes the instruction words with field tables of its own (7.5.9), runs them with the operations as the
// chapter's pseudo code defines them (7.5.7, 7.5.8) and checks the operand rules (7.5.1, 7.5.6) and the flow
// control registers (7.5.5, VAP_PVS_FLOW_CNTL_*). Temps, outputs and the predicate start undefined (NaN / unset).
namespace pvssim {

inline float f(uint32_t u) {
    float v;
    std::memcpy(&v, &u, 4);
    return v;
}
inline uint32_t u(float v) {
    uint32_t x;
    std::memcpy(&x, &v, 4);
    return x;
}

// Field (hi, lo) of a word
constexpr uint32_t fld(uint32_t w, uint32_t hi, uint32_t lo) { return (w >> lo) & ((2u << (hi - lo)) - 1u); }

// Opcode names from 7.5.9 (R5xx_Acceleration_v1.5.txt:4741-4864)
enum Vec : uint32_t {
    VECTOR_NO_OP = 0, VE_DOT_PRODUCT = 1, VE_MULTIPLY = 2, VE_ADD = 3, VE_MULTIPLY_ADD = 4, VE_DISTANCE_VECTOR = 5,
    VE_FRACTION = 6, VE_MAXIMUM = 7, VE_MINIMUM = 8, VE_SET_GREATER_THAN_EQUAL = 9, VE_SET_LESS_THAN = 10,
    VE_MULTIPLYX2_ADD = 11, VE_MULTIPLY_CLAMP = 12, VE_FLT2FIX_DX = 13, VE_FLT2FIX_DX_RND = 14,
    VE_PRED_SET_EQ_PUSH = 15, VE_PRED_SET_GT_PUSH = 16, VE_PRED_SET_GTE_PUSH = 17, VE_PRED_SET_NEQ_PUSH = 18,
    VE_COND_WRITE_EQ = 19, VE_COND_WRITE_GT = 20, VE_COND_WRITE_GTE = 21, VE_COND_WRITE_NEQ = 22,
    VE_COND_MUX_EQ = 23, VE_COND_MUX_GT = 24, VE_COND_MUX_GTE = 25, VE_SET_GREATER_THAN = 26, VE_SET_EQUAL = 27,
    VE_SET_NOT_EQUAL = 28
};
enum Math : uint32_t {
    MATH_NO_OP = 0, ME_EXP_BASE2_DX = 1, ME_LOG_BASE2_DX = 2, ME_EXP_BASEE_FF = 3, ME_LIGHT_COEFF_DX = 4,
    ME_POWER_FUNC_FF = 5, ME_RECIP_DX = 6, ME_RECIP_FF = 7, ME_RECIP_SQRT_DX = 8, ME_RECIP_SQRT_FF = 9,
    ME_MULTIPLY = 10, ME_EXP_BASE2_FULL_DX = 11, ME_LOG_BASE2_FULL_DX = 12, ME_POWER_FUNC_FF_CLAMP_B = 13,
    ME_POWER_FUNC_FF_CLAMP_B1 = 14, ME_POWER_FUNC_FF_CLAMP_01 = 15, ME_SIN = 16, ME_COS = 17,
    ME_LOG_BASE2_IEEE = 18, ME_RECIP_IEEE = 19, ME_RECIP_SQRT_IEEE = 20, ME_PRED_SET_EQ = 21, ME_PRED_SET_GT = 22,
    ME_PRED_SET_GTE = 23, ME_PRED_SET_NEQ = 24, ME_PRED_SET_CLR = 25, ME_PRED_SET_INV = 26, ME_PRED_SET_POP = 27,
    ME_PRED_SET_RESTORE = 28
};

// Vector operations: source operands (7.5.7)
inline uint32_t vec_srcs(uint32_t op) {
    switch (op) {
    case VECTOR_NO_OP: return 0;
    case VE_FRACTION: case VE_FLT2FIX_DX: case VE_FLT2FIX_DX_RND: return 1;
    case VE_MULTIPLY_ADD: case VE_MULTIPLYX2_ADD: case VE_MULTIPLY_CLAMP: case VE_COND_MUX_EQ: case VE_COND_MUX_GT:
    case VE_COND_MUX_GTE: return 3;
    default: return 2;
    }
}

struct Src {
    uint32_t type, abs, mode, offset, swz[4], neg[4], addr_sel;
};
inline Src decode_src(uint32_t w) {
    Src s;
    s.type = fld(w, 1, 0), s.abs = fld(w, 3, 3), s.offset = fld(w, 12, 5), s.addr_sel = fld(w, 30, 29);
    s.mode = fld(w, 31, 31) << 1 | fld(w, 4, 4);
    for (uint32_t c = 0; c < 4; ++c) s.swz[c] = fld(w, 15 + 3 * c, 13 + 3 * c), s.neg[c] = fld(w, 25 + c, 25 + c);
    return s;
}

struct Machine {
    bool r500 = false;
    std::vector<uint32_t> code;
    std::vector<float> consts; // 4 per vector, PVS_MAX_CONST_ADDR is size / 4 - 1
    uint32_t code_cntl0 = 0, code_cntl1 = 0;
    uint32_t fc_opc = 0, fc_addr[16] = {}, fc_uw[16] = {}, fc_loop_index[16] = {};
    float in[32][4] = {}, temp[128][4], alt[20][4], out[128][4];
    int32_t a0[4] = {};
    bool a0_set[4] = {};
    bool pred = false, pred_set = false;
    uint32_t temps_limit = 32; // vectors per vertex (7.5.1)
    uint32_t max_temp = 0, steps = 0;
    std::string err;

    bool fail(const std::string& e) {
        if (err.empty()) err = e;
        return false;
    }

    float read_comp(const Src& s, uint32_t c, uint32_t pc) {
        const uint32_t sel = s.swz[c];
        if (sel >= 6) return fail("reserved swizzle select at " + std::to_string(pc)), 0.0f;
        int32_t addr = static_cast<int32_t>(s.offset);
        if (s.mode == 1) {
            if (!a0_set[s.addr_sel]) fail("A0 read before written at " + std::to_string(pc));
            addr += a0[s.addr_sel];
        } else if (s.mode != 0) {
            fail("loop index addressing at " + std::to_string(pc));
        }
        float v = 0.0f;
        if (sel == 4) v = 0.0f;
        else if (sel == 5) v = 1.0f;
        else switch (s.type) {
            case 0:
                if (addr < 0 || addr >= static_cast<int32_t>(temps_limit)) return fail("temp out of range"), 0.0f;
                v = temp[addr][sel];
                break;
            case 1:
                if (addr < 0 || addr >= 32) return fail("input out of range"), 0.0f;
                v = in[addr][sel];
                break;
            case 2: // out of 0 .. PVS_MAX_CONST_ADDR reads (0, 0, 0, 0) (7.5.1)
                v = addr >= 0 && static_cast<size_t>(addr) * 4 < consts.size() ? consts[size_t(addr) * 4 + sel] : 0.0f;
                break;
            default:
                if (addr < 0 || addr >= 20) return fail("alternate temp out of range"), 0.0f;
                v = alt[addr][sel];
                break;
            }
        if (s.abs) {
            if (!r500) fail("absolute value modifier on R300 at " + std::to_string(pc));
            v = std::fabs(v);
        }
        return s.neg[c] ? -v : v;
    }

    // Read port rules: one address of IVM, CSM and ATRM, two of TRM except for the macro MADs (7.5.1, 7.5.9)
    bool ports(const Src* s, uint32_t n, bool mad, bool macro, uint32_t pc) {
        uint32_t temps[3], nt = 0;
        int64_t one[4] = {-1, -1, -1, -1};
        int32_t const_sel = -1;
        for (uint32_t k = 0; k < n; ++k) {
            bool reads = false;
            for (uint32_t c = 0; c < 4; ++c) reads = reads || s[k].swz[c] < 4;
            if (!reads) continue;
            const int64_t key = int64_t(s[k].offset) | int64_t(s[k].mode) << 16 | int64_t(s[k].addr_sel) << 20;
            if (s[k].type == 2 && s[k].mode == 1) {
                if (const_sel >= 0 && const_sel != static_cast<int32_t>(s[k].addr_sel))
                    return fail("two address register components for constants at " + std::to_string(pc));
                const_sel = static_cast<int32_t>(s[k].addr_sel);
            }
            if (s[k].type == 0) {
                bool dup = false;
                for (uint32_t j = 0; j < nt; ++j) dup = dup || temps[j] == key;
                if (!dup) temps[nt++] = static_cast<uint32_t>(key);
                continue;
            }
            if (one[s[k].type] >= 0 && one[s[k].type] != key)
                return fail("two addresses of one memory at " + std::to_string(pc));
            one[s[k].type] = key;
        }
        if (nt == 3 && !(mad && macro)) return fail("three temp addresses without the macro bit at " + std::to_string(pc));
        if (macro && nt != 3) return fail("macro bit without three temp addresses at " + std::to_string(pc));
        return true;
    }

    float sincos(float x, bool sin) { // input clamped to [-pi, pi] (R5xx_Acceleration_v1.5.txt:4471-4475)
        const float pi = 3.14159265358979323846f;
        if (std::isnan(x)) x = pi;
        x = std::fmin(std::fmax(x, -pi), pi);
        float r = sin ? std::sin(x) : std::cos(x);
        if (std::fabs(x) >= pi) r = sin ? 0.0f : -1.0f;
        if (sin && x == 0.0f) return 0.0f;
        if (r != 0.0f && std::fabs(r) < f(0x33800000u)) r = std::copysign(f(0x33800000u), r);
        return r;
    }
    static float pow_ff(float a, float b) { // ME_POWER_FUNC_FF and its special cases
        const float x = std::fabs(a);
        float r;
        if (x == 0.0f) r = b < 0.0f ? INFINITY : 0.0f;
        else if (b == 0.0f) r = 1.0f;
        else if (std::isinf(x)) r = b < 0.0f ? 0.0f : INFINITY;
        else r = std::pow(x, b);
        return a < 0.0f ? -r : r;
    }

    // Executes instruction pc; returns false on an error
    bool step(uint32_t pc) {
        const uint32_t* w = &code[size_t(pc) * 4];
        const uint32_t d = w[0];
        uint32_t op = fld(d, 5, 0);
        const bool math = fld(d, 6, 6), macro = fld(d, 7, 7);
        const uint32_t dtype = fld(d, 11, 8), doff = fld(d, 19, 13), we = fld(d, 23, 20);
        const bool vsat = fld(d, 24, 24), msat = fld(d, 25, 25), pen = fld(d, 26, 26), psense = fld(d, 27, 27);
        const uint32_t dmode = fld(d, 12, 12) << 1 | fld(d, 31, 31), dsel = fld(d, 30, 29);
        if (fld(d, 28, 28)) return fail("dual math op");
        if (!r500 && (vsat || msat || pen)) return fail("R5xx saturate or predicate bit on R300 at " + std::to_string(pc));
        if (macro) {
            if (math || op > 1) return fail("macro bit on another operation");
            op = op == 0 ? VE_MULTIPLY_ADD : VE_MULTIPLYX2_ADD;
        }
        Src s[3] = {decode_src(w[1]), decode_src(w[2]), decode_src(w[3])};
        const uint32_t ns = math ? 3 : vec_srcs(op);
        if (!ports(s, ns, op == VE_MULTIPLY_ADD || op == VE_MULTIPLYX2_ADD, macro, pc)) return false;
        float A[4], B[4], C[4], r[4] = {};
        for (uint32_t c = 0; c < 4; ++c) A[c] = read_comp(s[0], c, pc), B[c] = read_comp(s[1], c, pc), C[c] = read_comp(s[2], c, pc);
        uint8_t wmask = static_cast<uint8_t>(we);
        bool new_pred = false, pval = false;
        if (!math) {
            if (op > VE_SET_NOT_EQUAL) return fail("unknown vector opcode");
            if (op >= VE_PRED_SET_EQ_PUSH && op <= VE_COND_MUX_GTE && !r500) return fail("R5xx vector opcode on R300");
            if (op >= VE_SET_GREATER_THAN && !r500) return fail("R5xx vector opcode on R300");
            for (uint32_t c = 0; c < 4; ++c) {
                const float a = A[c], b = B[c], cc = C[c];
                switch (op) {
                case VECTOR_NO_OP: wmask = 0; break;
                case VE_DOT_PRODUCT: r[c] = A[0] * B[0] + A[1] * B[1] + A[2] * B[2] + A[3] * B[3]; break;
                case VE_MULTIPLY: r[c] = a * b; break;
                case VE_ADD: r[c] = a + b; break;
                case VE_MULTIPLY_ADD: r[c] = a * b + cc; break;
                case VE_DISTANCE_VECTOR: r[c] = c == 0 ? 1.0f : c == 1 ? a * b : c == 2 ? a : b; break;
                case VE_FRACTION: r[c] = a - std::floor(a); break;
                case VE_MAXIMUM: r[c] = std::fmax(a, b); break;
                case VE_MINIMUM: r[c] = std::fmin(a, b); break;
                case VE_SET_GREATER_THAN_EQUAL: r[c] = a >= b ? 1.0f : 0.0f; break;
                case VE_SET_LESS_THAN: r[c] = a < b ? 1.0f : 0.0f; break;
                case VE_MULTIPLYX2_ADD: r[c] = 2.0f * (a * b) + cc; break;
                case VE_MULTIPLY_CLAMP:
                    r[c] = C[3] < A[3] * B[3] ? C[3] : C[0] >= A[0] * B[0] ? C[0] : A[0] * B[0];
                    break;
                case VE_FLT2FIX_DX: r[c] = std::floor(a); break;
                case VE_FLT2FIX_DX_RND: r[c] = std::floor(a + 0.5f); break;
                case VE_PRED_SET_EQ_PUSH: case VE_PRED_SET_GT_PUSH: case VE_PRED_SET_GTE_PUSH: case VE_PRED_SET_NEQ_PUSH: {
                    const float bw = B[3];
                    const bool t = op == VE_PRED_SET_EQ_PUSH ? bw == 0.0f : op == VE_PRED_SET_GT_PUSH ? bw > 0.0f
                                 : op == VE_PRED_SET_GTE_PUSH ? bw >= 0.0f : bw != 0.0f;
                    new_pred = true, pval = t && A[3] == 0.0f;
                    r[c] = pval ? 0.0f : A[3] + 1.0f;
                    break;
                }
                case VE_COND_WRITE_EQ: case VE_COND_WRITE_GT: case VE_COND_WRITE_GTE: case VE_COND_WRITE_NEQ: {
                    const bool t = op == VE_COND_WRITE_EQ ? a == 0.0f : op == VE_COND_WRITE_GT ? a > 0.0f
                                 : op == VE_COND_WRITE_GTE ? a >= 0.0f : a != 0.0f;
                    if (!t) wmask &= static_cast<uint8_t>(~(1u << c));
                    r[c] = b;
                    break;
                }
                case VE_COND_MUX_EQ: r[c] = a == 0.0f ? b : cc; break;
                case VE_COND_MUX_GT: r[c] = a > 0.0f ? b : cc; break;
                case VE_COND_MUX_GTE: r[c] = a >= 0.0f ? b : cc; break;
                case VE_SET_GREATER_THAN: r[c] = a > b ? 1.0f : 0.0f; break;
                case VE_SET_EQUAL: r[c] = a == b ? 1.0f : 0.0f; break;
                default: r[c] = a != b ? 1.0f : 0.0f; break;
                }
            }
            if (op == VE_MULTIPLY_CLAMP) r[1] = r[2] = r[3] = r[0];
            if (vsat)
                for (float& x : r) x = std::fmin(std::fmax(x, 0.0f), 1.0f);
        } else {
            // math operands: base A.w, clamp B.w, power C.w; single operand functions read A.w, powers C.w (7.5.8)
            const float a = A[3], b = B[3], cw = C[3];
            float x = 0.0f;
            bool rep = true;
            if (op > ME_PRED_SET_RESTORE) return fail("unknown math opcode");
            if (op >= ME_LOG_BASE2_IEEE && !r500) return fail("R5xx math opcode on R300");
            switch (op) {
            case MATH_NO_OP: wmask = 0; break;
            case ME_EXP_BASE2_DX:
                rep = false, r[0] = std::exp2(std::floor(cw)), r[1] = cw > 128.0f ? 0.0f : cw - std::floor(cw);
                r[2] = std::exp2(cw), r[3] = 1.0f;
                break;
            case ME_LOG_BASE2_DX:
                rep = false;
                if (a == 0.0f) r[0] = -FLT_MAX, r[1] = 1.0f, r[2] = -FLT_MAX, r[3] = 1.0f;
                else {
                    int e;
                    const float mnt = std::frexp(std::fabs(a), &e);
                    r[0] = static_cast<float>(e - 1), r[1] = mnt * 2.0f, r[2] = std::log2(std::fabs(a)), r[3] = 1.0f;
                }
                break;
            case ME_EXP_BASEE_FF: x = std::exp(cw); break;
            case ME_LIGHT_COEFF_DX:
                rep = false, r[0] = 1.0f, r[1] = std::fmax(b, 0.0f);
                r[2] = b > 0.0f ? pow_ff(std::fmax(a, 0.0f), std::fmin(std::fmax(cw, -128.0f), 128.0f)) : 0.0f, r[3] = 1.0f;
                break;
            case ME_POWER_FUNC_FF: x = pow_ff(a, cw); break;
            case ME_RECIP_DX: x = a == 0.0f ? FLT_MAX : 1.0f / a; break;
            case ME_RECIP_FF: x = a == 0.0f ? 0.0f : 1.0f / a; break;
            case ME_RECIP_SQRT_DX: x = a == 0.0f ? FLT_MAX : 1.0f / std::sqrt(std::fabs(a)); break;
            case ME_RECIP_SQRT_FF: x = a == 0.0f ? 0.0f : 1.0f / std::sqrt(std::fabs(a)); break;
            case ME_MULTIPLY: x = a * b; break;
            case ME_EXP_BASE2_FULL_DX: x = std::exp2(cw); break;
            case ME_LOG_BASE2_FULL_DX: x = a == 0.0f ? -FLT_MAX : std::log2(std::fabs(a)); break;
            case ME_POWER_FUNC_FF_CLAMP_B: x = a < b ? 0.0f : pow_ff(a, cw); break;
            case ME_POWER_FUNC_FF_CLAMP_B1: x = a < b ? 0.0f : a > 1.0f ? 1.0f : pow_ff(a, cw); break;
            case ME_POWER_FUNC_FF_CLAMP_01: x = a <= 0.0f ? 0.0f : a > 1.0f ? 1.0f : pow_ff(a, cw); break;
            case ME_SIN: x = sincos(a, true); break;
            case ME_COS: x = sincos(a, false); break;
            case ME_LOG_BASE2_IEEE: x = std::log2(std::fabs(a)); break;
            case ME_RECIP_IEEE: x = 1.0f / a; break;
            case ME_RECIP_SQRT_IEEE: x = 1.0f / std::sqrt(std::fabs(a)); break;
            case ME_PRED_SET_EQ: case ME_PRED_SET_GT: case ME_PRED_SET_GTE: case ME_PRED_SET_NEQ: {
                const bool t = op == ME_PRED_SET_EQ ? a == 0.0f : op == ME_PRED_SET_GT ? a > 0.0f
                             : op == ME_PRED_SET_GTE ? a >= 0.0f : a != 0.0f;
                new_pred = true, pval = t, x = t ? 0.0f : 1.0f;
                break;
            }
            case ME_PRED_SET_CLR: new_pred = true, pval = true, x = FLT_MAX; break;
            case ME_PRED_SET_INV:
                new_pred = true, pval = a == 1.0f, x = a == 1.0f ? 0.0f : a == 0.0f ? 1.0f : a;
                break;
            case ME_PRED_SET_POP:
                x = a - 1.0f, new_pred = true, pval = x < 0.0f;
                if (x < 0.0f) x = 0.0f;
                break;
            default: new_pred = true, pval = a == 0.0f, x = a == 0.0f ? 0.0f : a; break; // ME_PRED_SET_RESTORE
            }
            if (rep)
                for (float& y : r) y = x;
            if (msat)
                for (float& y : r) y = std::fmin(std::fmax(y, 0.0f), 1.0f);
        }
        if (pen) {
            if (!pred_set) return fail("predicated write before the predicate is set at " + std::to_string(pc));
            if (pred != psense) wmask = 0;
        }
        if (new_pred) pred = pval, pred_set = true;
        int32_t addr = static_cast<int32_t>(doff);
        if (dmode == 1) addr += a0[dsel];
        else if (dmode) return fail("loop index addressing");
        switch (dtype) {
        case 0:
            if (addr < 0 || addr >= static_cast<int32_t>(temps_limit)) return fail("temp write out of range");
            if (wmask && static_cast<uint32_t>(addr) + 1 > max_temp) max_temp = static_cast<uint32_t>(addr) + 1;
            for (uint32_t c = 0; c < 4; ++c)
                if (wmask >> c & 1) temp[addr][c] = r[c];
            break;
        case 1: // A0 only from the float to fixed conversions, clamped to -256 .. 255 (7.5.1)
            if (math || (op != VE_FLT2FIX_DX && op != VE_FLT2FIX_DX_RND)) return fail("A0 written by another operation");
            for (uint32_t c = 0; c < 4; ++c)
                if (wmask >> c & 1) {
                    float v = std::fmin(std::fmax(r[c], -256.0f), 255.0f);
                    if (std::isnan(v)) v = 0.0f;
                    a0[c] = static_cast<int32_t>(v), a0_set[c] = true;
                }
            break;
        case 2: case 3:
            if (addr < 0 || addr >= 128) return fail("output out of range");
            if (wmask && addr == 0) pos_writes.push_back(pc);
            for (uint32_t c = 0; c < 4; ++c)
                if (wmask >> c & 1) out[addr][c] = dtype == 3 ? r[0] : r[c];
            break;
        case 4:
            if (addr < 0 || addr >= 20) return fail("alternate temp write out of range");
            for (uint32_t c = 0; c < 4; ++c)
                if (wmask >> c & 1) alt[addr][c] = r[c];
            break;
        default: return fail("destination type " + std::to_string(dtype));
        }
        for (uint32_t k = 0; k < ns; ++k)
            if (s[k].type == 1) {
                bool reads = false;
                for (uint32_t c = 0; c < 4; ++c) reads = reads || s[k].swz[c] < 4;
                if (reads) in_reads.push_back(pc);
            }
        return true;
    }

    std::vector<uint32_t> pos_writes, in_reads;

    struct Loop {
        uint32_t count, last, rtn;
    };

    bool run() {
        for (auto& v : temp)
            for (float& x : v) x = NAN;
        for (auto& v : alt)
            for (float& x : v) x = NAN;
        for (auto& v : out)
            for (float& x : v) x = NAN;
        const uint32_t n = static_cast<uint32_t>(code.size() / 4);
        const uint32_t first = fld(code_cntl0, 9, 0), xyzw = fld(code_cntl0, 19, 10), last = fld(code_cntl0, 29, 20);
        const uint32_t vtx_src = fld(code_cntl1, 9, 0);
        if (last >= n || first > last || xyzw > last || vtx_src > last) return fail("code control fields out of range");
        std::vector<Loop> st;
        bool passed_pos = false, passed_src = false;
        for (uint32_t pc = first;;) {
            if (++steps > (1u << 22)) return fail("runaway");
            const size_t pw = pos_writes.size(), ir = in_reads.size();
            if (!step(pc)) return false;
            if (pos_writes.size() > pw && passed_pos) return fail("position written after PVS_XYZW_VALID_INST");
            if (in_reads.size() > ir && passed_src) return fail("input read after PVS_LAST_VTX_SRC_INST");
            uint32_t next = pc + 1;
            bool end = false;
            if (!st.empty() && st.back().last == pc) {
                end = true;
                if (--st.back().count) next = st.back().rtn;
                else st.pop_back();
            }
            for (uint32_t i = 0; i < 16; ++i) {
                const uint32_t opc = fc_opc >> (2 * i) & 3;
                if (!opc) continue;
                uint32_t act, cnt, lst, rtn;
                if (r500) act = fld(fc_addr[i], 15, 0), cnt = fld(fc_addr[i], 31, 16), lst = fld(fc_uw[i], 15, 0), rtn = fld(fc_uw[i], 31, 16);
                else act = fld(fc_addr[i], 7, 0), cnt = fld(fc_addr[i], 15, 8), lst = fld(fc_addr[i], 23, 16), rtn = fld(fc_addr[i], 31, 24);
                if (act != pc) continue;
                if (end) return fail("loop activation at the end of another loop");
                if (opc != 2) return fail("jump and subroutine flow control");
                if (!cnt) return fail("loop count 0 (7.5.5: has to be a jump)");
                if (st.size() >= (r500 ? 8u : 1u)) return fail("loops nested too deep");
                if (lst < rtn || rtn != act + 1) return fail("loop addresses");
                st.push_back(Loop{cnt, lst, rtn});
            }
            if (pc == xyzw && st.empty()) passed_pos = true;
            if (pc == vtx_src && st.empty()) passed_src = true;
            if (pc == last && st.empty()) break;
            if (next > last) return fail("ran past PVS_LAST_INST");
            pc = next;
        }
        return true;
    }
};

} // namespace pvssim
