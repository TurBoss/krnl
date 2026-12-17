// Intel EU flow control: structured blocks, HALT and label branches resolved to the targets each generation expects
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen.h"

namespace fb::xe::eu {

namespace {

constexpr int32_t kInstBytes = 16;
constexpr uint32_t kNone = ~0u;
constexpr const char* kNoMemory = "out of memory";

struct Flow {
    gpu::Vec<Inst>& p;
    const Gen& g;
    gpu::Vec<int32_t> at;             // byte offset of each instruction; pseudo instructions take no space
    gpu::Vec<uint32_t> other;         // IF -> ELSE, ENDIF -> IF, DO <-> WHILE
    gpu::Vec<uint32_t> loop, depth;   // BREAK / CONT -> WHILE and IFs open inside the loop
    gpu::Vec<int32_t> scope_end;      // byte offset where channels of the enclosing block may resume, or -1
    gpu::Vec<int32_t> labels;         // label id -> byte offset, or -1
    uint32_t halt = kNone;            // last HALT: halted channels resume after it

    const char* match();
    const char* place_labels();
    const char* scopes();
    const char* targets();
};

// Pairs IF/ELSE/ENDIF and DO/WHILE and assigns BREAK / CONT to their loop.
const char* Flow::match() {
    const uint32_t n = static_cast<uint32_t>(p.size());
    if (!at.resize(n + 1) || !other.resize(n) || !loop.resize(n) || !depth.resize(n)) return kNoMemory;
    int32_t pos = 0;
    for (uint32_t k = 0; k < n; ++k) {
        at[k] = pos, other[k] = kNone, loop[k] = kNone;
        if (!is_pseudo(p[k].op, g)) pos += kInstBytes;
        if (p[k].op == Op::kHalt) halt = k;
    }
    at[n] = pos;
    gpu::Vec<uint32_t> open, jumps;
    for (uint32_t k = 0; k < n; ++k) {
        const Op op = p[k].op;
        const uint32_t top = open.empty() ? kNone : open.back();
        if (op == Op::kIf || op == Op::kIff || op == Op::kDo) {
            if (!open.push(k)) return kNoMemory;
        } else if (op == Op::kElse) {
            if (top == kNone || p[top].op == Op::kDo || other[top] != kNone) return "ELSE without IF";
            other[top] = k;
        } else if (op == Op::kEndif) {
            if (top == kNone || p[top].op == Op::kDo) return "ENDIF without IF";
            p[k].exec = p[top].exec;
            if (other[top] != kNone) p[other[top]].exec = p[top].exec;
            other[k] = top;
            open.pop();
        } else if (op == Op::kWhile) {
            if (top == kNone || p[top].op != Op::kDo) return "WHILE without DO";
            other[k] = top, other[top] = k;
            open.pop();
            for (uint32_t j = 0; j < jumps.size(); ++j)
                if (jumps[j] > top && loop[jumps[j]] == kNone) loop[jumps[j]] = k;
        } else if (op == Op::kBreak || op == Op::kCont) {
            uint32_t d = 0, o = static_cast<uint32_t>(open.size());
            while (o && p[open[o - 1]].op != Op::kDo) --o, ++d;
            if (!o) return "BREAK/CONT outside a loop";
            depth[k] = d;
            if (!jumps.push(k)) return kNoMemory;
        }
    }
    return open.empty() ? nullptr : "unterminated IF or DO";
}

const char* Flow::place_labels() {
    for (uint32_t k = 0; k < p.size(); ++k) {
        if (p[k].op != Op::kLabel) continue;
        if (p[k].label < 0) return "label without an id";
        while (labels.size() <= static_cast<uint32_t>(p[k].label))
            if (!labels.push(-1)) return kNoMemory;
        if (labels[p[k].label] >= 0) return "label defined twice";
        labels[p[k].label] = at[k];
    }
    return nullptr;
}

// Where execution continues once no channel is left: the ELSE, ENDIF or WHILE ending the innermost block, or a HALT
// on the same level before it.
const char* Flow::scopes() {
    const uint32_t n = static_cast<uint32_t>(p.size());
    if (!scope_end.resize(n)) return kNoMemory;
    gpu::Vec<int32_t> stk;
    if (!stk.push(-1)) return kNoMemory;
    for (uint32_t k = n; k-- > 0;) {
        const Op op = p[k].op;
        if (op == Op::kIf || op == Op::kIff) stk.pop();
        if (op == Op::kDo) { // not an instruction: a HALT in the loop is also next for what precedes the loop
            const int32_t next = stk.back();
            stk.pop();
            if (next != at[other[k]]) stk.back() = next;
        }
        scope_end[k] = stk.back();
        if (op == Op::kElse || op == Op::kHalt) stk.back() = at[k];
        if ((op == Op::kEndif || op == Op::kWhile) && !stk.push(at[k])) return kNoMemory;
    }
    return nullptr;
}

const char* Flow::targets() {
    const FlowModel m = g.flow;
    for (uint32_t k = 0; k < p.size(); ++k) {
        Inst& i = p[k];
        const int32_t here = at[k];
        switch (i.op) {
        case Op::kEndif: {
            const uint32_t f = other[k], e = other[f];
            Inst& open = p[f];
            const int32_t resume = scope_end[k];
            if (m == FlowModel::kGfx4) {
                i.jip = 0, i.pop = 1, i.thread_ctrl = 2;
                if (e == kNone) {
                    open.op = Op::kIff, open.jip = here + kInstBytes - at[f], open.pop = 0;
                } else {
                    open.jip = at[e] - at[f], open.pop = 0;
                    p[e].jip = here + kInstBytes - at[e], p[e].pop = 1, p[e].thread_ctrl = 2;
                }
                open.thread_ctrl = 2;
                break;
            }
            i.jip = resume >= 0 ? resume - here : kInstBytes;
            open.uip = here - at[f];
            open.jip = e == kNone ? here - at[f] : at[e] + kInstBytes - at[f];
            if (e == kNone) break;
            p[e].jip = here - at[e];
            p[e].uip = m == FlowModel::kGfx7 ? 0 : here - at[e];
            // Wa_220160235: the ELSE joins at the NOP ahead of the ENDIF so that the ENDIF always executes.
            if (g.verx10 >= 80 && g.verx10 < 110) p[e].jip -= kInstBytes, p[e].branch_ctrl = true;
            break;
        }
        case Op::kWhile:
            i.jip = at[other[k]] - here;
            if (m == FlowModel::kGfx4) i.jip += kInstBytes, i.pop = 0; // past the DO
            break;
        case Op::kBreak:
        case Op::kCont: {
            const int32_t end = at[loop[k]] - here, past = i.op == Op::kBreak ? kInstBytes : 0;
            if (m == FlowModel::kGfx4) {
                i.jip = end + past, i.pop = static_cast<uint8_t>(depth[k]);
                break;
            }
            i.jip = scope_end[k] - here;
            i.uip = end + (m == FlowModel::kGfx6 ? past : 0);
            break;
        }
        case Op::kHalt:
            if (m == FlowModel::kGfx4) return "HALT is not supported on this generation";
            i.uip = at[halt] + kInstBytes - here;
            i.jip = scope_end[k] >= 0 ? scope_end[k] - here : i.uip;
            break;
        case Op::kJmpi: case Op::kBrd: case Op::kBrc: case Op::kCall: case Op::kGoto: case Op::kJoin: {
            if (i.src[0].is_grf()) break; // computed target
            for (uint32_t s = 0; s < (g.fmt(i.op) == Fmt::kBranch2 ? 2u : 1u); ++s) {
                const int32_t l = s && i.label2 >= 0 ? i.label2 : i.label;
                if (l < 0 || static_cast<uint32_t>(l) >= labels.size() || labels[l] < 0) return "branch to an undefined label";
                (s ? i.uip : i.jip) = labels[l] - here;
            }
            if (i.op == Op::kJmpi && m != FlowModel::kXe) i.jip -= kInstBytes; // relative to the next instruction
            break;
        }
        default: break;
        }
    }
    return nullptr;
}

// Jumps other than JMPI have 16 bits before Gfx8
bool too_far(const Inst& i, const Gen& g) {
    const int32_t reach = g.jump_unit * 32768;
    return g.verx10 < 80 && i.op != Op::kJmpi && (i.jip >= reach || i.uip >= reach || i.jip < -reach || i.uip < -reach);
}

} // namespace

const char* assemble(gpu::Vec<Inst>& p, gpu::Vec<uint32_t>& out, const Gen& g) {
    if (g.verx10 >= 80 && g.verx10 < 110) { // join point of Wa_220160235
        gpu::Vec<Inst> q;
        gpu::Vec<bool> has_else;
        for (size_t k = 0; k < p.size(); ++k) {
            if (p[k].op == Op::kIf && !has_else.push(false)) return kNoMemory;
            if (p[k].op == Op::kElse && !has_else.empty()) has_else.back() = true;
            if (p[k].op == Op::kEndif && !has_else.empty()) {
                if (has_else.back() && !q.push(Inst{})) return kNoMemory;
                has_else.pop();
            }
            if (!q.push(p[k])) return kNoMemory;
        }
        p = static_cast<gpu::Vec<Inst>&&>(q);
    }
    Flow f{p, g, {}, {}, {}, {}, {}, {}};
    if (const char* e = f.match()) return e;
    if (const char* e = f.place_labels()) return e;
    if (const char* e = f.scopes()) return e;
    if (const char* e = f.targets()) return e;
    out.clear();
    if (!out.reserve(static_cast<size_t>(f.at[p.size()]) / 4)) return kNoMemory;
    for (size_t k = 0; k < p.size(); ++k) {
        if (is_pseudo(p[k].op, g)) continue;
        uint64_t q[2];
        const char* err = nullptr;
        if (!encode(p[k], q, &err, g)) return too_far(p[k], g) ? "branch or loop longer than a jump reaches" : err ? err : "encoding failed";
        for (uint64_t w : q) {
            out.push(static_cast<uint32_t>(w));
            out.push(static_cast<uint32_t>(w >> 32));
        }
    }
    return out.failed() ? kNoMemory : nullptr;
}

} // namespace fb::xe::eu
