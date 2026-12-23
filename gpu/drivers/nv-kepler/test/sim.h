// Host test: Kepler register, VM, PFIFO and copy engine model, written from envytools docs and NVIDIA's class headers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "classhdr.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace sim {

struct Config {
    const char* name;
    uint32_t chipset;
    uint32_t fbps, fbpas_per_fbp;
    std::vector<uint32_t> fbpa_mib; // per FBPA; 0 = disabled
    uint64_t bar1;
    std::vector<uint32_t> top;      // device info table words
    uint32_t pbdmas;                // PBDMA enable bits that stick
    std::vector<uint8_t> tpcs = {2}; // TPCs per GPC
    uint32_t rops = 2;
};

// envytools gf100_vm.xml: PDE LPT in the low word (aperture 1:0, address >> 12 in 31:4), SPT in the high word
// (aperture 33:32, address >> 12 in 63:36); PTE valid bit 0, address 31:4, aperture 34:33, kind 43:36.
struct Xlat {
    bool ok = false;
    uint64_t phys = 0;
    uint32_t kind = 0;
    const char* why = "";
};

class Gpu {
public:
    Config cfg;
    std::vector<uint8_t> lower, upper;
    uint64_t lower_size = 0, upper_base = 0;
    std::map<uint32_t, uint32_t> regs;
    uint64_t now = 0;
    uint32_t pramin_base = 0;
    bool bar1_vm = false, bar1_identity = false;
    uint32_t invalidates = 0, flushes = 0;
    std::vector<std::string> errors;
    bool stalled = false; // the engines stop: fences never land
    ClassHdr host, copy;
    std::map<uint32_t, std::vector<uint32_t>> runlists; // runlist id -> channel ids
    std::map<std::string, uint32_t> mthd_count;         // method writes by class header name
    uint32_t launches = 0;
    uint32_t acquires = 0, acquire_waits = 0; // host semaphore acquires passed, and polls that had to wait
    std::set<uint32_t> held; // channels pump() leaves alone

    explicit Gpu(Config c) : cfg(std::move(c)) {
        uint64_t lcomm = ~0ull, total = 0;
        uint32_t parts = 0;
        for (uint32_t f = 0; f < cfg.fbps; ++f) {
            uint64_t mib = 0;
            for (uint32_t a = 0; a < cfg.fbpas_per_fbp; ++a) mib += cfg.fbpa_mib[f * cfg.fbpas_per_fbp + a];
            if (!mib) continue;
            lcomm = std::min(lcomm, mib << 20);
            total += mib << 20;
            ++parts;
        }
        lower_size = lcomm * parts;
        lower.assign(lower_size, 0);
        if (total > lower_size) {
            upper_base = lcomm + 0x200000000ull;
            upper.assign(total - lower_size, 0);
        }
        // poison so that the driver's clears are checked
        for (size_t i = 0; i < lower.size(); i += 4) std::memcpy(&lower[i], "\xef\xbe\xad\xde", 4);
        if (!host.load(class_path("host", "cla06f.h")) || !copy.load(class_path("dma-copy", "cla0b5.h"))) {
            std::fprintf(stderr, "class headers cla06f.h/cla0b5.h not found (set KEP_CLASS_DIR)\n");
            std::exit(2);
        }
    }

    void error(const std::string& e) {
        if (errors.size() < 64) errors.push_back(e);
    }

    uint8_t* at(uint64_t phys, uint64_t n) {
        if (phys + n <= lower.size()) return &lower[phys];
        if (!upper.empty() && phys >= upper_base && phys + n <= upper_base + upper.size()) return &upper[phys - upper_base];
        return nullptr;
    }
    uint32_t rd32(uint64_t phys) {
        uint8_t* p = at(phys, 4);
        if (!p) {
            error("vram read out of range " + hex(phys));
            return 0;
        }
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
    void wr32(uint64_t phys, uint32_t v) {
        uint8_t* p = at(phys, 4);
        if (!p) return error("vram write out of range " + hex(phys));
        for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (i * 8));
    }
    uint64_t rd64(uint64_t phys) { return rd32(phys) | uint64_t(rd32(phys + 4)) << 32; }
    static std::string hex(uint64_t v) {
        char b[24];
        std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
        return b;
    }

