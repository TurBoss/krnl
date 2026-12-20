// Evergreen programmable shaders. The register and instruction encodings
// follow Mesa's r600/eg_sq.h and r600_isa.c.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/pipe.h"
#include "core/shader/ir.h"
#include "raster_shaders.h"
#include "shader_cache.h"

namespace fb::juniper::vliw {
using namespace gpu::shader;
constexpr uint32_t barrier = 1u << 31, done = 0x54u << 22, end = 1u << 21;
constexpr uint32_t xyzw = (1u << 3) | (2u << 6) | (3u << 9);
constexpr uint32_t literal = 253, zero = 248, mov = 0x19;
struct Operand {
    unsigned reg = zero, ch = 0, bits = 0;
    bool neg = false, abs = false;
    ShaderCache::Uniform uniform{0, 0xff, 0, false, false};
};

// The caller waits for EOP before reusing the 8 KiB VS and 56 KiB PS. Each stage
// has a 2 KiB control flow area followed by independently aligned clauses.
struct StageCode {
    volatile uint32_t* code;
    const Module& m;
    const gpu::pipe::CBuf* cb;
    const volatile uint32_t* pixels;
    uint64_t vram, heap_start;
    unsigned cf = 0, at = 256, start = 256;
    unsigned output = 1 + unsigned(m.inputs.size());
    unsigned temp = output + unsigned(m.outputs.size());
    unsigned work = temp + m.temps;
    unsigned gprs = work + 3;
    const char* error = nullptr;
    bool kill = false;
    unsigned depth = 0;
    ShaderCache::Entry* entry = nullptr;

    unsigned uniform(ShaderCache::Uniform u) {
        if (u.slot >= gpu::pipe::kMaxCbufs) { error = "GL3 binding"; return 0; }
        const auto& b = cb[u.slot];
        const uint64_t off = u.offset;
        unsigned val;
        if (off+4 > b.bytes) { error = "GL3 cb range"; return 0; }
        if (b.cpu) __builtin_memcpy(&val, b.cpu+off, 4);
        else if (pixels && heap_start && b.mem.vram >= heap_start && !(b.mem.vram & 3) &&
                 off+4 <= b.mem.size && b.mem.vram <= vram && b.mem.size <= vram-b.mem.vram)
            val = abi::le32_to_cpu(pixels[(b.mem.vram+off)/4]);
        else { error = "GL3 cb address"; return 0; }
        if (u.abs) val &= 0x7fffffff;
        return u.neg ? val ^ 0x80000000 : val;
    }

    void put(unsigned n, unsigned a, unsigned b) {
        if (n >= (m.stage == Stage::kVertex ? 1024u : 7168u)) { error = "GL3 code size"; return; }
        code[2*n] = abi::cpu_to_le32(a);
        code[2*n+1] = abi::cpu_to_le32(b);
    }
    void flow(unsigned a, unsigned b) {
        if (cf >= 256) { error = "GL3 CF size"; return; }
        put(cf++, a, b);
    }
    void flush() {
        if (at != start) flow(start, barrier | (8u << 26) | ((at - start - 1) << 18));
        start = at;
    }
    unsigned reg(File f, unsigned i) {
        if (f == File::kInput && i < m.inputs.size()) return 1 + i;
        if (f == File::kOutput && i < m.outputs.size()) return output + i;
        if (f == File::kTemp && i < m.temps) return temp + i;
        error = "GL3 register";
        return 0;
    }
    Operand source(const Src& s, unsigned lane) {
        const unsigned k = swz_comp(s.swizzle, lane);
        if (s.rel != kNoRel) { error = "GL3 relative"; return {}; }
        if (s.file == File::kNone) return {};
        unsigned val = 0;
        if (s.file == File::kImm) {
            if (s.index >= m.imm.size()/4) { error = "GL3 immediate"; return {}; }
            val = m.imm[s.index*4+k];
        } else if (s.file == File::kConst) {
            if (s.buf >= gpu::pipe::kMaxCbufs || s.index > UINT32_MAX / 16) {
                error = "GL3 binding";
                return {};
            }
            ShaderCache::Uniform u{s.index*16 + k*4, uint8_t(s.buf), uint8_t(m.stage == Stage::kFragment), s.neg, s.abs};
            // Preserve the literal even for zero and one. Otherwise a
            // different value would require changing the clause length.
            return {literal, 0, uniform(u), false, false, u};
        } else return {reg(s.file, s.index), k, 0, s.neg, s.abs};
        if (s.abs) val &= 0x7fffffff;
        if (s.neg) val ^= 0x80000000;
        if (!val) return {};
        if (val == 0x3f800000) return {249};
        return {literal, 0, val};
    }
    void lane_op(unsigned op, unsigned dst, unsigned lane, Operand a, Operand b, bool sat, bool last) {
        const unsigned src = a.reg | (a.ch << 10) | (unsigned(a.neg) << 12) |
                             (b.reg << 13) | (b.ch << 23) | (unsigned(b.neg) << 25);
        const unsigned out = unsigned(a.abs) | (unsigned(b.abs) << 1) | (1u << 4) |
                             (op << 7) | (dst << 21) | (lane << 29) | (unsigned(sat) << 31);
        put(at++, (last ? barrier : 0) | src, out);
    }

