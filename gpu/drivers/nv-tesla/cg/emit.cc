// G80 code emission: register / branch target fixups, relocation list and the compiler entry point
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-tesla/cg/lir.h"

namespace fb::nvt {

namespace cg {

const char* encode(const Lir& L, const Vec<uint8_t>& phys, Vec<uint32_t>& out, Vec<G80Reloc>& relocs, uint32_t& insns) {
    // Moves the allocator turned into register identities are dropped
    auto reg_of = [&](const Ref& r) { return r.v == kNoV ? 2u * g80::kRZ : 2u * (phys[r.v] + r.sub) + (r.half ? r.half - 1u : 0); };
    auto dropped = [&](const LInst& in) {
        return in.kind == Kind::kNormal && in.bits == g80::mov(0, 0) && !in.slot[0].half && !in.slot[1].half &&
               reg_of(in.slot[0]) == reg_of(in.slot[1]);
    };
    Vec<uint32_t> addr;
    if (!addr.resize(L.labels)) return "out of memory";
    uint32_t pc = 0;
    for (const LInst& in : L.code) {
        if (in.kind == Kind::kLabel) addr[in.target] = pc;
        else if (!dropped(in)) pc += 8;
    }
    if (pc > 0x1000000) return "program exceeds the 16 MiB code space";
    insns = pc / 8;
    for (const LInst& in : L.code) {
        if (in.kind == Kind::kLabel || dropped(in)) continue;
        Insn w = in.bits;
        for (unsigned s = 0; s < kSlots; ++s) {
            const Ref r = in.slot[s];
            if (r.v == kNoV) continue;
            const uint32_t p = phys[r.v] + r.sub;
            if (p >= g80::kMaxGpr) return "internal: register out of range";
            w |= Insn{r.half ? 2 * p + (r.half - 1u) : p} << kSlotPos[s];
        }
        // Absolute code addresses from the program start, relocated by the upload offset
        if (in.kind == Kind::kBra || in.kind == Kind::kJoinAt || in.kind == Kind::kPreBrk) {
            w = g80::with_target(w, addr[in.target]);
            if (!relocs.push(G80Reloc{static_cast<uint32_t>(out.size())})) return "out of memory";
        }
        if (!out.push(g80::lo(w)) || !out.push(g80::hi(w))) return "out of memory";
    }
    return nullptr;
}

} // namespace cg

bool g80_compile(const gpu::shader::Module& m, const G80Options& o, G80Program& p, const char** err) {
    auto fail = [&](const char* e) {
        if (err) *err = e;
        return false;
    };
    p = G80Program{};
    cg::Lir L;
    // G80 has no GS instancing: the invocations run in a loop
    gpu::shader::Module looped;
    const bool loop = m.stage == gpu::shader::Stage::kGeometry && m.gs_invocations > 1;
    const char* e = loop ? gpu::shader::lower_gs_invocations(m, looped) : nullptr;
    if (!e) e = cg::select(loop ? looped : m, o, L, p);
    cg::Vec<uint8_t> phys;
    if (!e) e = cg::allocate(L, o.max_gprs, phys, p.alloc_temp, p.spills);
    if (!e) {
        p.local_bytes = (L.local_bytes + 15) & ~15u;
        if (p.local_bytes > o.max_local_bytes) e = "local memory (temp arrays and spills) exceeds max_local_bytes";
    }
    if (!e) e = cg::encode(L, phys, p.code, p.relocs, p.insns);
    if (!e && m.stage == gpu::shader::Stage::kFragment && p.alloc_temp < p.result_count) p.alloc_temp = p.result_count;
    if (e) {
        p.code.clear();
        p.relocs.clear();
        return fail(e);
    }
    if (err) *err = nullptr;
    return true;
}

void g80_relocate(uint32_t* code, const G80Reloc* relocs, uint32_t n, uint32_t base) {
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t* w = code + relocs[i].word;
        const uint32_t a = g80::target_of(w[0], w[1]) + base;
        const g80::Insn x = g80::with_target(g80::W(w[0], w[1]), a);
        w[0] = g80::lo(x), w[1] = g80::hi(x);
    }
}

} // namespace fb::nvt
