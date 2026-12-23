// Host test: Kepler PGRAPH model with the FECS/GPCCS upload ports and the method interface of NVIDIA's ctxsw microcode
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

namespace sim {

inline bool Gpu::gr_class(uint32_t c) const {
    const bool b = cfg.chipset >= 0xf0;
    return c == 0x902d || c == (b ? 0xa197u : 0xa097u) || c == (b ? 0xa1c0u : 0xa0c0u) || c == (b ? 0xa140u : 0xa040u);
}

inline bool Gpu::gr_rd(uint32_t r, uint32_t& v) {
    const uint32_t ppcs = ppc_nr();
    if (r >= 0x500000 && r < 0x500000 + 32 * 0x8000) {
        const uint32_t g = (r - 0x500000) / 0x8000, o = (r - 0x500000) % 0x8000;
        const uint32_t t = g < cfg.tpcs.size() ? cfg.tpcs[g] : 0;
        if (o == 0x2608) return v = t, true;
        if (o >= 0x0c30 && o < 0x0c30 + 4 * ppcs) {
            const uint32_t p = (o - 0x0c30) / 4, lo = p ? t / 2 : 0, hi = ppcs == 1 || p ? t : t / 2;
            return v = ((1u << hi) - 1) & ~((1u << lo) - 1), true;
        }
        return false;
    }
    switch (r) {
    case 0x409604: return v = cfg.rops << 16 | uint32_t(cfg.tpcs.size()), true;
    case 0x409108: case 0x41a108: return v = uc_caps, true;
    case 0x409800: return v = fecs_status, true;
    case 0x404170: return v = reg(r) & ~0x10u, true;
    case 0x400700: case 0x40060c: case 0x002640: case 0x409b00: return v = 0, true;
    case 0x120074: return v = cfg.fbps, true;
    case 0x100800: return v = cfg.fbps, true;
    default: return false;
    }
}

inline bool Gpu::gr_wr(uint32_t r, uint32_t v) {
    if (r < 0x400000 || r >= 0x600000) return false;
    gr_log.push_back({r, v, gr_phase});
    Falcon* f = r >= 0x41a000 && r < 0x41b000 ? &gpccs : r >= 0x409000 && r < 0x40a000 ? &fecs : nullptr;
    const uint32_t o = f ? r & 0xfff : 0;
    if (f && o == 0x1c0) return f->dpos = v & 0xfffc, true;
    if (f && o == 0x1c4) {
        if (f->dmem.size() <= f->dpos / 4) f->dmem.resize(f->dpos / 4 + 1);
        f->dmem[f->dpos / 4] = v;
        f->dpos += 4;
        return true;
    }
    if (f && o == 0x180) return f->ipos = v & 0xfffc, true;
    if (f && o == 0x188) {
        if (v != f->ipos / 256) error("imem tag " + hex(v) + " at " + hex(f->ipos));
        return f->tag = v, true;
    }
    if (f && o == 0x184) {
        if (f->imem.size() <= f->ipos / 4) f->imem.resize(f->ipos / 4 + 1);
        f->imem[f->ipos / 4] = v;
        f->ipos += 4;
        return true;
    }
    if (f && (o == 0x100 || o == 0x130) && v == 2) {
        if (f == &fecs && !gpccs.started) error("fecs started before gpccs");
        if (reg(0x260) != 1) error("falcon started with 0x260 clear");
        f->started = true;
        if (f == &fecs) fecs_status |= 1, gr_phase = 1;
        return true;
    }
    switch (r) {
    case 0x409800: fecs_status = v; return true;
    case 0x409500: regs[r] = v; return true;
    case 0x400204: case 0x40020c: case 0x400208: case 0x40448c: regs[r] = v; return true;
    case 0x400200:
        if (!(reg(0x400208) & 0x80000000)) error("bundle without 0x400208 bit 31");
        bundles.emplace_back(v, reg(0x400204));
        return true;
    case 0x404488:
        if (!(v & 0x80000000)) error("method write without bit 31");
        methods.emplace_back(v & 0x7fffffff, reg(0x40448c));
        return true;
    case 0x409504: {
        fecs_cmds.push_back(v);
        if (!fecs.started) return error("fecs method before start"), true;
        const uint32_t arg = reg(0x409500);
        switch (v) {
        case 0x21: return true;
        case 0x10: fecs_status = ctx_size; return true;
        case 0x16: fecs_status = 0x1000; return true;
        case 0x25: fecs_status = 0x2000; return true;
        case 0x03: {
            bound_inst = uint64_t(arg & 0x0fffffff) << 12;
            const uint32_t lo = rd32(bound_inst + 0x210), hi = rd32(bound_inst + 0x214);
            const Xlat x = walk(bound_inst, (uint64_t(hi) << 32 | lo) & ~0xfffull);
            if (!(arg & 0x80000000) || !(lo & 4) || !x.ok) error("context bind: no context pointer");
            gr_phase = 2;
            fecs_status |= 0x10;
            return true;
        }
        case 0x09: {
            if (gr_phase != 2 || (uint64_t(arg & 0x0fffffff) << 12) != bound_inst) error("golden save without bind");
            const uint32_t lo = rd32(bound_inst + 0x210), hi = rd32(bound_inst + 0x214);
            const Xlat x = walk(bound_inst, (uint64_t(hi) << 32 | lo) & ~0xfffull);
            for (uint32_t i = 0x100; x.ok && i < ctx_size; i += 4) wr32(x.phys + i, 0xc0de0000u ^ i);
            gr_phase = 3;
            fecs_status |= 1;
            return true;
        }
        default: error("unknown fecs method " + hex(v)); return true;
        }
    }
    default: regs[r] = v; return true;
    }
}

} // namespace sim