    // Big pages are 128 KiB while 0x100c80 bit 0 is clear.
    Xlat walk(uint64_t inst, uint64_t va) {
        Xlat x;
        const uint64_t pd = rd64(inst + 0x200) & ~0xfffull, limit = rd64(inst + 0x208);
        if (va > limit) return x.why = "va beyond limit", x;
        const bool big128 = !(reg(0x100c80) & 1);
        const uint32_t pde_shift = big128 ? 27 : 26, big_shift = big128 ? 17 : 16;
        const uint64_t pde = rd64(pd + (va >> pde_shift) * 8);
        if ((pde & 3) == 1) {
            const uint64_t lpt = (pde & 0xfffffff0ull) << 8;
            const uint64_t pte = rd64(lpt + ((va >> big_shift) & 1023) * 8);
            if (pte & 1) return decode(pte, va & ((1ull << big_shift) - 1));
        }
        if (((pde >> 32) & 3) == 1) {
            const uint64_t spt = (pde >> 36) << 12;
            const uint64_t pte = rd64(spt + ((va >> 12) & ((1ull << (pde_shift - 12)) - 1)) * 8);
            if (pte & 1) return decode(pte, va & 0xfff);
        }
        return x.why = "page not present", x;
    }
    Xlat decode(uint64_t pte, uint64_t off) {
        Xlat x;
        if ((pte >> 33) & 3) return x.why = "sysmem aperture", x;
        x.ok = true;
        x.phys = ((pte >> 4) & 0x0fffffffull) << 12 | off;
        x.kind = uint32_t(pte >> 36) & 0xff;
        return x;
    }

    uint32_t reg(uint32_t r) const {
        auto it = regs.find(r);
        return it == regs.end() ? 0 : it->second;
    }

    uint32_t mmio_rd(uint32_t r);
    void mmio_wr(uint32_t r, uint32_t v);
    void pump();

    // PGRAPH model (gr_sim.h)
    struct Falcon {
        std::vector<uint32_t> imem, dmem;
        uint32_t ipos = 0, dpos = 0, tag = 0;
        bool started = false;
    };
    struct GrWrite {
        uint32_t reg, val, phase;
    };
    Falcon fecs, gpccs;
    uint32_t gr_phase = 0; // 0 init, 1 ctxsw running, 2 context bound, 3 golden saved
    uint32_t ctx_size = 0x30000, fecs_status = 0;
    uint32_t uc_caps = 0x60 | 0x40 << 9;
    uint64_t bound_inst = 0;
    std::vector<GrWrite> gr_log;                     // PGRAPH register writes
    std::vector<std::pair<uint32_t, uint32_t>> bundles, methods;
    std::vector<uint32_t> fecs_cmds;
    bool gr_rd(uint32_t r, uint32_t& v);
    bool gr_wr(uint32_t r, uint32_t v);
    uint32_t ppc_nr() const { return cfg.chipset == 0xf0 || cfg.chipset == 0xf1 ? 2 : 1; }
    bool gr_class(uint32_t c) const;

    // GR object model (gr_pipe_sim.h)
    ClassHdr cls3d, clscp, clsi2m, cls2d;
    QmdHdr qmd;
    bool gr_hdrs = false;
    struct I2m {
        uint64_t va = 0;
        uint32_t left = 0; // bytes the launch still expects
    };
    std::map<uint32_t, I2m> i2m; // per channel
    uint64_t i2m_bytes = 0;
    uint32_t i2m_launches = 0, reports = 0, zpass_count = 0;
    bool zpass = false;
    std::vector<std::map<uint32_t, uint32_t>> draws; // 3D method state at every END
    struct Grid {
        std::vector<uint32_t> qmd;
        uint64_t va;
        std::map<uint32_t, std::vector<uint8_t>> cbs; // valid constant buffers as launched
    };
    std::vector<Grid> grids;
    void load_gr_hdrs();
    void gr_method(uint32_t chid, uint64_t inst, uint32_t cls, std::map<uint32_t, uint32_t>& m, uint32_t mthd, uint32_t data);
    uint32_t state(uint32_t chid, uint32_t subc, uint32_t mthd) { return chan_state[chid].subc[subc].m[mthd]; } // last written

private:
    struct Subc {
        uint32_t cls = 0;
        std::map<uint32_t, uint32_t> m; // method state
    };
    struct ChanState {
        Subc subc[8];
        uint32_t at = 0, k = 0; // packet header word and method of the current GPFIFO entry, while an acquire waits
        bool waiting = false;
    };
    std::map<uint32_t, ChanState> chan_state;