    // Evergreen reads each GPR operand in a separate cycle. The four
    // component slots can therefore share one OP2 group for a vector
    // instruction with one register per source, including swizzles.
    bool vector_op(const Inst& ins, unsigned dst) {
        unsigned op;
        switch (ins.op) {
        case Op::kMov: op = mov; break;
        case Op::kAdd: op = 0; break;
        case Op::kMad:
        case Op::kMul: op = 2; break;
        case Op::kMin: op = 4; break;
        case Op::kMax: op = 3; break;
        default: return false;
        }
        const unsigned mask = ins.dst.mask;
        if (!(mask & (mask - 1))) return false;
        if (ins.op == Op::kMad) {
            // Keep the product separately rounded, even for precise shaders.
            // The addend can alias any destination lane until the second group.
            if (!group(2, work+1, mask, false, ins.src[0], ins.src[1])) return false;
            return group(0, dst, mask, ins.dst.sat, {}, ins.src[2], true);
        }
        return group(op, dst, mask, ins.dst.sat, ins.src[0], ins.src[1]);
    }

    bool group(unsigned op, unsigned dst, unsigned mask, bool sat, const Src& a, const Src& b, bool product = false) {
        Operand args[4][2], literals[4];
        unsigned count = 0, slots = 0;
        for (unsigned j = 0; j < 4; ++j) {
            if (!(mask & (1u << j))) continue;
            ++slots;
            for (unsigned k = 0; k < (op == mov ? 1u : 2u); ++k) {
                auto& v = args[j][k];
                v = !k && product ? Operand{work+1, j} : source(k ? b : a, j);
                if (v.reg != literal) continue;
                if (count == 4) return false;
                v.ch = count;
                literals[count++] = v;
            }
        }
        if (at - start + slots + (count + 1)/2 > 128) flush();
        for (unsigned j = 0; j < 4; ++j)
            if (mask & (1u << j)) lane_op(op, dst, j, args[j][0], args[j][1], sat, --slots == 0);
        if (entry) {
            const unsigned base = (m.stage == Stage::kFragment ? 2048 : 0) + at*2;
            for (unsigned i = 0; i < count; ++i)
                if (literals[i].uniform.slot != 0xff) entry->patch(literals[i].uniform, base + i);
        }
        for (unsigned i = 0; i < count; i += 2) put(at++, literals[i].bits, literals[i+1].bits);
        return true;
    }

