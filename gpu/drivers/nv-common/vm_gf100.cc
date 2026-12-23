// NVIDIA GF100 family (Fermi, Kepler) memory: VRAM sizing, LTC tag RAM, big-page GPU page tables and BAR1 checks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/vm_gf100.h"

namespace fb::nv::gf100 {

Vram probe_vram(const Mmio& m, bool per_fbpa) {
    Vram v;
    const uint32_t fbps = m.rd(0x022438), off = m.rd(0x022554);
    const uint32_t fbpas = per_fbpa && fbps ? m.rd(0x02243c) / fbps : 1;
    uint64_t lcomm = ~0ull, total = 0;
    for (uint32_t i = 0; i < fbps && i < 32; ++i) {
        uint64_t mib = 0;
        for (uint32_t a = i * fbpas; a < (i + 1) * fbpas && a < 32; ++a)
            if (!(off & (1u << a))) mib += m.rd(0x11020c + a * 0x1000);
        if (!mib) continue;
        if ((mib << 20) < lcomm) lcomm = mib << 20;
        total += mib << 20;
        ++v.ltc_nr;
    }
    if (!v.ltc_nr) return v;
    v.lower = lcomm * v.ltc_nr;
    if (total > v.lower) {
        v.upper_base = lcomm + 0x200000000ull;
        v.upper_size = total - v.lower;
    }
    return v;
}

void wr64(Gpu& g, uint64_t vram, uint64_t v) {
    g.vwr32(vram, static_cast<uint32_t>(v));
    g.vwr32(vram + 4, static_cast<uint32_t>(v >> 32));
}

bool invalidate(const Mmio& m, const Mem& pd, uint32_t type) {
    if (!m.wait(2000 * kMsec, [&] { return (m.rd(0x100c80) & 0x00ff0000) != 0; })) return false;
    m.wr(0x100cb8, static_cast<uint32_t>((pd.vram >> 12) << 4));
    m.wr(0x100cbc, 0x80000000 | type);
    return m.wait(2000 * kMsec, [&] { return (m.rd(0x100c80) & 0x00008000) != 0; });
}

void join(Gpu& g, const Mem& inst, const Mem& pd, uint64_t limit) {
    wr64(g, inst.vram + 0x200, pd.vram);
    wr64(g, inst.vram + 0x208, limit - 1);
}

bool map_big(Gpu& g, const Mem& pd, uint64_t va, uint64_t vram, uint64_t len, uint32_t kind) {
    for (uint64_t off = 0; off < len; off += kBigPage) {
        const uint64_t v = va + off;
        const uint64_t pde_at = pd.vram + (v / kPdeSpan) * 8;
        uint64_t lpt = static_cast<uint64_t>(g.vrd32(pde_at) & ~0xfu) << 8;
        if (!lpt) {
            const Mem t = g.alloc(g.gpu_heap, kLptSize);
            if (!t) return false;
            g.vfill(t);
            lpt = t.vram;
            wr64(g, pde_at, pde_lpt(lpt));
        }
        wr64(g, lpt + ((v % kPdeSpan) / kBigPage) * 8, pte(vram + off, kind));
    }
    return true;
}

// nouveau gf100_ltc_oneinit_tag_ram: one tag per 4 big-page quarters, 64 tags per 0x6000 bytes.
uint32_t ltc_tag_ram(Gpu& g, uint32_t ltc_nr) {
    const uint32_t bits = (g.mmio.rd(0x100c80) & 0x1000) ? 16 : 17;
    uint64_t tags = (g.vram_size >> 17) / 4;
    if (tags > (1ull << bits)) tags = 1ull << bits;
    tags = (tags + 63) & ~uint64_t{63};
    const uint64_t align = ltc_nr * 0x800ull;
    const uint64_t margin = align > 0x6000 ? align : 0x6000;
    const Mem tag = g.alloc(g.gpu_heap, (tags / 64) * 0x6000 + margin + align);
    if (!tag) return 0;
    // floor(floor(x / 2048) / n) == floor(x / (2048 n)) keeps the division 32-bit
    return static_cast<uint32_t>((tag.vram + margin + align - 1) >> 11) / ltc_nr;
}

bool bar1_is_linear(Gpu& g) {
    if (g.mmio.rd(0x1704) & 0x80000000) return true;
    const uint64_t probe = g.bar1_size - 4;
    const uint32_t keep = g.pramin.rd32(probe);
    g.pramin.wr32(probe, 0x5a3c96e1);
    g.bar_flush();
    const uint32_t seen = abi::le32_to_cpu(*g.cpu32(probe));
    g.pramin.wr32(probe, keep);
    return seen == 0x5a3c96e1;
}

} // namespace fb::nv::gf100