    void check_bar1();
    void runlist_submit(uint32_t base, uint32_t ctl);
    void run_chan(uint32_t chid);
    bool method(uint32_t chid, uint64_t inst, uint32_t subc, uint32_t mthd, uint32_t data);
    bool host_method(uint32_t chid, uint64_t inst, Subc& s, uint32_t mthd, uint32_t data);
    void ce_launch(uint64_t inst, Subc& s, uint32_t flags);
    bool vwrite(uint64_t inst, uint64_t va, const uint8_t* p, uint32_t n, uint32_t want_kind);
    bool vread(uint64_t inst, uint64_t va, uint8_t* p, uint32_t n, uint32_t want_kind);
};

// envytools g80-surface.rst block-linear address (GF100+: 64 B x 8 rows GOBs), x in bytes.
inline uint64_t bl_offset(uint64_t x, uint64_t y, uint64_t z, uint32_t width_bytes, uint32_t height, uint32_t bh_log2,
                          uint32_t bd_log2) {
    const uint64_t gob_x = 64, gob_y = 8, gob_bytes = 512;
    const uint64_t block_y = gob_y << bh_log2, block_z = 1ull << bd_log2;
    const uint64_t block_bytes = gob_bytes << (bh_log2 + bd_log2);
    const uint64_t blocks_x = (width_bytes + gob_x - 1) / gob_x;
    const uint64_t blocks_y = (height + block_y - 1) / block_y;
    const uint64_t block = (x / gob_x) * block_bytes + (y / block_y) * block_bytes * blocks_x +
                           (z / block_z) * block_bytes * blocks_x * blocks_y;
    const uint64_t yb = y % block_y, zb = z % block_z;
    const uint64_t gob = block + (yb / gob_y) * gob_bytes + zb * gob_bytes * (1ull << bh_log2);
    return gob + (x % gob_x) + (yb % gob_y) * gob_x;
}

inline uint32_t Gpu::mmio_rd(uint32_t r) {
    if (uint32_t v; gr_rd(r, v)) return v;
    if (r >= 0x700000 && r < 0x800000) return rd32((uint64_t(pramin_base) << 16) + (r - 0x700000));
    switch (r) {
    case 0x000000: return cfg.chipset << 20 | 0x000000a1;
    case 0x000004: return 0;
    case 0x02240c: return 2;
    case 0x101000: return 0x40; // 14.318 MHz strap
    case 0x009400:
        now += 50000;
        pump();
        return uint32_t(now);
    case 0x009410: return uint32_t(now >> 32);
    case 0x022438: return cfg.fbps;
    case 0x02243c: return cfg.fbps * cfg.fbpas_per_fbp;
    case 0x022554: {
        uint32_t off = 0;
        for (size_t a = 0; a < cfg.fbpa_mib.size(); ++a) off |= (cfg.fbpa_mib[a] ? 0u : 1u) << a;
        return off;
    }
    case 0x100c80: return (reg(r) & 0x1001) | 0x00ff8000; // free flush slots, flush done
    case 0x070000: return 0;                               // BAR flush done
    default: break;
    }
    if (r >= 0x11020c && r < 0x11020c + 32 * 0x1000 && (r - 0x11020c) % 0x1000 == 0) {
        const uint32_t a = (r - 0x11020c) / 0x1000;
        return a < cfg.fbpa_mib.size() ? cfg.fbpa_mib[a] : 0;
    }
    if (r >= 0x022700 && r < 0x022800) {
        const uint32_t i = (r - 0x022700) / 4;
        return i < cfg.top.size() ? cfg.top[i] : 0;
    }
    if (r >= 0x002284 && r < 0x002284 + 16 * 8) return 0; // runlist updates complete at once
    return reg(r);
}

