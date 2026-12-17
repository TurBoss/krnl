// NVIDIA Tesla PGRAPH: engine reset, trap/interrupt setup, context program upload, TLB flush, error reporting
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// nouveau nvkm/engine/gr/{nv50,g84}.c (nv50_gr_init, g84_gr_tlb_flush, nv50_gr_intr) and mc/{nv17,g84}.c resets.

#include "nvt.h"

namespace fb::nvt {
namespace {

constexpr uint32_t kCtxprogMax = 512; // ctxprog store size (nv50_grctx_init)

// nvkm_mc_reset() with nv17_mc_reset (G80) / g84_mc_reset (G84+) PGRAPH bits.
void reset(Device& d) {
    const uint32_t bits = d.chipset == 0x50 ? 0x00001000 : 0x00201000;
    d.mmio.mask(0x000200, bits, 0);
    d.mmio.mask(0x000200, bits, bits);
    (void)d.mmio.rd(0x000200);
}

bool busy(uint32_t v) {
    for (; v; v >>= 3)
        if ((v & 7) == 1) return true;
    return false;
}

} // namespace

bool gr_init(Device& d) {
    const Mmio& m = d.mmio;
    reset(d);
    m.wr(0x40008c, 0x00000004);
    m.wr(0x400804, 0xc0000000);
    m.wr(0x406800, 0xc0000000);
    m.wr(0x400c04, 0xc0000000);
    m.wr(0x401800, 0xc0000000);
    m.wr(0x405018, 0xc0000000);
    m.wr(0x402000, 0xc0000000);
    const uint32_t units = m.rd(0x001540);
    for (uint32_t i = 0; i < 16; ++i) {
        if (!(units & (1u << i))) continue;
        if (d.chipset < 0xa0) {
            m.wr(0x408900 + (i << 12), 0xc0000000);
            m.wr(0x408e08 + (i << 12), 0xc0000000);
            m.wr(0x408314 + (i << 12), 0xc0000000);
        } else {
            m.wr(0x408600 + (i << 11), 0xc0000000);
            m.wr(0x408708 + (i << 11), 0xc0000000);
            m.wr(0x40831c + (i << 11), 0xc0000000);
        }
    }
    m.wr(0x400108, 0xffffffff);
    m.wr(0x400138, 0xffffffff);
    m.wr(0x400100, 0xffffffff);
    m.wr(0x40013c, 0xffffffff);
    m.wr(0x400500, 0x00010001);

    // nv50_grctx_init(): generate and upload the context program, record the context size.
    uint32_t prog[kCtxprogMax], len = 0;
    if (!grctx_generate(d, prog, kCtxprogMax, len, d.gr.ctx_size) || !d.gr.ctx_size)
        return d.fail("gr: context program does not fit");
    m.wr(0x400324, 0);
    for (uint32_t i = 0; i < len; ++i) m.wr(0x400328, prog[i]);

    m.wr(0x400824, 0);
    m.wr(0x400828, 0);
    m.wr(0x40082c, 0);
    m.wr(0x400830, 0);
    m.wr(0x40032c, 0);
    m.wr(0x400330, 0);
    switch (d.chipset & 0xf0) {
    case 0x50:
    case 0x80:
    case 0x90: m.wr(0x402ca8, 0x00000800); break;
    default:
        if (d.chipset == 0xa0 || d.chipset == 0xaa || d.chipset == 0xac) {
            m.wr(0x402ca8, 0x00000802);
        } else {
            m.wr(0x402cc0, 0x00000000);
            m.wr(0x402ca8, 0x00000002);
        }
        break;
    }
    for (uint32_t i = 0; i < 8; ++i)
        for (uint32_t r = 0; r < 4; ++r) m.wr(0x402c20 + i * 0x10 + r * 4, 0);
    return true;
}

// G80 and MCP79 (nv50/mcp79_gr) flush through the MMU directly; the others hold PGRAPH idle (g84_gr_tlb_flush).
void gr_tlb_flush(Device& d) {
    const Mmio& m = d.mmio;
    if (d.chipset == 0x50 || d.chipset == 0xac) {
        vm_flush(d, 0x00);
        return;
    }
    d.bar_flush();
    m.mask(0x400500, 0x00000001, 0);
    if (!wait_working(m, d.sys, 2000 * kMsec, [&] { return !busy(m.rd(0x400380)) && !busy(m.rd(0x400384)) && !busy(m.rd(0x400388)); }))
        d.fail("gr: tlb flush idle timeout");
    m.wr(0x100c80, 0x00000001);
    (void)m.wait_eq(0x100c80, 1, 0);
    m.mask(0x400500, 0x00000001, 0x00000001);
}

bool gr_idle(Device& d) { return d.mmio.rd(0x400700) == 0; }

// nv50_gr_intr(): records the first error, acknowledges it and re-enables PGRAPH FIFO access.
void gr_poll_errors(Device& d) { (void)gr_take_error(d, true); }

// Logs and acknowledges a pending PGRAPH error, PGRAPH then continues with the next method; fail records it.
uint32_t gr_take_error(Device& d, bool fail) {
    const Mmio& m = d.mmio;
    const uint32_t stat = m.rd(0x400100);
    if (!stat) return 0;
    const char* what = stat & 0x00100000 ? "gr: data error" : stat & 0x00200000 ? "gr: trap" :
                       stat & 0x00000010 ? "gr: illegal method" : "gr: error interrupt";
    if (fail) d.fail(what);
    else d.log(what);
    // nv50_gr_intr: 0x400704 = subchannel 18:16 | method, 0x400708 data, 0x400814 class
    d.log("gr: status ", stat, " subc/method ", m.rd(0x400704));
    d.log("gr: data ", m.rd(0x400708), " class ", m.rd(0x400814) & 0xffff);
    if (stat & 0x00100000) d.log("gr: data error code ", m.rd(0x400110)); // nv50_data_error_names
    if (!d.gr.err[0]) {
        const uint32_t units = stat & 0x00200000 ? m.rd(0x400108) : 0;
        d.gr.err[0] = stat, d.gr.err[1] = m.rd(0x400704), d.gr.err[2] = m.rd(0x400708), d.gr.err[3] = m.rd(0x400814) & 0xffff;
        d.gr.err[4] = units, d.gr.err[5] = stat & 0x00100000 ? m.rd(0x400110) : units & 0x002 ? m.rd(0x406800) : 0;
        for (uint32_t i = 0, tps = m.rd(0x001540); (units & 0x100) && i < 16; ++i) {
            const uint32_t prop = d.chip->chipset < 0xa0 ? 0x408e08 + (i << 12) : 0x408708 + (i << 11);
            if (!(tps & 1u << i) || !(m.rd(prop) & 0x7fffffff)) continue;
            d.gr.err[5] = m.rd(prop), d.gr.err[6] = m.rd(prop + 8), d.gr.err[7] = m.rd(prop + 0xc), d.gr.err[8] = m.rd(prop + 0x10);
            break;
        }
    }
    // nv50_gr_trap_handler: 0x400108 trapped units; M2MF (bit 1) status 0x406800 = NOTIFY/IN/OUT, details follow
    if (stat & 0x00200000) {
        const uint32_t units = m.rd(0x400108);
        d.log("gr: trap units ", units);
        if (units & 0x002) {
            d.log("gr: m2mf trap ", m.rd(0x406800) & 0x7fffffff);
            d.log("gr: m2mf 804/808 ", m.rd(0x406804), " ", m.rd(0x406808));
            d.log("gr: m2mf 80c/810 ", m.rd(0x40680c), " ", m.rd(0x406810));
        }
        // TEXTURE (bit 6): per-TP status 0x408900 + tp * 0x1000 before NVA0, 0x408600 + tp * 0x800 after;
        // bits FAULT 2, STORAGE_TYPE_MISMATCH 4, LINEAR_MISMATCH 8, WRONG_MEMTYPE 0x20 (nv50_tex_traps)
        if (units & 0x040) {
            const uint32_t tps = m.rd(0x001540);
            for (uint32_t i = 0; i < 16; ++i) {
                if (!(tps & 1u << i)) continue;
                const uint32_t at = d.chip->chipset < 0xa0 ? 0x408900 + (i << 12) : 0x408600 + (i << 11);
                const uint32_t st = m.rd(at) & 0x7fffffff;
                if (!st) continue;
                d.log("gr: texture trap tp ", i, " status ", st);
                d.log("gr: texture +4/+8 ", m.rd(at + 4), " ", m.rd(at + 8));
                d.log("gr: texture +c/+10 ", m.rd(at + 12), " ", m.rd(at + 16));
            }
        }
        // MP (bit 7) and PROP (bit 8, l[] / g[] / stack accesses), nv50_gr_tp_trap / nv50_gr_mp_trap / nv50_gr_prop_trap
        if (units & 0x180) {
            const uint32_t tps = m.rd(0x001540);
            const bool old = d.chip->chipset < 0xa0;
            for (uint32_t i = 0; i < 16; ++i) {
                if (!(tps & 1u << i)) continue;
                const uint32_t mpc = old ? 0x408314 + (i << 12) : 0x40831c + (i << 11);
                if (const uint32_t st = m.rd(mpc) & 0x7fffffff; (units & 0x080) && st) {
                    d.log("gr: mp trap tp ", i, " status ", st);
                    for (uint32_t j = 0; j < 4; ++j) {
                        if (!(tps & 1u << (24 + j))) continue;
                        const uint32_t mp = (old ? 0x408200 + (i << 12) : 0x408100 + (i << 11)) + (j << 7);
                        const uint32_t es = m.rd(mp + 0x14);
                        if (!es) continue;
                        (void)m.rd(mp + 0x20);
                        d.log("gr: mp exec error ", uint64_t{j} << 32 | es, " pc/warp ", m.rd(mp + 0x24));
                        d.log("gr: mp opcode ", m.rd(mp + 0x70), " ", m.rd(mp + 0x74));
                        m.wr(mp + 0x10, m.rd(mp + 0x10));
                        m.wr(mp + 0x14, 0);
                    }
                    m.wr(mpc, 0xc0000000);
                }
                const uint32_t prop = old ? 0x408e08 + (i << 12) : 0x408708 + (i << 11);
                if (const uint32_t st = m.rd(prop) & 0x7fffffff; (units & 0x100) && st) {
                    // CUDA_FAULT (0x80): e18 bit 31 global read, bits 3:2 global write; address e14:e10
                    d.log("gr: prop trap tp/status ", uint64_t{i} << 32 | st, " address ", uint64_t{m.rd(prop + 0xc)} << 32 | m.rd(prop + 8));
                    d.log("gr: prop e0c ", m.rd(prop + 4), " e18 ", m.rd(prop + 0x10));
                    d.log("gr: prop e1c ", m.rd(prop + 0x14));
                    d.log("gr: prop e20 ", m.rd(prop + 0x18), " e24 ", m.rd(prop + 0x1c));
                    m.wr(prop, 0xc0000000);
                }
            }
            m.wr(0x400108, units & 0x180);
        }
    }
    m.wr(0x400100, stat);
    m.wr(0x400500, 0x00010001);
    return stat;
}

} // namespace fb::nvt
