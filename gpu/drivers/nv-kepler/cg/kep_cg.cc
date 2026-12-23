// Kepler (SM30 / SM35) code emission: texture handles and barriers, scheduling words and the compiler entry point
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-kepler/cg/kep_cg.h"
#include "drivers/nv-fermi/cg/lir.h"
#include "drivers/nv-kepler/cg/sm30.h"
#include "drivers/nv-kepler/cg/sm35.h"

namespace fb::kep {
namespace {

using gpu::Vec;
using nvf::Insn;
using nvf::kBadInsn;
using nvf::cg::Kind;
using nvf::cg::LInst;
using nvf::cg::Lir;

struct Item {
    Insn w;
    Kind kind;
    uint32_t target;   // label of a branch
    uint64_t rd, wr;   // GPRs read and written (whole register tuples)
    bool label_before; // a label (branch target or join point) precedes it
};

bool ends_block(Kind k) { return k == Kind::kBra || k == Kind::kSync || k == Kind::kBrk || k == Kind::kCont || k == Kind::kExit; }

unsigned unit(Insn w) { return unsigned(w & 7); }
unsigned opc(Insn w) { return unsigned(w >> 58); }

// Result latency in cycles (Mesa TargetNVC0::getLatency for GK104, NAK sm30_instr_latencies); textures wait at TEXBAR
unsigned latency(Insn w) {
    switch (unit(w)) {
    case 0: return opc(w) == 0x30 ? 15 : 9;                                // IPA
    case 2: return opc(w) == 0x04 ? 15 : 9;                                // IMUL32I
    case 3: return opc(w) == 0x14 ? 15 : opc(w) == 0x06 || (opc(w) == 0x12 && ((w >> 48) & 1)) ? 13 : 9;
    case 5: return 24;                                                     // memory loads, atomics, locks
    case 6: return cg::is_tex(w) ? 1 : opc(w) == 0x05 ? 9 : 24;            // LDC, attribute loads
    default: return 9;
    }
}

bool writes_pred(Insn w) {
    return (unit(w) == 0 && opc(w) == 0x08) || (unit(w) == 3 && opc(w) == 0x06) ||
           (unit(w) == 5 && (opc(w) & 0x3b) == 0x2a); // FSETP, ISETP, ld lock / st unlock
}
bool reads_pred(Insn w) {
    return ((w >> 10) & 7) != 7 || (unit(w) == 4 && opc(w) == 0x08) || (unit(w) == 3 && opc(w) == 0x06 && ((w >> 49) & 7) != 7);
}

uint64_t vreg_mask(const Lir& L, const Vec<uint8_t>& phys, uint32_t v) {
    return ((uint64_t{1} << L.vregs[v].size) - 1) << phys[v];
}

class Emitter {
public:
    Emitter(const Lir& L, const Vec<uint8_t>& phys, unsigned sm) : L_(L), phys_(phys), sm_(sm) {}
    const char* run(Vec<uint32_t>& out, uint32_t& insns);

private:
    const Lir& L_;
    const Vec<uint8_t>& phys_;
    unsigned sm_;
    Vec<Item> it_;
    Vec<uint32_t> lab_;  // label -> item index
    Vec<uint64_t> tex_;  // outstanding texture results in issue order
    bool label_ = false;