inline void Gpu::mmio_wr(uint32_t r, uint32_t v) {
    if (gr_wr(r, v)) return;
    if (r >= 0x700000 && r < 0x800000) return wr32((uint64_t(pramin_base) << 16) + (r - 0x700000), v);
    switch (r) {
    case 0x001700: pramin_base = v; return;
    case 0x070000: ++flushes; return;
    case 0x000204: regs[r] = v & cfg.pbdmas; return;
    case 0x100cbc: ++invalidates; return;
    case 0x001704:
        regs[r] = v;
        if (v & 0x80000000) check_bar1();
        return;
    case 0x002274: runlist_submit(reg(0x002270), v); return;
    default: regs[r] = v; return;
    }
}

// After enabling the BAR1 VM every CPU-visible page must still map VRAM 1:1 with the pitch kind.
inline void Gpu::check_bar1() {
    bar1_vm = true;
    bar1_identity = true;
    const uint64_t inst = uint64_t(reg(0x1704) & 0x0fffffff) << 12;
    for (uint64_t va = 0; va < cfg.bar1; va += 0x1000) {
        const Xlat x = walk(inst, va);
        if (!x.ok || x.phys != va || x.kind != 0) {
            bar1_identity = false;
            error("bar1 va " + hex(va) + ": " + (x.ok ? "maps " + hex(x.phys) : x.why));
            return;
        }
    }
}

inline void Gpu::runlist_submit(uint32_t base, uint32_t ctl) {
    if (base >> 28) return error("runlist not in vram");
    const uint32_t id = ctl >> 20 & 0xf, n = ctl & 0xffff;
    std::vector<uint32_t> list;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t e = (uint64_t(base) << 12) + i * 8;
        const uint32_t chid = rd32(e);
        if (rd32(e + 4)) error("runlist entry word 1 not 0");
        const uint32_t inst = reg(0x800000 + chid * 8), ctrl = reg(0x800004 + chid * 8);
        if (!(inst & 0x80000000)) error("runlist channel " + std::to_string(chid) + " not bound");
        if ((ctrl >> 16 & 0xf) != id) error("runlist channel " + std::to_string(chid) + " bound to another runlist");
        list.push_back(chid);
    }
    runlists[id] = list;
}

inline void Gpu::pump() {
    if (stalled) return;
    for (const auto& [id, list] : runlists)
        for (uint32_t chid : list) {
            const uint32_t ctrl = reg(0x800004 + chid * 8);
            if ((ctrl & 0x400) && !(ctrl & 0x800) && !held.count(chid)) run_chan(chid);
        }
}