    // One scalar per group avoids nontrivial read-port conflicts with
    // arbitrary IR source swizzles. A literal pair belongs to its group.
    void alu(unsigned op, unsigned dst, unsigned lane, Operand a, Operand b = {}, bool sat = false) {
        if (at-start > 126) flush();
        const bool lit = a.reg == literal || b.reg == literal;
        if (b.reg == literal && a.reg == literal) b.ch = 1;
        lane_op(op, dst, lane, a, b, sat, true);
        if (lit) {
            if (entry) {
                const unsigned word = (m.stage == Stage::kFragment ? 2048 : 0) + at*2;
                if (a.uniform.slot != 0xff) entry->patch(a.uniform, word);
                if (b.uniform.slot != 0xff) entry->patch(b.uniform, word + b.ch);
            }
            put(at++, a.reg == literal ? a.bits : b.bits, b.ch ? b.bits : 0);
        }
    }
    void fetch() {
        const unsigned n = m.inputs.size();
        constexpr unsigned fmt = (xyzw << 9) | (35u << 22) | (2u << 28) | (1u << 30);
        flow(at, barrier | (2u << 22) | ((n-1) << 10));
        for (unsigned i = 0; i < n; ++i) {
            put(at++, 15u << 26, fmt | (1+i));
            put(at++, (1u << 19) | i*16, 0);
        }
        start = at;
    }
    void interpolate() {
        for (unsigned i = 0; i < m.inputs.size(); ++i) {
            if (m.inputs[i].interp == Interp::kFlat) {
                // INTERP_LOAD_P0 returns the provoking vertex's unmodified bits.
                for (unsigned j = 0; j < 4; ++j) alu(0xe0, i+1, j, {448+i, j});
                continue;
            }
            interpolate_pair(code+at*2, true, i, i+1);
            interpolate_pair(code+at*2+8, false, i, i+1);
            at += 8;
        }
    }
    void texture_fetch(const Inst& ins, unsigned src, unsigned dst) {
        if (m.stage != Stage::kFragment || ins.target != TexTarget::k2D || ins.unit >= gpu::pipe::kMaxUnits ||
            ins.offset[0] || ins.offset[1] || ins.offset[2]) { error = "GL3 texture"; return; }
        const unsigned u = ins.unit;
        put(at++, 0x10 | (u << 8) | (src << 16), dst | (xyzw << 9) | (0xfu << 28));
        put(at++, (u << 15) | (1u << 23) | (4u << 26) | (5u << 29), 0);
    }
    void texture_clause(unsigned n) {
        flush();
        at = (at+1)&~1u;
        flow(at, barrier | (1u << 22) | ((n-1) << 10));
    }
    // Only hoist reads of unchanged interpolants across straight-line math.
    // Consume all results before branch predicates reuse work+3 and above.
    unsigned pending = 0, next_sample = 0;
    void prefetch() {
        const Inst* reads[8];
        for (const auto& x : m.code) {
            if (x.dst.file == File::kInput) break;
            if (x.op == Op::kMov || x.op == Op::kMul || x.op == Op::kAdd || x.op == Op::kMad) continue;
            const auto& src = x.src[0];
            if (x.op != Op::kTex || src.file != File::kInput || src.rel != kNoRel ||
                src.neg || src.abs || swz_comp(src.swizzle, 0) || swz_comp(src.swizzle, 1) != 1 ||
                work+3+pending >= 93) break;
            reads[pending++] = &x;
            if (pending == 8) break;
        }
        if (!pending) return;
        gprs = work+3+pending;
        texture_clause(pending);
        for (unsigned i = 0; i < pending; ++i)
            texture_fetch(*reads[i], reg(File::kInput, reads[i]->src[0].index), work+3+i);
        start = at;
    }
    void sample(const Inst& ins) {
        for (unsigned i = 0; i < 2; ++i) alu(mov, work+1, i, source(ins.src[0], i));
        texture_clause(1);
        texture_fetch(ins, work+1, work);
        start = at;
    }
    // Select between two GPR channels using a bitwise zero comparison.
    void select(unsigned dst, unsigned j, unsigned cond, unsigned yes, unsigned no) {
        if (at-start == 128) flush();
        put(at++, barrier | cond | (no << 13) | (j << 23),
            yes | (j << 10) | (0x1cu << 13) | (dst << 21) | (j << 29));
    }
    // Scalar groups execute in lane order. A source swizzle reading an
    // earlier written lane (r.xy = r.yx, for example) needs a temporary.
    static bool lane_hazard(const Inst& ins) {
        for (const auto& src : ins.src) {
            if (src.file != ins.dst.file || src.index != ins.dst.index) continue;
            for (unsigned i = 1; i < 4; ++i) {
                if (!(ins.dst.mask & (1u << i))) continue;
                const auto lane = swz_comp(src.swizzle, i);
                if (lane < i && (ins.dst.mask & (1u << lane))) return true;
            }
        }
        return false;
    }
    void instruction(const Inst& ins) {
        const auto op = ins.op;
        if (op == Op::kNop) return;
        if (ins.dst.rel != kNoRel) { error = "GL3 relative dst"; return; }
        if (op == Op::kKill) {
            if (m.stage != Stage::kFragment || m.early_depth) { error = "GL3 discard"; return; }
            Operand test = ins.src[0].file == File::kNone ? Operand{249} : source(ins.src[0], 0);
            if (depth) {
                if (ins.src[0].file == File::kNone) test = {work+2+depth};
                else {
                    alu(0x3d, work, 0, test);
                    alu(0x30, work, 0, {work}, {work+2+depth});
                    test = {work};
                }
            }
            alu(0x49, work, 0, test);
            flush();
            kill = true;
            return;
        }
        if (op == Op::kIf || op == Op::kElse || op == Op::kEndIf) {
            // Lower pure structured branches to conditional register writes.
            // Texture derivatives inside divergent control flow are undefined.
            if (op == Op::kIf) {
                ++depth;
                if (depth > 8 || work+3+depth > (m.stage == Stage::kVertex ? 46u : 93u)) {
                    error = "GL3 branch depth"; return;
                }
                if (work+3+depth > gprs) gprs = work+3+depth;
                alu(0x3d, work+2+depth, 0, source(ins.src[0], 0));
            } else if (!depth) { error = "GL3 branch"; return; }
            else if (op == Op::kEndIf) { --depth; return; }
            else alu(0x33, work+2+depth, 0, {work+2+depth});
            if (depth > 1) alu(0x30, work+2+depth, 0, {work+2+depth}, {work+1+depth});
            return;
        }
        if (ins.dst.file == File::kNone) { error = op_info(op).name; return; }
        unsigned dst = reg(ins.dst.file, ins.dst.index);
        if (vector_op(ins, depth ? work : dst)) {
            if (depth) {
                for (unsigned j = 0; j < 4; ++j)
                    if (ins.dst.mask & (1u << j)) select(dst, j, work+2+depth, work, dst);
            }
            return;
        }
        if (op == Op::kTex && next_sample < pending) {
            unsigned slots = __builtin_popcount(unsigned(ins.dst.mask));
            if (at-start+slots > 128) flush();
            for (unsigned j = 0; j < 4; ++j)
                if (ins.dst.mask & (1u << j))
                    lane_op(mov, dst, j, {work+3+next_sample, j}, {}, ins.dst.sat, --slots == 0);
            ++next_sample;
            return;
        }
        if (op == Op::kTex) sample(ins);
        const unsigned dot = op == Op::kDp2 ? 2 : op == Op::kDp3 ? 3 : op == Op::kDp4 ? 4 : 0;
        if (dot) {
            // Only the products are independent. Keep the original left-to-right
            // accumulation, including the rounding after every multiply and add.
            if (!group(2, work, (1u << dot) - 1, false, ins.src[0], ins.src[1])) {
                for (unsigned j = 0; j < dot; ++j)
                    alu(2, work, j, source(ins.src[0], j), source(ins.src[1], j));
            }
            for (unsigned j = 1; j < dot; ++j) alu(0, work, 0, {work}, {work, j});
        }
        const bool direct = !dot && op != Op::kTex && !depth && !ins.dst.sat && !lane_hazard(ins);
        const unsigned result = direct ? dst : work;
        for (unsigned j = 0; j < 4 && !dot && op != Op::kTex; ++j) {
            if (!(ins.dst.mask & (1u << j))) continue;
            Operand a = source(ins.src[0], j), b = source(ins.src[1], j);
            unsigned hw;
            switch (op) {
            case Op::kMov: hw = mov; break;
            case Op::kAdd: hw = 0; break;
            case Op::kMul: hw = 2; break;
            case Op::kMin: hw = 4; break;
            case Op::kMax: hw = 3; break;
            case Op::kFract: hw = 0x10; break;
            case Op::kTrunc: hw = 0x11; break;
            case Op::kCeil: hw = 0x12; break;
            case Op::kRound: hw = 0x13; break;
            case Op::kFloor: hw = 0x14; break;
            case Op::kRcp: hw = 0x86; break;
            case Op::kSqrt: hw = 0x8a; break;
            case Op::kRsq: hw = 0x89; break;
            case Op::kLog2: hw = 0x83; break;
            case Op::kExp2: hw = 0x81; break;
            case Op::kSeq: hw = 0x0c; break;
            case Op::kSgt: hw = 0x0d; break;
            case Op::kSge: hw = 0x0e; break;
            case Op::kSne: hw = 0x0f; break;
            case Op::kSlt: alu(0x0d, result, j, b, a); continue;
            case Op::kSle: alu(0x0e, result, j, b, a); continue;
            case Op::kIShr: hw = 0x15; break;
            case Op::kUShr: hw = 0x16; break;
            case Op::kShl: hw = 0x17; break;
            case Op::kAnd: hw = 0x30; break;
            case Op::kOr: hw = 0x31; break;
            case Op::kXor: hw = 0x32; break;
            case Op::kNot: hw = 0x33; break;
            case Op::kIMul: hw = 0x8f; break;
            case Op::kIAdd: hw = 0x34; break;
            case Op::kISub: hw = 0x35; break;
            case Op::kIEq: hw = 0x3a; break;
            case Op::kIGe: hw = 0x3c; break;
            case Op::kINe: hw = 0x3d; break;
            case Op::kUGe: hw = 0x3f; break;
            case Op::kILt: alu(0x3b, result, j, b, a); continue;
            case Op::kULt: alu(0x3e, result, j, b, a); continue;
            case Op::kI2F: hw = 0x9b; break;
            case Op::kU2F: hw = 0x9c; break;
            case Op::kSel:
                alu(mov, work+1, 0, a);
                alu(mov, work+2, j, b);
                alu(mov, work, j, source(ins.src[2], j));
                select(result, j, work+1, work+2, work);
                continue;
            case Op::kDiv:
                alu(0x86, work+1, j, b);
                b = {work+1, j};
                hw = 2;
                break;
            case Op::kMad:
                alu(2, work+1, j, a, b);
                a = {work+1, j};
                b = source(ins.src[2], j);
                hw = 0;
                break;
            case Op::kSin:
            case Op::kCos:
                // Evergreen expects turns in [-0.5, 0.5], GLSL uses radians.
                alu(2, work+1, j, a, {literal, 0, 0x3e22f983});
                alu(0, work+1, j, {work+1, j}, {252});
                alu(0x10, work+1, j, {work+1, j});
                alu(0, work+1, j, {work+1, j}, {252, 0, 0, true});
                a = {work+1, j};
                b = {};
                hw = op == Op::kSin ? 0x8d : 0x8e;
                break;
            case Op::kPow:
                alu(0x83, work+1, j, a);
                alu(2, work+1, j, {work+1, j}, b);
                a = {work+1, j};
                b = {};
                hw = 0x81;
                break;
            default: error = op_info(op).name; return;
            }
            alu(hw, result, j, a, b);
        }
        if (direct) return;
        // Delay writes until every source lane has been read (e.g. r0.xy = r0.yx).
        for (unsigned j = 0; j < 4; ++j)
            if (ins.dst.mask & (1u << j)) {
                if (depth && !dot && !ins.dst.sat) select(dst, j, work+2+depth, work, dst);
                else {
                    alu(mov, depth ? work+1 : dst, j, {work, dot ? 0u : j}, {}, ins.dst.sat);
                    if (depth) select(dst, j, work+2+depth, work+1, dst);
                }
            }
    }
    // Specialize canonical zero-based uint loops to the bound uniform. The
    // loop counter also turns constant-buffer array indices into checked
    // literals. All varying-dependent control and arithmetic remains on GPU.
    bool counted_loop(unsigned& pc) {
        const auto& code = m.code;
        if (pc < 2 || pc+11 >= code.size()) return false;
        const Inst* h = &code[pc];
        constexpr Op header[] = {Op::kLoop, Op::kIf, Op::kElse, Op::kIAdd, Op::kEndIf,
                                 Op::kMov, Op::kULt, Op::kIf, Op::kElse, Op::kBreak, Op::kEndIf};
        for (unsigned j = 0; j < 11; ++j) if (h[j].op != header[j]) return false;
        auto plain = [](const Src& x) { return !x.neg && !x.abs && x.rel == kNoRel; };
        auto read = [&](const Src& x, unsigned id) {
            return plain(x) && x.file == File::kTemp && x.index == id && !swz_comp(x.swizzle, 0);
        };
        auto imm = [&](const Src& x, unsigned val) {
            return plain(x) && x.file == File::kImm && x.index < m.imm.size()/4 &&
                   m.imm[4*x.index+swz_comp(x.swizzle, 0)] == val;
        };
        auto writes = [](const Dst& x) {
            return x.file == File::kTemp && x.mask == 1 && x.rel == kNoRel && !x.sat;
        };
        const unsigned id = h[3].dst.index, first = h[5].dst.index, cmp = h[6].dst.index;
        if (id == first || id == cmp || first == cmp || h[-2].op != Op::kMov || h[-1].op != Op::kMov ||
            !writes(h[-2].dst) || !writes(h[-1].dst) || !writes(h[3].dst) || !writes(h[5].dst) || !writes(h[6].dst) ||
            h[-2].dst.index != id || h[-1].dst.index != first || !imm(h[-2].src[0], 0) ||
            !(imm(h[-1].src[0], UINT32_MAX) || imm(h[-1].src[0], 1)) || !read(h[1].src[0], first) ||
            !read(h[3].src[0], id) || !imm(h[3].src[1], 1) || !imm(h[5].src[0], 0) ||
            !read(h[6].src[0], id) || !read(h[7].src[0], cmp) || !plain(h[6].src[1]) ||
            h[6].src[1].file != File::kConst) return false;
        const auto bound = source(h[6].src[1], 0);
        if (error || (bound.reg != zero && bound.reg != literal) || bound.bits > 32) return false;
        if (entry) entry->guard(bound.uniform, bound.bits);
        unsigned last = 11;
        for (; pc+last < code.size() && h[last].op != Op::kEndLoop; ++last) {
            const auto& x = h[last];
            if (x.dst.file == File::kTemp && (x.dst.mask & 1) && (x.dst.index == id || x.dst.index == first)) return false;
            if (x.op == Op::kLoop || x.op == Op::kBreak || x.op == Op::kElse) return false;
            // Only a top-level if (condition) continue; can be flattened
            // by guarding all subsequent writes in this iteration.
            if ((x.op == Op::kIf && (pc+last+1 >= code.size() || h[last+1].op != Op::kCont)) ||
                (x.op == Op::kCont && (h[last-1].op != Op::kIf || pc+last+1 >= code.size() ||
                                      h[last+1].op != Op::kEndIf)) ||
                (x.op == Op::kEndIf && h[last-1].op != Op::kCont)) return false;
        }
        if (pc+last >= code.size() || last > 128) return false;
        const unsigned outer = depth;
        for (unsigned iter = 0; iter <= bound.bits; ++iter) {
            // First increment is skipped. Retain the final counter and
            // comparison for any subsequent uses in the enclosing shader.
            if (iter) instruction(h[3]);
            instruction(h[5]);
            instruction(h[6]);
            if (iter == bound.bits) break;
            for (unsigned j = 11; j < last; ++j) {
                if (error) return false;
                Inst x = h[j];
                if (x.op == Op::kIf && j+2 < last && h[j+1].op == Op::kCont && h[j+2].op == Op::kEndIf) {
                    instruction(x);
                    Inst invert{};
                    invert.op = Op::kElse;
                    instruction(invert);
                    j += 2;
                    continue;
                }
                for (auto& src : x.src) {
                    if (src.rel == kNoRel) continue;
                    const auto& addr = h[j-1];
                    if (src.file != File::kConst || src.rel_comp || addr.op != Op::kIMul ||
                        !writes(addr.dst) || src.rel != addr.dst.index || !read(addr.src[0], id) ||
                        addr.src[1].file != File::kImm || !plain(addr.src[1])) return false;
                    const auto stride = source(addr.src[1], 0);
                    if (error || stride.reg != literal || !stride.bits ||
                        iter > (UINT32_MAX-src.index)/stride.bits) return false;
                    src.index += iter*stride.bits;
                    src.rel = kNoRel;
                }
                instruction(x);
            }
            depth = outer;
        }
        pc += last;
        return true;
    }
    const char* compile() {
        if (m.temps > 80 || gprs > (m.stage == Stage::kVertex ? 46u : 93u)) return "GL3 GPR limit";
        if (m.stage == Stage::kVertex) fetch();
        else { interpolate(); prefetch(); }
        for (unsigned i = 0; i < m.code.size(); ++i) {
            const auto& ins = m.code[i];
            if (ins.op == Op::kRet && i+1 == m.code.size()) break;
            if (ins.op == Op::kLoop) {
                if (!counted_loop(i)) return error ? error : "GL3 loop";
            } else instruction(ins);
            if (error) return error;
        }
        if (depth) return "GL3 branch";
        flush();
        return error;
    }
};
} // namespace fb::juniper::vliw

