// NVIDIA GF100 family PGRAPH helpers shared by the Fermi and Kepler drivers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/gr_gf100.h"

namespace fb::nv::gf100 {

bool discover(const Mmio& m, GrTopo& t, uint32_t ppc_nr) {
    t = GrTopo{};
    const uint32_t cfg = m.rd(0x409604);
    t.rop_nr = (cfg >> 16) & 0x1f;
    t.gpc_nr = cfg & 0x1f;
    t.ppc_nr = ppc_nr;
    if (!t.gpc_nr || t.gpc_nr > kGpcMax || ppc_nr > kPpcMax) return false;
    for (uint32_t g = 0; g < t.gpc_nr; ++g) {
        t.tpc_nr[g] = static_cast<uint8_t>(m.rd(gpc_unit(g, 0x2608)) & 0x1f);
        if (t.tpc_nr[g] > t.tpc_max) t.tpc_max = t.tpc_nr[g];
        t.tpc_total += t.tpc_nr[g];
        for (uint32_t p = 0; p < ppc_nr; ++p) {
            const uint8_t mask = static_cast<uint8_t>(m.rd(gpc_unit(g, 0x0c30 + p * 4)));
            if (!mask) continue;
            t.ppc_mask[g] |= static_cast<uint8_t>(1u << p);
            t.ppc_tpc_mask[g][p] = mask;
            t.ppc_tpc_nr[g][p] = static_cast<uint8_t>(__builtin_popcount(mask));
        }
    }
    return t.tpc_total && t.tpc_total <= kTpcMax;
}

namespace {

uint32_t screen_tile_row_offset(uint32_t tpc_total) {
    switch (tpc_total) {
    case 15: return 6;
    case 14: return 5;
    case 13: return 2;
    case 11: return 7;
    case 10: return 6;
    case 7: case 5: return 1;
    case 3: return 2;
    case 2: case 1: return 1;
    default:
        for (uint32_t p = 3; p <= 61; p += 2) {
            bool prime = true;
            for (uint32_t q = 3; q * q <= p; q += 2) prime = prime && (p % q);
            if (prime && tpc_total % p) return p;
        }
        return 3;
    }
}

void zbc_color(const Mmio& m, uint32_t idx, uint32_t fmt, const uint32_t ds[4], const uint32_t l2[4]) {
    m.mask(0x17ea44, 0xf, idx);
    for (uint32_t i = 0; i < 4; ++i) m.wr(0x17ea48 + i * 4, l2[i]);
    if (fmt)
        for (uint32_t i = 0; i < 4; ++i) m.wr(0x405804 + i * 4, ds[i]);
    m.wr(0x405814, fmt);
    m.wr(0x405820, idx);
    m.wr(0x405824, 4);
}

void zbc_depth(const Mmio& m, uint32_t idx, uint32_t fmt, uint32_t ds, uint32_t l2) {
    m.mask(0x17ea44, 0xf, idx);
    m.wr(0x17ea58, l2);
    if (fmt) m.wr(0x405818, ds);
    m.wr(0x40581c, fmt);
    m.wr(0x405820, idx);
    m.wr(0x405824, 5);
}

} // namespace

void compute_tiles(GrTopo& t) {
    for (auto& e : t.tile) e = 0xff;
    t.screen_tile_row_offset = screen_tile_row_offset(t.tpc_total);

    uint8_t gpc_map[kGpcMax];
    for (uint32_t g = 0; g < t.gpc_nr; ++g) gpc_map[g] = static_cast<uint8_t>(g);
    for (bool sorted = false; !sorted;) {
        sorted = true;
        for (uint32_t g = 0; g + 1 < t.gpc_nr; ++g) {
            if (t.tpc_nr[gpc_map[g + 1]] > t.tpc_nr[gpc_map[g]]) {
                const uint8_t s = gpc_map[g];
                gpc_map[g] = gpc_map[g + 1];
                gpc_map[g + 1] = s;
                sorted = false;
            }
        }
    }

    const int32_t mul = ((t.gpc_nr * t.tpc_max) & 1) ? 2 : 1;
    const int32_t comm = static_cast<int32_t>(t.gpc_nr * t.tpc_max) * mul;
    int32_t frac[kGpcMax], run[kGpcMax];
    for (uint32_t g = 0; g < t.gpc_nr; ++g) {
        frac[g] = t.tpc_nr[gpc_map[g]] * static_cast<int32_t>(t.gpc_nr) * mul;
        run[g] = frac[g] + static_cast<int32_t>(g * t.tpc_max) * mul - comm / 2;
    }
    for (uint32_t i = 0; i < t.tpc_total;) {
        for (uint32_t g = 0; g < t.gpc_nr; ++g) {
            if (2 * run[g] >= comm) {
                if (i < kTpcMax) t.tile[i] = gpc_map[g];
                ++i;
                run[g] += frac[g] - comm;
            } else {
                run[g] += frac[g];
            }
        }
    }

    t.sm_nr = 0;
    for (uint32_t tpc = 0; tpc < t.tpc_max; ++tpc)
        for (uint32_t g = 0; g < t.gpc_nr; ++g)
            if (tpc < t.tpc_nr[g]) t.sm[t.sm_nr++] = {static_cast<uint8_t>(g), static_cast<uint8_t>(tpc)};
}

void udelay(const Mmio& m, uint64_t ns) {
    (void)m.wait(ns, [] { return false; });
}

bool wait_idle(const Mmio& m) {
    return m.wait(2000 * kMsec, [&] {
        (void)m.rd(0x400700);
        const bool en = m.rd(0x200) & 0x1000;
        const uint32_t es = m.rd(0x2640);
        const bool ctxsw = (es & (1u << 28)) && (es & ((1u << 14) | (1u << 12)));
        const bool busy = m.rd(0x40060c) & 1;
        return !en || (!busy && !ctxsw);
    });
}

void init_zcull(const Mmio& m, const GrTopo& t, uint32_t magic_bcast) {
    const uint32_t magic = (0x00800000 + t.tpc_total - 1) / t.tpc_total;
    const uint32_t tile_nr = (t.tpc_total + 31) & ~31u;
    uint8_t bank[kGpcMax]{};
    for (uint32_t i = 0; i < tile_nr; i += 8) {
        uint32_t data = 0;
        for (uint32_t j = 0; j < 8 && i + j < t.tpc_total; ++j) {
            const uint8_t g = t.tile[i + j];
            data |= static_cast<uint32_t>(bank[g]) << (j * 4);
            ++bank[g];
        }
        m.wr(0x418980 + (i / 8) * 4, data);
    }
    for (uint32_t g = 0; g < t.gpc_nr; ++g) {
        m.wr(gpc_unit(g, 0x0914), t.screen_tile_row_offset << 8 | t.tpc_nr[g]);
        m.wr(gpc_unit(g, 0x0910), 0x00040000 | t.tpc_total);
        m.wr(gpc_unit(g, 0x0918), magic);
    }
    m.wr(magic_bcast, magic);
}

void sm_ids(const Mmio& m, const GrTopo& t) {
    for (uint32_t s = 0; s < t.sm_nr; ++s) {
        const uint32_t g = t.sm[s].gpc, tpc = t.sm[s].tpc;
        m.wr(tpc_unit(g, tpc, 0x698), s);
        m.wr(tpc_unit(g, tpc, 0x4e8), s);
        m.wr(gpc_unit(g, 0x0c10 + tpc * 4), s);
        m.wr(tpc_unit(g, tpc, 0x088), s);
        m.wr(gpc_unit(g, 0x0c08), t.tpc_nr[g]);
        m.wr(gpc_unit(g, 0x0c8c), t.tpc_nr[g]);
    }
}

void num_tpc_per_gpc(const Mmio& m, const GrTopo& t) {
    uint32_t per_gpc[4]{};
    for (uint32_t g = 0; g < t.gpc_nr && g < 32; ++g) per_gpc[g / 8] |= static_cast<uint32_t>(t.tpc_nr[g]) << ((g % 8) * 4);
    for (uint32_t i = 0; i < 4; ++i) m.wr(0x405870 + i * 4, per_gpc[i]);
    for (uint32_t i = 0; i < 4; ++i) m.wr(0x406028 + i * 4, per_gpc[i]);
}

void rop_mapping(const Mmio& m, const GrTopo& t, uint32_t tp_bcast) {
    uint32_t data[6]{};
    for (uint32_t i = 0; i < 32; ++i) data[i / 6] |= static_cast<uint32_t>(t.tile[i] & 7) << ((i % 6) * 5);
    uint32_t shift = 0, ntpcv = t.tpc_total & 0xff;
    while (ntpcv && !(ntpcv & 0x10)) {
        ntpcv <<= 1;
        ++shift;
    }
    const uint32_t d20 = ntpcv << 16 | shift << 21 | ((1u << 5) % ntpcv) << 24;
    uint32_t d21 = 0;
    for (uint32_t i = 1; i <= 6; ++i) d21 |= ((1u << (i + 5)) % ntpcv) << ((i - 1) * 5);
    const uint32_t rows = t.tpc_total << 8 | t.screen_tile_row_offset;
    m.wr(0x418bb8, rows);
    for (uint32_t i = 0; i < 6; ++i) m.wr(0x418b08 + i * 4, data[i]);
    m.wr(tp_bcast + 0xd0, rows | d20);
    m.wr(tp_bcast + 0xe4, d21);
    for (uint32_t i = 0; i < 6; ++i) m.wr(tp_bcast + i * 4, data[i]);
    m.wr(0x4078bc, rows);
    for (uint32_t i = 0; i < 6; ++i) m.wr(0x40780c + i * 4, data[i]);
}

void init_zbc(const Mmio& m) {
    constexpr uint32_t zero[4]{}, one_f[4]{0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000};
    constexpr uint32_t ones[4]{~0u, ~0u, ~0u, ~0u};
    zbc_color(m, 1, 1, zero, zero);
    zbc_color(m, 2, 2, one_f, ones);
    zbc_color(m, 3, 4, zero, zero);
    zbc_color(m, 4, 4, one_f, one_f);
    for (uint32_t i = 5; i <= 15; ++i) {
        m.wr(0x405814, 0);
        m.wr(0x405820, i);
        m.wr(0x405824, 4);
    }
    zbc_depth(m, 1, 1, 0, 0);
    zbc_depth(m, 2, 1, 0x3f800000, 0x3f800000);
    for (uint32_t i = 3; i <= 15; ++i) {
        m.wr(0x40581c, 0);
        m.wr(0x405820, i);
        m.wr(0x405824, 5);
    }
}

void falcon_load(const Mmio& m, uint32_t base, const uint32_t* data, size_t dn, const uint32_t* code, size_t cn) {
    m.wr(base + 0x1c0, 1u << 24);
    for (size_t i = 0; i < dn; ++i) m.wr(base + 0x1c4, data[i]);
    m.wr(base + 0x180, 1u << 24);
    uint32_t tag = 0;
    const size_t padded = (cn + 63) & ~size_t{63};
    for (size_t i = 0; i < padded; ++i) {
        if ((i & 0x3f) == 0) m.wr(base + 0x188, tag++);
        m.wr(base + 0x184, i < cn ? code[i] : 0);
    }
}

} // namespace fb::nv::gf100