inline void Gpu::run_chan(uint32_t chid) {
    const uint64_t inst = uint64_t(reg(0x800000 + chid * 8) & 0x0fffffff) << 12;
    const uint64_t userd = rd64(inst + 0x08);
    const uint64_t userd_want = (uint64_t(reg(0x002254) & 0x0fffffff) << 12) + chid * 0x200;
    if (userd != userd_want) return error("ramfc userd " + hex(userd) + " != " + hex(userd_want));
    if (rd32(inst + 0xe8) != chid) error("ramfc channel id");
    const uint64_t gp = rd32(inst + 0x48) | uint64_t(rd32(inst + 0x4c) & 0xff) << 32;
    const uint32_t entries = 1u << (rd32(inst + 0x4c) >> 16 & 0x1f);
    uint32_t get = rd32(userd + 0x88);
    const uint32_t put = rd32(userd + 0x8c);
    while (get != put) {
        uint8_t e[8];
        if (!vread(inst, gp + uint64_t(get) * 8, e, 8, 0)) return;
        const uint32_t w0 = uint32_t(e[0]) | e[1] << 8 | e[2] << 16 | uint32_t(e[3]) << 24;
        const uint32_t w1 = uint32_t(e[4]) | e[5] << 8 | e[6] << 16 | uint32_t(e[7]) << 24;
        const uint64_t va = (w0 & ~3u) | uint64_t(w1 & 0xff) << 32;
        const uint32_t len = w1 >> 10 & 0x1fffff;
        std::vector<uint8_t> pb(len * 4ull);
        if (!vread(inst, va, pb.data(), len * 4, 0)) return;
        auto word = [&](uint32_t i) {
            return uint32_t(pb[i * 4]) | pb[i * 4 + 1] << 8 | pb[i * 4 + 2] << 16 | uint32_t(pb[i * 4 + 3]) << 24;
        };
        ChanState& cs = chan_state[chid];
        for (uint32_t i = cs.waiting ? cs.at : 0; i < len;) {
            const uint32_t at = i, h = word(i++);
            const uint32_t op = h >> 29, subc = h >> 13 & 7, mthd = (h & 0xfff) << 2, n = h >> 16 & 0x1fff;
            if (op == 4) {
                if (!method(chid, inst, subc, mthd, n)) return (void)(cs.waiting = true, cs.at = at, cs.k = 0);
                cs.waiting = false;
                continue;
            }
            if (op != 1 && op != 3 && op != 5) return error("push header " + hex(h));
            const uint32_t k0 = cs.waiting ? cs.k : 0;
            cs.waiting = false;
            for (uint32_t k = 0; k < n; ++k) {
                if (i >= len) return error("push packet runs past the gpfifo entry");
                const uint32_t m = op == 1 ? mthd + k * 4 : op == 5 && k ? mthd + 4 : mthd;
                if (k >= k0 && !method(chid, inst, subc, m, word(i))) return (void)(cs.waiting = true, cs.at = at, cs.k = k);
                ++i;
            }
        }
        cs.waiting = false;
        get = (get + 1) & (entries - 1);
        wr32(userd + 0x88, get);
    }
}

// false: an acquire waits, the method runs again on the next pump
inline bool Gpu::method(uint32_t chid, uint64_t inst, uint32_t subc, uint32_t mthd, uint32_t data) {
    Subc& s = chan_state[chid].subc[subc];
    if (mthd < 0x100) return host_method(chid, inst, s, mthd, data);
    if (gr_class(s.cls)) return gr_method(chid, inst, s.cls, s.m, mthd, data), true;
    if (s.cls != 0xa0b5) return error("method " + hex(mthd) + " on subchannel without object"), true;
    const ClassMethod* cm = copy.find(mthd);
    if (!cm) return error("cla0b5 has no method " + hex(mthd)), true;
    if (data & ~cm->fields) error(cm->name + ": bits " + hex(data & ~cm->fields) + " outside its fields");
    ++mthd_count[cm->name];
    s.m[mthd] = data;
    if (mthd == copy.value("NVA0B5_LAUNCH_DMA")) ce_launch(inst, s, data);
    return true;
}