    bool put(Insn w, Kind k = Kind::kNormal, uint32_t target = 0, uint64_t rd = 0, uint64_t wr = 0) {
        const bool ok = it_.push({w, k, target, rd, wr, label_});
        label_ = false;
        return ok;
    }
    // TEXBAR until at most n texture results are outstanding
    bool wait(size_t n) {
        if (tex_.size() <= n) return true;
        const size_t drop = tex_.size() - n;
        for (size_t i = drop; i < tex_.size(); ++i) tex_[i - drop] = tex_[i];
        tex_.resize(n);
        return put(cg::texbar(static_cast<uint8_t>(n)));
    }
    const char* texbars();
    void schedule(Vec<uint8_t>& sched) const;
};

// Instructions with registers, texture handles and TEXBAR before the first access to a pending texture result
// (NVC0LegalizePostRA::insertTextureBarriers, here per block: all results are waited for at block ends)
const char* Emitter::texbars() {
    if (!lab_.resize(L_.labels)) return "out of memory";
    for (uint32_t& l : lab_) l = ~0u;
    for (const LInst& in : L_.code) {
        if (in.kind == Kind::kLabel) {
            if (!wait(0)) return "out of memory";
            lab_[in.target] = static_cast<uint32_t>(it_.size());
            label_ = true;
            continue;
        }
        Insn w = nvf::cg::with_regs(in, phys_);
        if (w == kBadInsn) return "internal: register out of range";
        uint64_t rd = 0, wr = 0;
        nvf::cg::for_uses(L_, in, [&](uint32_t v) { rd |= vreg_mask(L_, phys_, v); });
        nvf::cg::for_defs(in, [&](uint32_t v) { wr |= vreg_mask(L_, phys_, v); });
        const bool tex = cg::is_tex(w);
        if (tex) {
            const unsigned tic = unsigned(w >> 32) & 0xff, tsc = unsigned(w >> 40) & 0x1f;
            if (tic != tsc || tic >= kKepMaxTex) return "internal: texture unit without a handle";
            w = cg::tex_handle(w, kKepTexHandles / 4 + tic);
        }
        size_t need = tex_.size();
        for (size_t i = 0; i < tex_.size(); ++i)
            if (tex_[i] & (rd | wr)) need = tex_.size() - 1 - i;
        if (ends_block(in.kind)) need = 0;
        if (!wait(need)) return "out of memory";
        if (tex && tex_.size() >= 63 && !wait(62)) return "out of memory";
        if (!put(w, in.kind, in.target, rd, wr) || (tex && !tex_.push(wr))) return "out of memory";
    }
    if (label_ && !put(nvf::nop())) return "out of memory"; // a label at the end needs an instruction
    return it_.failed() ? "out of memory" : nullptr;
}

// Issue delays of a simple in-order model: the next instruction waits for its source registers and predicates,
// block ends wait for all results; the hardware re-checks hazards, so the model only has to be good, not exact
void Emitter::schedule(Vec<uint8_t>& sched) const {
    uint32_t ready[64] = {}, pready = 0, t = 0;
    bool after_ast = false;
    for (size_t i = 0; i < it_.size(); ++i) {
        const Item& x = it_[i];
        const unsigned lat = latency(x.w);
        for (unsigned r = 0; r < 64; ++r)
            if ((x.wr >> r) & 1) ready[r] = t + lat;
        if (writes_pred(x.w)) pready = t + lat;
        uint32_t until = t + 1;
        const bool last = i + 1 == it_.size() || ends_block(x.kind) || it_[i + 1].label_before;
        for (unsigned r = 0; r < 64; ++r)
            if (last || ((it_[i + 1].rd >> r) & 1)) until = ready[r] > until ? ready[r] : until;
        if ((last || reads_pred(it_[i + 1].w)) && pready > until) until = pready;
        unsigned d = until - t;
        if (x.kind == Kind::kExit && d < 15) d = 15;                     // NAK instr_exec_latency
        if (unit(x.w) == 5 && opc(x.w) == 0x38 && d < 16) d = 16;        // MEMBAR
        if (sm_ == 30 && (x.kind == Kind::kBrk || x.kind == Kind::kCont) && d < 5) d = 5;
        if (d > 32) d = 32;
        uint8_t s = cg::sched_wait(d, after_ast);
        if (unit(x.w) == 6 && opc(x.w) == 0x3c) s = cg::kSchedTexbar, d = 5;
        else if (x.kind == Kind::kSync) s = cg::kSchedJoin, d = 32;
        sched.push(s);
        after_ast = unit(x.w) == 6 && opc(x.w) == 0x02;
        t += d;
    }
}

const char* Emitter::run(Vec<uint32_t>& out, uint32_t& insns) {
    if (const char* e = texbars()) return e;
    Vec<uint8_t> sched;
    schedule(sched);
    const size_t n = it_.size(), groups = (n + cg::kGroup - 1) / cg::kGroup;
    if (sched.failed() || !out.reserve(out.size() + groups * 16)) return "out of memory";
    auto addr = [](size_t k) { return static_cast<uint32_t>(8 * (k + k / cg::kGroup + 1)); };
    for (size_t g = 0; g < groups; ++g) {
        uint8_t v[cg::kGroup];
        Insn w[cg::kGroup];
        for (unsigned j = 0; j < cg::kGroup; ++j) {
            const size_t k = g * cg::kGroup + j;
            v[j] = k < n ? sched[k] : cg::sched_wait(1, false);
            w[j] = k < n ? it_[k].w : nvf::nop();
            if (k < n && nvf::cg::has_target(it_[k].kind))
                w[j] = nvf::cg::with_rel(w[j], static_cast<int32_t>(addr(lab_[it_[k].target]) - (addr(k) + 8)));
            if (sm_ == 35) w[j] = cg::sm35_encode(w[j]);
            if (w[j] == kBadInsn) return "internal: instruction without an SM35 encoding";
        }
        const Insn s = sm_ == 35 ? cg::sched_sm35(v) : cg::sched_sm30(v);
        out.push(static_cast<uint32_t>(s)), out.push(static_cast<uint32_t>(s >> 32));
        for (const Insn x : w) out.push(static_cast<uint32_t>(x)), out.push(static_cast<uint32_t>(x >> 32));
    }
    insns = static_cast<uint32_t>(n);
    return out.failed() ? "out of memory" : nullptr;
}

} // namespace

bool kep_compile(const gpu::shader::Module& m, unsigned sm, const nvf::Sm20Options& o, nvf::Sm20Program& p, const char** err) {
    p = nvf::Sm20Program{};
    nvf::Sm20Options ko = o;
    ko.sm = static_cast<uint8_t>(sm), ko.img_global = true;
    Lir L;
    Vec<uint8_t> phys;
    const char* e = sm == 30 || sm == 35 ? nvf::cg::lower(m, ko, L, phys, p) : "unsupported shader model";
    if (!e) e = Emitter(L, phys, sm).run(p.code, p.insns);
    if (e) p.code.clear();
    if (err) *err = e;
    return !e;
}

} // namespace fb::kep