namespace fb::juniper {

// cpu/gpu address the same private 64 KiB reservation. Input records are
// tightly packed vec4s in VS input order. Bind resources before this call.
template<class Cmd>
const char* programmable(Cmd& c, volatile uint32_t* cpu, uint64_t gpu, uint64_t vb_mc,
                         uint32_t vertex_count, const gpu::pipe::State& st, ShaderCache* cache = nullptr) {
    using namespace vliw;
    if (!st.vs_ir || !st.fs_ir || st.gs_ir || st.tcs_ir || st.tes_ir || (gpu & 255)) return "GL3 stages";
    const auto& vs = *st.vs_ir;
    const auto& ps = *st.fs_ir;
    if (vs.stage != Stage::kVertex || ps.stage != Stage::kFragment ||
        !vs.inputs.size() || vs.inputs.size() > 8 || !vertex_count || ps.inputs.size() > 8 ||
        ps.outputs.size() != 1 || ps.outputs[0].sem != Sem::kColor || ps.outputs[0].index) return "GL3 interface";
    StageCode vertex{cpu, vs, st.cb[0], c.d.pixels, c.d.vram_bytes, c.d.vram_heap_start};
    StageCode fragment{cpu+2048, ps, st.cb[1], c.d.pixels, c.d.vram_bytes, c.d.vram_heap_start};
    ShaderCache::Entry* binary = nullptr;
    StageCode* stages[] = {&vertex, &fragment};
    // Cache before export linkage. Point size, sprite origin and all other
    // dynamic state are emitted afresh, including on a cache hit.
    if (cache) {
        for (auto& e : cache->entries) {
            if (e.vs != &vs || e.ps != &ps) continue;
            unsigned j = 0;
            for (; j < e.nguards; ++j) {
                const auto& g = e.guards[j];
                auto& stage = *stages[g.src.stage];
                const auto count = stage.uniform(g.src);
                if (stage.error) return stage.error;
                if (count != g.bound) break;
            }
            if (j != e.nguards) continue;
            for (unsigned i = 0; i < e.npatches; ++i) {
                const auto& p = e.patches[i];
                auto& stage = *stages[p.src.stage];
                e.code[p.word] = abi::cpu_to_le32(stage.uniform(p.src));
                if (stage.error) return stage.error;
            }
            binary = &e;
            ++cache->hits;
            break;
        }
    }
    const bool hit = binary != nullptr;
    if (cache && !hit) binary = &cache->reserve();
    for (unsigned i = 0; i < 2; ++i) {
        auto& s = *stages[i];
        if (binary) {
            s.entry = binary;
            s.code = binary->code + 2048*i;
        }
        if (hit) {
            const auto& saved = binary->stage[i];
            s.cf = saved.cf;
            s.at = saved.at;
            s.gprs = saved.gprs;
            s.kill = saved.kill;
        } else {
            if (auto e = s.compile()) return e;
            if (binary) binary->stage[i] = {s.cf, s.at, s.gprs, s.kill};
        }
    }
    unsigned pos = 0, size = 0;
    for (unsigned i = 0; i < vs.outputs.size(); ++i)
        if (vs.outputs[i].sem == Sem::kPosition) pos = vertex.output + i;
        else if (vs.outputs[i].sem == Sem::kPointSize && (st.rs.flags & abi::kPipeRsProgPointSize))
            size = vertex.output + i;
    if (!pos) return "GL3 position";
    vertex.flow(60 | (1u << 13) | (pos << 15), barrier | (size ? 0x53u << 22 : done) | xyzw);
    if (size) vertex.flow(61 | (1u << 13) | (size << 15), barrier | done | (7u << 3) | (7u << 6) | (7u << 9));
    const unsigned n = ps.inputs.size() ? unsigned(ps.inputs.size()) : 1;
    for (unsigned i = 0; i < n; ++i) {
        unsigned r = pos;
        if (i < ps.inputs.size() && ps.inputs[i].sem != Sem::kPointCoord) {
            const auto& in = ps.inputs[i];
            if (in.interp == Interp::kNoPerspective || in.centroid || in.sample) return "GL3 interpolation";
            r = 0;
            for (unsigned j = 0; j < vs.outputs.size(); ++j)
                if (vs.outputs[j].sem == in.sem && vs.outputs[j].index == in.index) r = vertex.output + j;
            if (!r) return "GL3 varying";
        }
        vertex.flow(i | (2u << 13) | (r << 15), (i+1 == n ? done | end : 0x53u << 22) | xyzw);
    }
    fragment.flow((1u << 30) | (fragment.output << 15), barrier | done | end | xyzw);
    if (vertex.error || fragment.error) return "GL3 exports";
    if (binary) {
        if (binary->reusable) {
            binary->vs = &vs;
            binary->ps = &ps;
        }
        // Include exports without changing the saved pre-link CF counts.
        binary->upload(cpu, vertex.cf, fragment.cf);
    }
    if (fragment.kill) {
        c.set(0x2800c, 0x2a | (1u << 6)); // force shader depth ordering
        c.set(0x2880c, 1u << 6); // KILL_ENABLE, late depth
    }
    c.set(0x2885c, uint32_t(gpu >> 8));
    c.set(0x28860, vertex.gprs);
    c.set(0x28864, 0);
    c.set(0x28840, uint32_t((gpu + 8192) >> 8));
    c.set(0x28844, fragment.gprs);
    c.set(0x28848, 0);
    c.set(0x2884c, 2);
    // PA_SU point radii use unsigned 12.4 fixed point. POS1.x
    // supplies the diameter when GL_PROGRAM_POINT_SIZE is enabled.
    const float diameter = st.rs.point_size;
    const unsigned radius = !(diameter > 1) ? 8 : diameter >= 256 ? 2048 : unsigned(diameter * 8);
    c.set(0x28a00, radius | (radius << 16));
    c.set(0x28a04, 8 | (2048u << 16));
    c.set(0x2881c, size ? (1u << 16) | (1u << 21) : 0);
    c.set(0x2861c, 0x03020100);
    c.set(0x28620, 0x07060504);
    unsigned interp = 1;
    for (unsigned i = 0; i < n; ++i) {
        const bool flat = i < ps.inputs.size() && ps.inputs[i].interp == Interp::kFlat;
        const bool sprite = i < ps.inputs.size() && ps.inputs[i].sem == Sem::kPointCoord;
        if (sprite) {
            interp |= (1u << 1) | (2u << 2) | (3u << 5) | (1u << 11);
            if (st.rs.flags & abi::kPipeRsPointSpriteLowerLeft) interp |= 1u << 14;
        }
        c.set(0x28644 + i*4, (flat ? 0x500 : 0x100) | i | (unsigned(sprite) << 17));
    }
    c.set(0x286c4, (n-1) << 1);
    c.set(0x286cc, (1u << 28) | n);
    for (unsigned i = 0; i < 6; ++i) c.set(0x286d0 + i*4, i == 1 ? interp : unsigned(i == 4));
    const unsigned stride = unsigned(vs.inputs.size())*16;
    if (vertex_count > UINT32_MAX / stride) return "GL3 VB size";
    const uint32_t resource[] = {
        uint32_t(vb_mc), vertex_count * stride - 1, uint32_t(vb_mc >> 32) | (stride << 8),
        xyzw << 3, 0, 0, 0, 3u << 30,
    };
    c.resource(176, resource);
    return nullptr;
}

} // namespace fb::juniper