inline bool Gpu::host_method(uint32_t chid, uint64_t inst, Subc& s, uint32_t mthd, uint32_t data) {
    const ClassMethod* cm = host.find(mthd);
    if (!cm) return error("cla06f has no method " + hex(mthd)), true;
    if (data & ~cm->fields) error(cm->name + ": bits " + hex(data & ~cm->fields) + " outside its fields");
    ++mthd_count[cm->name];
    s.m[mthd] = data;
    if (mthd == host.value("NVA06F_SET_OBJECT")) {
        s.cls = data & 0xffff;
        const bool gr_chan = (reg(0x800004 + chid * 8) >> 16 & 0xf) == 0;
        if (gr_chan ? !gr_class(s.cls) : s.cls != 0xa0b5) error("unexpected class " + hex(s.cls));
        if (data >> 16 & 0x1f) error("SET_OBJECT engine not 0");
        return true;
    }
    if (mthd != host.value("NVA06F_SEMAPHORED")) return true;
    const uint64_t va = (uint64_t(s.m[host.value("NVA06F_SEMAPHOREA")]) & 0xff) << 32 | s.m[host.value("NVA06F_SEMAPHOREB")];
    const uint32_t payload = s.m[host.value("NVA06F_SEMAPHOREC")];
    const uint32_t op = data & 0xf;
    if (op == host.value("NVA06F_SEMAPHORED_OPERATION_ACQ_GEQ")) {
        uint8_t v[4];
        if (!vread(inst, va, v, 4, 0)) return true;
        const uint32_t cur = uint32_t(v[0]) | v[1] << 8 | v[2] << 16 | uint32_t(v[3]) << 24;
        if (cur >= payload) return ++acquires, true;
        ++acquire_waits;
        return false;
    }
    if (op != host.value("NVA06F_SEMAPHORED_OPERATION_RELEASE")) return error("semaphore op " + hex(data)), true;
    const bool four = data >> 24 & 1;
    uint8_t rep[16] = {};
    for (int i = 0; i < 4; ++i) rep[i] = uint8_t(payload >> (i * 8));
    for (int i = 0; i < 8 && !four; ++i) rep[8 + i] = uint8_t(now >> (i * 8));
    (void)vwrite(inst, va, rep, four ? 4 : 16, 0);
    return true;
}

inline bool Gpu::vread(uint64_t inst, uint64_t va, uint8_t* p, uint32_t n, uint32_t want_kind) {
    for (uint32_t i = 0; i < n;) {
        const Xlat x = walk(inst, va + i);
        if (!x.ok) return error("read fault at va " + hex(va + i) + ": " + x.why), false;
        if (x.kind != want_kind && !(want_kind == 0xfe && x.kind != 0))
            return error("kind " + hex(x.kind) + " at va " + hex(va + i)), false;
        const uint32_t chunk = std::min<uint64_t>(n - i, 0x1000 - ((va + i) & 0xfff));
        uint8_t* s = at(x.phys, chunk);
        if (!s) return error("read beyond vram"), false;
        std::memcpy(p + i, s, chunk);
        i += chunk;
    }
    return true;
}

inline bool Gpu::vwrite(uint64_t inst, uint64_t va, const uint8_t* p, uint32_t n, uint32_t want_kind) {
    for (uint32_t i = 0; i < n;) {
        const Xlat x = walk(inst, va + i);
        if (!x.ok) return error("write fault at va " + hex(va + i) + ": " + x.why), false;
        if (x.kind != want_kind && !(want_kind == 0xfe && x.kind != 0))
            return error("kind " + hex(x.kind) + " at va " + hex(va + i)), false;
        const uint32_t chunk = std::min<uint64_t>(n - i, 0x1000 - ((va + i) & 0xfff));
        uint8_t* d = at(x.phys, chunk);
        if (!d) return error("write beyond vram"), false;
        std::memcpy(d, p + i, chunk);
        i += chunk;
    }
    return true;
}

// LAUNCH_DMA of cla0b5.h: pitch or block-linear on each side, optional component remap with constants.
inline void Gpu::ce_launch(uint64_t inst, Subc& s, uint32_t f) {
    ++launches;
    auto m = [&](const char* n) { return s.m[copy.value(n)]; };
    const uint32_t xfer = f & 3;
    const bool src_pitch = f >> 7 & 1, dst_pitch = f >> 8 & 1, multi = f >> 9 & 1, remap = f >> 10 & 1;
    if (f >> 12 & 3) return error("physical copy addresses");
    if (xfer == 0) return error("launch without transfer");
    const uint32_t len = m("NVA0B5_LINE_LENGTH_IN"), lines = multi ? m("NVA0B5_LINE_COUNT") : 1;
    const uint64_t src = uint64_t(m("NVA0B5_OFFSET_IN_UPPER") & 0xff) << 32 | m("NVA0B5_OFFSET_IN_LOWER");
    const uint64_t dst = uint64_t(m("NVA0B5_OFFSET_OUT_UPPER") & 0xff) << 32 | m("NVA0B5_OFFSET_OUT_LOWER");
    const uint32_t rc = m("NVA0B5_SET_REMAP_COMPONENTS");
    const uint32_t csize = remap ? (rc >> 16 & 3) + 1 : 1, nsrc = remap ? (rc >> 20 & 3) + 1 : 1,
                   ndst = remap ? (rc >> 24 & 3) + 1 : 1;
    const uint32_t sel[4] = {rc & 7, rc >> 4 & 7, rc >> 8 & 7, rc >> 12 & 7};
    bool reads = !remap;
    for (uint32_t c = 0; c < ndst && remap; ++c) reads |= sel[c] < 4;
    const uint32_t sbytes = csize * nsrc, dbytes = csize * ndst;
    auto addr = [&](bool pitch, uint64_t base, const char* pre, uint32_t pitch_v, uint64_t xb, uint64_t y) -> uint64_t {
        if (pitch) return base + y * pitch_v + xb;
        const std::string p(pre);
        const uint32_t bs = m((p + "BLOCK_SIZE").c_str());
        if ((bs & 0xf) != 0) error("block width not one gob");
        if ((bs >> 12 & 0xf) != 1) error("gob height not FERMI_8");
        const uint32_t org = m((p + "ORIGIN").c_str());
        const uint32_t ebytes = pre[11] == 'S' ? sbytes : dbytes; // NVA0B5_SET_SRC_ / NVA0B5_SET_DST_
        return base + bl_offset(xb + (org & 0xffff) * uint64_t(ebytes), y + (org >> 16), m((p + "LAYER").c_str()),
                                m((p + "WIDTH").c_str()) * ebytes, m((p + "HEIGHT").c_str()), bs >> 4 & 0xf, bs >> 8 & 0xf);
    };
    const uint32_t skind = src_pitch ? 0 : 0xfe, dkind = dst_pitch ? 0 : 0xfe;
    std::vector<uint8_t> in(sbytes), out(dbytes);
    for (uint32_t y = 0; y < lines; ++y)
        for (uint32_t e = 0; e < len; ++e) {
            if (reads) {
                const uint64_t sa = addr(src_pitch, src, "NVA0B5_SET_SRC_", m("NVA0B5_PITCH_IN"), uint64_t(e) * sbytes, y);
                if (!vread(inst, sa, in.data(), sbytes, skind)) return;
            }
            const uint64_t da = addr(dst_pitch, dst, "NVA0B5_SET_DST_", m("NVA0B5_PITCH_OUT"), uint64_t(e) * dbytes, y);
            if (!remap) {
                if (!vwrite(inst, da, in.data(), 1, dkind)) return;
                continue;
            }
            for (uint32_t c = 0; c < ndst; ++c) {
                const uint32_t ca = m("NVA0B5_SET_REMAP_CONST_A"), cb = m("NVA0B5_SET_REMAP_CONST_B");
                uint8_t* o = &out[c * csize];
                if (sel[c] < 4) std::memcpy(o, &in[sel[c] * csize], csize);
                else if (sel[c] == 4) for (uint32_t b = 0; b < csize; ++b) o[b] = uint8_t(ca >> (b * 8));
                else if (sel[c] == 5) for (uint32_t b = 0; b < csize; ++b) o[b] = uint8_t(cb >> (b * 8));
                else continue;
                if (!vwrite(inst, da + c * csize, o, csize, dkind)) return;
            }
        }
    const uint32_t sem = f >> 3 & 3;
    if (sem) {
        const uint64_t va = uint64_t(m("NVA0B5_SET_SEMAPHORE_A") & 0xff) << 32 | m("NVA0B5_SET_SEMAPHORE_B");
        const uint32_t payload = m("NVA0B5_SET_SEMAPHORE_PAYLOAD");
        const uint8_t b[4] = {uint8_t(payload), uint8_t(payload >> 8), uint8_t(payload >> 16), uint8_t(payload >> 24)};
        (void)vwrite(inst, va, b, 4, 0);
    }
}

} // namespace sim

#include "gr_sim.h"
#include "gr_pipe_sim.h"
