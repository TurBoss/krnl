// DG1 MMIO simulator for the intel-xe host test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register behaviour follows the i915 sources the driver cites: forcewake acks mirror the masked request, power
// wells and PLLs report state/lock for their request/enable bits, pcode answers the mailbox commands the driver
// uses, GMBUS and DP AUX talk to simulated sinks, and BCS0 runs execlists contexts out of LMEM through the GGTT
// and the context's 4-level PPGTT.

#include "sim.h"

#include <sys/mman.h>
#include <unistd.h>
#include <malloc.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace fb::xe {
uint32_t sim_rd(uint32_t reg) { return sim::g->rd(reg); }
void sim_wr(uint32_t reg, uint32_t v) { sim::g->wr(reg, v); }
void sim_wr64(uint32_t off, uint64_t v) { sim::g->wr64(off, v); }
void sim_sleep(uint32_t ms) { sim::g->sleep(ms); }
// Integrated: pages of the physical memory file. Of every 1024, the first 512 are one aligned 2 MiB run, the others
// contiguous but off by a page, with a hole in the middle.
uint8_t* sim_igpu_dma_alloc(sim::Sim& s, uint32_t pages, uint64_t* bus, uint32_t* handle) {
    auto* p = static_cast<uint8_t*>(mmap(nullptr, size_t{pages} * 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (p == MAP_FAILED) abort();
    for (uint32_t i = 0; i < pages; ++i) {
        const uint64_t n = s.phys_pages++, block = n / 1024, pos = n % 1024, base = (1ull << 30) + block * (6ull << 20);
        bus[i] = pos < 512 ? base + pos * 4096 : base + (2ull << 20) + 4096 + (pos - 512) * 4096 + (pos >= 768 ? 4096 : 0);
        if (bus[i] + 4096 > sim::Sim::kLmem) abort();
        if (mmap(p + size_t{i} * 4096, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, s.memfd, static_cast<off_t>(bus[i])) == MAP_FAILED) abort();
        s.dma[bus[i] >> 12] = p + size_t{i} * 4096;
    }
    s.dma_objs.push_back(p);
    const auto h = static_cast<uint32_t>(s.dma_objs.size());
    s.igpu_dma[h] = {p, pages};
    if (handle) *handle = h;
    return p;
}
uint8_t* sim_dma_alloc(uint32_t pages, uint64_t* bus, uint32_t* handle) {
    if (sim::g->igpu) return sim_igpu_dma_alloc(*sim::g, pages, bus, handle);
    auto* p = static_cast<uint8_t*>(calloc(pages, 4096));
    sim::g->dma_objs.push_back(p);
    if (handle) *handle = static_cast<uint32_t>(sim::g->dma_objs.size());
    for (uint32_t i = 0; i < pages; ++i) { // scattered, never two in a row
        const uint64_t pfn = 0x123400 + (sim::g->dma_next++ * 7);
        sim::g->dma[pfn] = p + size_t{i} * 4096, bus[i] = pfn << 12;
    }
    return p;
}
void sim_dma_free(uint32_t handle) {
    if (sim::g->igpu) { // the physical pages are not reused
        const auto [p, pages] = sim::g->igpu_dma.at(handle);
        for (auto it = sim::g->dma.begin(); it != sim::g->dma.end();)
            it = it->second >= p && it->second < p + size_t{pages} * 4096 ? sim::g->dma.erase(it) : std::next(it);
        munmap(p, size_t{pages} * 4096);
        sim::g->igpu_dma.erase(handle);
        sim::g->dma_objs.at(handle - 1) = nullptr;
        return;
    }
    uint8_t*& p = sim::g->dma_objs.at(handle - 1);
    for (auto it = sim::g->dma.begin(); it != sim::g->dma.end();)
        it = it->second >= p && it->second < p + malloc_usable_size(p) / 4096 * 4096 ? sim::g->dma.erase(it) : std::next(it);
    free(p), p = nullptr;
}
void sim_log(const char* msg, size_t len) {
    sim::g->log.append(msg, len);
    if (sim::g->echo) fwrite(msg, 1, len, stdout);
}
} // namespace fb::xe

namespace sim {

Sim* g = nullptr;

namespace {

constexpr uint32_t kGsm = 8u << 20, kGsmEnd = 16u << 20;
constexpr uint32_t kBcs = 0x22000, kRcs = 0x2000;
constexpr uint32_t kMasked[] = {0xa278, 0xa188, 0xa540, 0xa548, 0xa560, kBcs + 0x9c, kBcs + 0x29c, kBcs + 0xc4,
                                kBcs + 0x3a0, kRcs + 0x9c, kRcs + 0x29c, kRcs + 0xc4, kRcs + 0x3a0,
                                0x20ec, 0xe4f4, 0xe18c, 0x7304, 0x2580, 0x7018, 0x20d8};
struct FwPair {
    uint32_t set, ack;
};
constexpr FwPair kFw[6] = {{0xa278, 0x0d84}, {0xa188, 0x130044}, {0xa540, 0x0d50}, {0xa548, 0x0d58}, {0xa560, 0x0d70}, {0, 0}};
// Meteor Lake: GT ack at 0xdfc, media domains on the media GT, whose own GT domain comes last (xe_force_wake.c)
constexpr uint32_t kMediaGsi = 0x380000;
constexpr FwPair kFwMtl[6] = {{0xa278, 0x0d84},          {0xa188, 0x0dfc},          {kMediaGsi + 0xa540, kMediaGsi + 0x0d50},
                              {kMediaGsi + 0xa548, kMediaGsi + 0x0d58}, {kMediaGsi + 0xa560, kMediaGsi + 0x0d70},
                              {kMediaGsi + 0xa188, kMediaGsi + 0x0dfc}};
// MCR registers the driver must write under the steering semaphore with multicast: PAT, LNCFCMOCS and the MCR_REG
// registers of the 12.70 workarounds (intel_gt_regs.h)
bool mcr_reg(uint32_t reg) {
    static constexpr uint32_t kWa[] = {0xcf2c, 0xcf30, 0xb188, 0x8724, 0xe530, 0xe18c, 0xe4f4,
                                       0xe49c, 0xe420, 0xe5f0, 0xe7c8, 0xe7cc, 0xe90c};
    for (uint32_t r : kWa)
        if (r == reg) return true;
    return (reg >= 0x4800 && reg < 0x4814) || (reg >= 0xb020 && reg < 0xb040);
}
// Tile4 (Gfx12.5): 4 KiB tiles of 128 bytes x 32 rows; byte address bits v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0
uint64_t tile4(uint32_t u, uint32_t v) {
    return (u & 0xf) | (v & 3) << 4 | (u >> 4 & 3) << 6 | (v >> 2 & 1) << 8 | (u >> 6 & 1) << 9 | (v >> 3 & 3) << 10;
}
constexpr uint32_t kPwrCtl[] = {0x45404, 0x45444, 0x45454};
constexpr uint32_t kDpllEn[] = {0x46010, 0x46014, 0x46030, 0x46034};
constexpr uint32_t kGmbus0 = 0xc5100, kGmbus1 = 0xc5104, kGmbus2 = 0xc5108, kGmbus3 = 0xc510c;
constexpr uint32_t kGmHwRdy = 1u << 11, kGmSatoer = 1u << 10, kGmActive = 1u << 9, kGmWaitPhase = 1u << 14;

bool masked(uint32_t reg) {
    for (uint32_t r : kMasked)
        if (r == reg) return true;
    for (const FwPair& f : kFwMtl)
        if (f.set == reg) return true;
    return false;
}

uint32_t phy_of_port(uint32_t port) { return port == 0 ? 0 : port == 1 ? 1 : port == 3 ? 2 : 3; }
uint32_t pll_cfgcr0(uint32_t pll) { return pll < 2 ? 0x164284 + pll * 8 : 0x16c284 + (pll - 2) * 8; }

} // namespace

Sim::Sim(uint64_t bar_bytes, bool integrated) : gtt(1u << 20, 0), lmem_bar(bar_bytes), igpu(integrated) {
    eng.name = "bcs0", eng.base = kBcs, eng.cls = 3;
    rcs.name = "rcs0", rcs.base = kRcs, rcs.cls = 0;
    regs[0xd00] = 2u << 3 | 2u << 1; // RPM_CONFIG0: 38.4 MHz crystal, timestamps at half of it
    if (igpu) {
        memfd = memfd_create("sim-phys", 0);
        if (memfd < 0 || ftruncate(memfd, static_cast<off_t>(kLmem))) abort();
        lmem = static_cast<uint8_t*>(mmap(nullptr, kLmem, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, memfd, 0));
        aperture_bytes = bar_bytes, lmem_bar = kLmem;
        aperture = static_cast<uint8_t*>(mmap(nullptr, aperture_bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (aperture == MAP_FAILED) abort();
    } else {
        lmem = static_cast<uint8_t*>(mmap(nullptr, kLmem, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
    }
    if (lmem == MAP_FAILED) abort();
    g = this;
}

void Sim::gtt_update(uint64_t idx) {
    if (!igpu || idx * 4096 >= aperture_bytes) return;
    const uint64_t pte = gtt[idx], phys = pte & 0x7ffffff000ull;
    void* at = aperture + idx * 4096;
    const bool ok = (pte & 1) && !(pte & 2) && phys + 4096 <= kLmem;
    if (ok ? mmap(at, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, memfd, static_cast<off_t>(phys)) == MAP_FAILED
           : mmap(at, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
        abort();
}

Sim::~Sim() {
    for (auto& [h, m] : igpu_dma) munmap(m.first, size_t{m.second} * 4096);
    if (aperture) munmap(aperture, aperture_bytes);
    if (memfd >= 0) close(memfd);
    munmap(lmem, kLmem);
    if (g == this) g = nullptr;
}

void Sim::err(const std::string& e) {
    if (cur->errors.size() < 32) cur->errors.push_back(e);
}

uint32_t Sim::stored(uint32_t reg) const {
    auto it = regs.find(reg);
    return it == regs.end() ? 0 : it->second;
}

uint32_t Sim::lm32(uint64_t off) const {
    if (off + 4 > lmem_bar) return 0xdeadbeef;
    uint32_t v;
    memcpy(&v, lmem + off, 4);
    return v;
}

void Sim::lm32w(uint64_t off, uint32_t v) {
    if (off + 4 > lmem_bar) {
        err("write outside CPU-visible LMEM");
        return;
    }
    memcpy(lmem + off, &v, 4);
}

bool Sim::ggtt_xlate(uint64_t a, uint64_t& off) const {
    const uint64_t idx = a >> 12;
    if (idx >= gtt.size()) return false;
    const uint64_t pte = gtt[idx];
    if (igpu) {
        if (!(pte & 1) || (pte & 2)) return false; // present, system memory
        off = (pte & 0x7ffffff000ull) | (a & 0xfff);
        return true;
    }
    if (!(pte & 1) || !(pte & 2)) return false; // present, LMEM
    off = (pte & 0x00003ffffffff000ull) | (a & 0xfff);
    return true;
}

bool Sim::ppgtt_xlate(uint64_t va, uint64_t& off, uint64_t* pte_out) const {
    uint64_t table = cur->pml4;
    const uint32_t shifts[] = {39, 30, 21, 12};
    for (uint32_t lvl = 0; lvl < 4; ++lvl) {
        const uint64_t e = lm64(table + ((va >> shifts[lvl]) & 511) * 8);
        if (!(e & 1)) return false;
        if (lvl == 3) {
            if (pte_out) *pte_out = e;
            off = (e & 0x0000fffffffff000ull) | (va & 0xfff);
            return true;
        }
        if (e & (1u << 7)) { // 2 MiB pages, aligned ones only
            if (lvl != 2 || (e & 0x1ff000)) return false;
            if (pte_out) *pte_out = e;
            off = (e & 0x0000ffffffe00000ull) | (va & 0x1fffff);
            return true;
        }
        table = e & 0x0000fffffffff000ull;
    }
    return false;
}

long Sim::first_write(uint32_t reg, uint32_t mask, uint32_t val, size_t from) const {
    for (size_t i = from; i < trace.size(); ++i)
        if (trace[i].first == reg && (trace[i].second & mask) == val) return static_cast<long>(i);
    return -1;
}

long Sim::first_write_any(uint32_t reg, size_t from) const { return first_write(reg, 0, 0, from); }

uint32_t Sim::last_write(uint32_t reg) const {
    for (size_t i = trace.size(); i--;)
        if (trace[i].first == reg) return trace[i].second;
    return 0xffffffffu;
}

void Sim::sleep(uint32_t ms) {
    now_ms += ms;
    engine_tick(eng);
    engine_tick(rcs);
}

Engine* Sim::engine_of(uint32_t reg) {
    for (Engine* e : {&eng, &rcs})
        if (reg >= e->base && reg < e->base + 0x1000) return e;
    return nullptr;
}

// ---------------------------------------------------------------------------------------------- reads

uint32_t Sim::rd(uint32_t reg) {
    if (reg >= kGsm && reg < kGsmEnd) {
        const uint64_t e = gtt[(reg - kGsm) / 8];
        return reg & 4 ? static_cast<uint32_t>(e >> 32) : static_cast<uint32_t>(e);
    }
    const FwPair* fw = mtl ? kFwMtl : kFw;
    for (uint32_t i = 0; i < 6; ++i)
        if (fw[i].ack && reg == fw[i].ack) {
            const uint32_t set = stored(fw[i].set) & 0xffff;
            uint32_t ack = set & 0x8000;
            if ((set & 1) && (!fw_needs_fallback || fw_kicked[i])) ack |= 1;
            return ack;
        }
    for (uint32_t ctl : kPwrCtl)
        if (reg == ctl) {
            uint32_t v = stored(reg) & 0xaaaaaaaau;
            return v | v >> 1;
        }
    for (uint32_t en : kDpllEn)
        if (reg == en) {
            uint32_t v = stored(reg) & ~(1u << 26 | 1u << 30);
            if (v & 1u << 27) v |= 1u << 26;
            if (v & 1u << 31) v |= 1u << 30;
            return v;
        }
    for (uint32_t port = 0; port < 5; ++port) {
        if (reg == 0x64000 + port * 0x100) {
            const uint32_t v = stored(reg) & ~0x80u;
            return v & 1u << 31 ? v : v | 0x80;
        }
    }
    if (mtl) {
        uint32_t v = 0;
        if (disp14_rd(reg, v)) return v;
    }
    if (mtl) switch (reg) {
        case 0x0d8c: return gmd_gfx;
        case kMediaGsi + 0x0d8c: return gmd_media;
        case 0x510a0: return gmd_disp;
        case 0x108040: return ggc;
        case 0x1082c0: return stolen_rsv;
        case 0x1082c4: return 0;
        case 0x9144: return 0;                                              // compute DSS: geometry ones only
        case 0x9134: return 0xff;                                           // EU pairs enabled per DSS
        case kMediaGsi + 0x9140: return media_fuse;
        case 0x0fd0:                                                        // STEER_SEMAPHORE: the read takes it
            if (mcr_held) return 0;
            mcr_held = true, ++mcr_locks;
            return 1;
        case 0x130044:
        case 0x101010:
        case 0x108100:
        case 0x1080c0: err("DG1-only register read on Meteor Lake"); return 0;
        default: break;
        }
    switch (reg) {
    case 0x701ac: case 0x711ac: case 0x721ac: case 0x731ac: return stored(reg - 0x10); // PLANE_SURFLIVE: flips complete at once
    case 0x9140: return vebox_vdbox_disable;
    case 0x101010: return lmem_init ? 0x80 : 0;                            // GU_CNTL LMEM_INIT
    case 0x10100c: return de_present ? 1u << 9 : 0;                         // GU_CNTL_PROTECTED DEPRESENT
    case 0x108100: return static_cast<uint32_t>(gsm_base);
    case 0x108104: return static_cast<uint32_t>(gsm_base >> 32);
    case 0x1080c0: return static_cast<uint32_t>(dsm_reg);
    case 0x1080c4: return static_cast<uint32_t>(dsm_reg >> 32);
    case 0x51004: return 2u << 29;                                          // DSSM: 38.4 MHz
    case 0x42000: {                                                         // FUSE_STATUS PG0..PG5
        const uint32_t pw = rd(0x45404);
        uint32_t v = 1u << 27;
        for (uint32_t pg = 1; pg <= 5; ++pg)
            if (pw & 1u << ((pg - 1) * 2)) v |= 1u << (27 - pg);
        return v;
    }
    case 0x46070: {                                                         // DE PLL
        uint32_t v = stored(reg) & ~(1u << 30);
        return v & 1u << 31 ? v | 1u << 30 : v;
    }
    case 0x45008:
    case 0x44fe8: {                                                         // DBUF_CTL state follows request
        uint32_t v = stored(reg) & ~(1u << 30);
        return v & 1u << 31 ? v | 1u << 30 : v;
    }
    case 0x70008: {                                                         // TRANSCONF state
        uint32_t v = stored(reg) & ~(1u << 30);
        return v & 1u << 31 ? v | 1u << 30 : v;
    }
    case 0x70040: return static_cast<uint32_t>(now_ms / 16);               // PIPE_FRMCOUNT
    case 0xc4000: {                                                         // SDE_ISR hotplug
        static constexpr uint32_t kHpd[5] = {0, 1, 0, 2, 3};
        uint32_t v = 0;
        for (uint32_t p : {0u, 1u, 3u, 4u})
            if (sinks[p].kind != Sink::kNone) v |= 1u << (16 + kHpd[p]);
        return v;
    }
    case kGmbus2: return gm_status | (gm_active ? kGmActive : 0);
    case kGmbus3: {
        uint32_t v = 0;
        Sink* s = gm_sink();
        for (uint32_t b = 0; b < 4 && gm_remaining; ++b, --gm_remaining) {
            const uint32_t at = gm_seg * 256 + gm_ptr++;
            const uint8_t byte = s && at < s->edid.size() ? s->edid[at] : 0xff;
            v |= uint32_t{byte} << (8 * b);
        }
        if (!gm_remaining) gm_status = (gm_status & ~kGmHwRdy) | kGmWaitPhase;
        return v;
    }
    case 0xcee4:
    case 0xced8:
    case 0xceec: return 0;                                                  // TLB invalidation done
    case 0x9138: return 1;                                                  // GEN11_GT_SLICE_ENABLE
    case 0x913c: return dss_enable;                                         // GEN12_GT_GEOMETRY_DSS_ENABLE
    case 0x9134: return eu_disable;                                         // GEN11_EU_DISABLE
    default: break;
    }
    if (Engine* e = engine_of(reg)) {
        const uint32_t r = reg - e->base;
        if (r == 0x34) return e->head; // RING_HEAD
        if (r == 0xb8) return 0;       // ESR
        if (r == 0x9c) return (stored(reg) & 0x100) ? stored(reg) | 0x200 : stored(reg); // MI_MODE: idle once stopped
        if (r == 0xd0) return (stored(reg) & 1) ? stored(reg) | 2 : 0; // RESET_CTL: ready when requested
        if ((r >= 0x370 && r < 0x370 + 48) || (r >= 0x3c0 && r < 0x3c0 + 48)) {
            ++e->mmio_csb_reads;
            const uint32_t i = r >= 0x3c0 ? 6 + (r - 0x3c0) / 8 : (r - 0x370) / 8;
            return reg & 4 ? static_cast<uint32_t>(e->csb_mmio[i] >> 32) : static_cast<uint32_t>(e->csb_mmio[i]);
        }
    }
    return stored(reg);
}

// ---------------------------------------------------------------------------------------------- writes

void Sim::wr64(uint32_t off, uint64_t v) {
    if (off >= kGsm && off < kGsmEnd && !(off & 7)) {
        gtt[(off - kGsm) / 8] = v;
        gtt_update((off - kGsm) / 8);
        return;
    }
    wr(off, static_cast<uint32_t>(v));
    wr(off + 4, static_cast<uint32_t>(v >> 32));
}

void Sim::wr(uint32_t reg, uint32_t v) {
    if (reg >= kGsm && reg < kGsmEnd) {
        uint64_t& e = gtt[(reg - kGsm) / 8];
        e = reg & 4 ? (e & 0xffffffffull) | uint64_t{v} << 32 : (e & ~0xffffffffull) | v;
        gtt_update((reg - kGsm) / 8);
        return;
    }
    trace.emplace_back(reg, v);
    for (uint32_t base : {0x162000u, 0x6c000u, 0x160000u, 0x161000u}) // combo PHY GRP writes reach all four lanes
        if (reg >= base + 0x600 && reg < base + 0x700)
            for (uint32_t ln = 0; ln < 4; ++ln) regs[reg + 0x200 + ln * 0x100] = v;
    if (masked(reg)) {
        const uint32_t m = v >> 16;
        v = (stored(reg) & ~m) | (v & m & 0xffff);
        const FwPair* fw = mtl ? kFwMtl : kFw;
        for (uint32_t i = 0; i < 6; ++i)
            if (fw[i].set && reg == fw[i].set) {
                if (v & 0x8000) fw_kicked[i] = true;
                if (!(v & 1)) fw_kicked[i] = false;
            }
    }
    if (mtl) {
        if (reg == 0x0fd0 && v == 1) mcr_held = false;
        if (mcr_reg(reg) && (!mcr_held || !(stored(0x0fd4) & 1u << 31))) ++mcr_unlocked_writes;
        if (reg == 0x138124) err("pcode mailbox on Meteor Lake");
        if (disp14_wr(reg, v)) return;
    }
    switch (reg) {
    case 0x138124: // pcode mailbox
        if (v & 1u << 31) {
            const uint32_t cmd = v & 0xff;
            uint32_t data = stored(0x138128), status = 0;
            pcode_cmds.push_back(cmd);
            switch (cmd) {
            case 0x7e: data = !pcode_never && ++pcode_polls >= pcode_init_polls ? 1 : 0; break;
            case 0x07:
                if (data == 3) data = 1;
                else pcode_voltage.push_back(data);
                break;
            case 0x06: data = mem_latency[data & 1]; break;
            case 0x23: data = sagv_block_us; break;
            default: status = 1; break;
            }
            regs[0x138128] = data;
            v = status;
        }
        break;
    case kGmbus0: gm_pin = v & 0x1f; break;
    case kGmbus1: gmbus1(v); break;
    case 0x941c: // GDRST
        for (Engine* e : {&rcs, &eng}) {
            if (!(v & (e == &rcs ? 2u : 4u))) continue;
            if (!(stored(e->base + 0x9c) & 0x100)) err("engine reset without STOP_RING");
            if (!(stored(e->base + 0xd0) & 1)) err("engine reset without a reset request");
            if (e->hung) ++e->resets;
            e->hung = e->pending = e->active = false, e->csb_wp = 11;
        }
        v = 0;
        break;
    case 0xcee4:
    case 0xceec: ++tlb_inval_writes; break;
    case 0xced8: ++gfx_tlb_inval_writes; break;
    default: break;
    }
    if (Engine* e = engine_of(reg)) {
        if (reg == e->base + 0x550) {
            if (v & 1) {
                regs[reg] = v;
                engine_load(*e);
            }
            return;
        }
        if (reg == e->base + 0x3a0) e->csb_wp = v & 0xf;
    }
    for (uint32_t port = 0; port < 5; ++port)
        if (reg == 0x64010 + port * 0x100) {
            if (v & 1u << 31) {
                aux_xfer(port, v);
                return;
            }
            regs[reg] = stored(reg) & ~(v & (1u << 30 | 1u << 28 | 1u << 25)); // write-one-to-clear status
            return;
        }
    regs[reg] = v;
}

// ---------------------------------------------------------------------------------------------- GMBUS

void Sim::gmbus1(uint32_t v) {
    if (v & 1u << 31) { // SW_CLR_INT
        gm_status = 0;
        gm_active = false;
        return;
    }
    if (!(v & 1u << 30)) return;
    const uint32_t cycle = v >> 25 & 7, addr = v >> 1 & 0x7f, count = v >> 16 & 0x1ff;
    if (cycle & 4) { // STOP
        gm_active = false;
        gm_status = 0;
        gm_seg = 0;
        return;
    }
    Sink* s = gm_sink();
    gm_active = true;
    if (!s || (addr != 0x50 && addr != 0x30)) {
        gm_status = kGmSatoer;
        return;
    }
    if (v & 1) { // read
        if (addr != 0x50) {
            gm_status = kGmSatoer;
            return;
        }
        if (cycle & 2) gm_ptr = v >> 8 & 0xff; // INDEX cycle
        gm_remaining = count;
        gm_status = count ? kGmHwRdy : kGmWaitPhase;
    } else {
        const uint8_t b = static_cast<uint8_t>(stored(kGmbus3));
        if (addr == 0x30) gm_seg = b;
        else gm_ptr = b;
        gm_status = kGmHwRdy | kGmWaitPhase;
    }
}

// ---------------------------------------------------------------------------------------------- DP AUX

bool Sim::dp_source_ok(uint32_t port, uint32_t lanes, uint32_t rate, uint32_t pattern, std::string& why) {
    if (mtl) return dp_source_ok_14(port, lanes, rate, pattern, why);
    const uint32_t tp = stored(0x60540);
    if (!(tp & 1u << 31)) return why = "DP_TP_CTL disabled", false;
    if ((tp >> 8 & 7) != pattern) return why = "DP_TP_CTL pattern mismatch", false;
    const uint32_t buf = stored(0x64000 + port * 0x100);
    const uint32_t width = (lanes == 3 ? 4 : lanes - 1) << 1;
    if (!(buf & 1u << 31) || (buf & 0xe) != width) return why = "DDI_BUF_CTL not enabled with the lane count", false;
    const uint32_t phy = phy_of_port(port);
    const uint32_t clka = stored(phy < 2 ? 0x164280 : 0x16c280);
    if (clka & 1u << ((phy % 2) + 10)) return why = "DDI clock off", false;
    const uint32_t sel = clka >> ((phy % 2) * 2) & 3, pll = phy < 2 ? sel : 2 + sel;
    if (!(rd(kDpllEn[pll]) & 1u << 30)) return why = "DPLL not locked", false;
    const uint32_t c0 = stored(pll_cfgcr0(pll)), c1 = stored(pll_cfgcr0(pll) + 4);
    const double frac = (c0 >> 10 & 0x7fff) * 2.0; // Display WA #22010492432 halved the programmed value
    const double dco = ((c0 & 0x3ff) + frac / 0x8000) * 19200.0;
    const uint32_t pd = c1 >> 2 & 0xf, kd = c1 >> 6 & 7;
    const uint32_t p0 = pd == 1 ? 2 : pd == 2 ? 3 : pd == 4 ? 5 : pd == 8 ? 7 : 0;
    const uint32_t p2 = kd == 1 ? 1 : kd == 2 ? 2 : kd == 4 ? 3 : 0;
    const uint32_t p1 = c1 & 1u << 9 ? (c1 >> 10 & 0xff) : 1;
    if (!p0 || !p1 || !p2) return why = "DPLL dividers invalid", false;
    const double clk = dco / (p0 * p1 * p2 * 5);
    if (clk < rate * 0.999 || clk > rate * 1.001) return why = "DPLL frequency does not match the link rate", false;
    return true;
}

uint8_t Sim::dp_lane_status(Sink& s, uint32_t addr) {
    auto it = s.dpcd.find(addr);
    return it == s.dpcd.end() ? 0 : it->second;
}

// GMBUS pins: DG1 phy + 1; display 14 port + 1 on A/B and 9 + tc on the Type-C ports
uint32_t Sim::gm_pin_of(uint32_t port) const { return mtl ? (port < 3 ? port + 1 : port + 6) : phy_of_port(port) + 1; }

Sink* Sim::gm_sink() {
    for (uint32_t p = 0; p < 7; ++p)
        if ((mtl || p == 0 || p == 1 || p == 3 || p == 4) && p != 2 && gm_pin_of(p) == gm_pin && sinks[p].kind == Sink::kTmds)
            return &sinks[p];
    return nullptr;
}

void Sim::aux_xfer(uint32_t ch, uint32_t ctl) {
    const uint32_t size = ctl >> 20 & 0x1f;
    uint8_t tx[20]{}, rx[20]{};
    for (uint32_t i = 0; i < 5; ++i) {
        const uint32_t w = stored(aux_ctl_of(ch) + 4 + i * 4);
        for (uint32_t b = 0; b < 4; ++b) tx[i * 4 + b] = static_cast<uint8_t>(w >> (24 - 8 * b));
    }
    Sink& s = sinks[ch];
    uint32_t rx_len = 0;
    const uint32_t ctl_rd = aux_ctl_of(ch);
    const bool aux_power = mtl ? (ctl & 1u << 19) != 0 : (rd(0x45444) >> (ch * 2)) & 1;
    if (mtl && ch >= 3 && !tc_owned(ch)) err("AUX transfer on a Type-C port the display does not own");
    if (s.kind != Sink::kDp || size < 3 || !aux_power) {
        regs[ctl_rd] = 1u << 30 | 1u << 28; // DONE | TIME_OUT_ERROR
        return;
    }
    const uint8_t req = tx[0] >> 4;
    const uint32_t addr = (tx[0] & 0xfu) << 16 | uint32_t{tx[1]} << 8 | tx[2];
    const uint32_t len = size >= 4 ? tx[3] + 1u : 0;
    if (req == 0x9) { // native read
        rx[0] = 0;
        for (uint32_t i = 0; i < len; ++i) rx[1 + i] = dp_lane_status(s, addr + i);
        rx_len = 1 + len;
    } else if (req == 0x8) { // native write
        for (uint32_t i = 0; i < len; ++i) s.dpcd[addr + i] = tx[4 + i];
        rx[0] = 0;
        rx_len = 1;
        if (addr <= 0x102 && addr + len > 0x102) {
            const uint8_t pat = s.dpcd[0x102] & 0xf;
            s.patterns.push_back(pat);
            const uint32_t rate = s.dpcd[0x100] * 27000u, lanes = s.dpcd[0x101] & 0x1f;
            bool cr = false, eq = false;
            std::string why;
            if (pat == 1) {
                ++s.cr_attempts;
                cr = dp_source_ok(ch, lanes, rate, 0, why);
                for (uint32_t ln = 0; cr && ln < lanes; ++ln)
                    if ((s.dpcd[0x103 + ln] & 3) < s.want_vs) cr = false;
            } else if (pat == 2 || pat == 3 || pat == 7) {
                cr = (s.dpcd[0x202] & 1) != 0;
                const uint32_t src = pat == 2 ? 1 : pat == 3 ? 4 : 5;
                eq = cr && dp_source_ok(ch, lanes, rate, src, why) && rate != s.fail_eq_rate && (pat != 3 || s.tps3);
                if (eq) s.trained = true, s.trained_rate = rate, s.trained_lanes = lanes;
            } else {
                return (void)(regs[ctl_rd] = 1u << 30 | rx_len << 20, regs[aux_ctl_of(ch) + 4] = 0);
            }
            uint8_t lane = static_cast<uint8_t>((cr ? 1 : 0) | (eq ? 6 : 0));
            s.dpcd[0x202] = static_cast<uint8_t>(lanes >= 2 ? lane | lane << 4 : lane);
            s.dpcd[0x203] = static_cast<uint8_t>(lanes >= 4 ? lane | lane << 4 : 0);
            s.dpcd[0x204] = eq ? 1 : 0;
            s.dpcd[0x206] = static_cast<uint8_t>(s.want_vs | s.want_vs << 4);
            s.dpcd[0x207] = static_cast<uint8_t>(s.want_vs | s.want_vs << 4);
        }
    } else if (req == 0x0 || req == 0x4) { // I2C write
        if (addr == 0x50 || addr == 0x30) {
            if (len == 1) (addr == 0x30 ? s.i2c_seg : s.i2c_off) = tx[4];
            rx[0] = 0;
        } else {
            rx[0] = 0x40; // I2C NACK
        }
        rx_len = 1;
    } else if (req == 0x1 || req == 0x5) { // I2C read
        if (addr == 0x50) {
            rx[0] = 0;
            for (uint32_t i = 0; i < len; ++i) {
                const uint32_t at = s.i2c_seg * 256u + s.i2c_off++;
                rx[1 + i] = at < s.edid.size() ? s.edid[at] : 0xff;
            }
            rx_len = 1 + len;
            if (req == 0x1) s.i2c_seg = 0; // stop
        } else {
            rx[0] = 0x40;
            rx_len = 1;
        }
    } else {
        rx[0] = 0x10; // native NACK
        rx_len = 1;
    }
    for (uint32_t i = 0; i < 5; ++i) {
        uint32_t w = 0;
        for (uint32_t b = 0; b < 4; ++b) w = w << 8 | rx[i * 4 + b];
        regs[aux_ctl_of(ch) + 4 + i * 4] = w;
    }
    regs[ctl_rd] = 1u << 30 | rx_len << 20;
}


// ---------------------------------------------------------------------------------------------- engines

void Sim::engine_load(Engine& e) {
    cur = &e;
    const uint64_t desc = stored(e.base + 0x510) | uint64_t{stored(e.base + 0x514)} << 32;
    const uint64_t p1 = stored(e.base + 0x518) | uint64_t{stored(e.base + 0x51c)} << 32;
    ++e.loads;
    if (p1) err("ELSQ port 1 not empty");
    if (!(desc & 1)) err("descriptor not valid");
    if ((desc >> 3 & 3) != 3) err("descriptor addressing mode is not legacy 64-bit");
    if (!(desc & 0x100)) err("descriptor not privileged");
    if (mtl) { // Xe-HP: SW context ID in 54:39, virtual function 37:32 (ACM vol 8 "Context Descriptor Format")
        const uint32_t id = desc >> 39 & 0xffff;
        if (!id || id == 0xffff) err("descriptor SW context id invalid");
        if (desc >> 32 & 0x7f || desc >> 55 & 7) err("descriptor reserved or VF bits set");
    } else {
        if ((desc >> 61) != e.cls) err("descriptor engine class does not match the engine");
        if ((desc >> 48 & 0x3f) != 0) err("descriptor engine instance is not 0");
        const uint32_t id = desc >> 37 & 0x7ff;
        if (!id || id == 0x7ff) err("descriptor SW context id invalid");
    }
    if (e.pending) err("ELSQ reloaded before the previous load was promoted");
    e.desc = desc;
    e.pending = true;
}

void Sim::csb_write(Engine& e, uint32_t lo, uint32_t hi) {
    const uint32_t idx = (e.csb_wp + 1) % 12;
    e.csb_mmio[idx] = lo | uint64_t{hi} << 32;
    uint64_t hws;
    if (!ggtt_xlate(stored(e.base + 0x80), hws)) {
        err("HWS_PGA not mapped");
        return;
    }
    if (!csb_stale) {
        lm32w(hws + (0x10 + 2 * idx) * 4, lo);
        lm32w(hws + (0x11 + 2 * idx) * 4, hi);
    }
    lm32w(hws + 0x2f * 4, idx);
    regs[e.base + 0x3a0] = (stored(e.base + 0x3a0) & ~0xfu) | idx;
    e.csb_wp = idx;
}

void Sim::engine_restore(Engine& e, bool full) {
    uint64_t img;
    if (!ggtt_xlate(e.lrca + 4096, img)) {
        err("LRCA state page not mapped");
        return;
    }
    if (!full) { // lite restore: only the new tail
        e.tail = lm32(img + 7 * 4) & 0x3ffff8;
        return;
    }
    e.ctx_regs.clear();
    for (uint32_t i = 0; i < 1024;) {
        const uint32_t dw = lm32(img + i * 4);
        if (dw == 0) {
            ++i;
            continue;
        }
        if (dw == 0x05000001) break;
        if ((dw >> 23) != 0x22) {
            err("context image: unexpected dword");
            return;
        }
        if (!(dw & 1u << 19)) err("context image: LRI without LRM_CS_MMIO");
        const uint32_t n = ((dw & 0xff) + 1) / 2;
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t r = lm32(img + (i + 1 + 2 * k) * 4), v = lm32(img + (i + 2 + 2 * k) * 4);
            if (r < e.base || r >= e.base + 0x2000) err("context image: register outside the engine");
            e.ctx_regs[r] = v;
        }
        i += 1 + 2 * n;
    }
    ++e.restores;
    e.ring_start = e.ctx_regs[e.base + 0x38];
    const uint32_t ctl = e.ctx_regs[e.base + 0x3c];
    if (!(ctl & 1)) err("RING_CTL not valid");
    e.ring_size = (ctl & 0x1ff000) + 4096;
    e.head = e.ctx_regs[e.base + 0x34] & 0x3ffffc;
    e.tail = e.ctx_regs[e.base + 0x30] & 0x3ffff8;
    e.pml4 = uint64_t{e.ctx_regs[e.base + 0x274]} << 32 | e.ctx_regs[e.base + 0x270];
    e.context_control = e.ctx_regs[e.base + 0x244];
}

// CPU view of a GPU range whose pages map contiguous LMEM.
uint8_t* Sim::gpu_span(uint64_t va, uint64_t bytes) {
    uint64_t first = 0, off, pte;
    for (uint64_t at = va; at < va + bytes; at = (at & ~0xfffull) + 4096) {
        if (!ppgtt_xlate(at, off, &pte)) return err("PPGTT fault"), nullptr;
        if ((pte & (1u << 11 | 2)) != (igpu ? 2u : 1u << 11 | 2)) return err("PPGTT PTE with wrong LM or without write"), nullptr;
        // bit 7 is PAT2 in a 4 KiB PTE but the page size bit of a 2 MiB entry; the driver uses PAT 2 and 3 only
        if (mtl && (pte & (3u << 3 | 1ull << 62)) != 1u << 4) return err("stolen memory PTE not PAT 2 (UC)"), nullptr;
        if (at == va) first = off;
        if (off - first != at - va) return err("range not contiguous"), nullptr;
    }
    return first + bytes > kLmem ? (err("GPU access outside LMEM"), nullptr) : lmem + first;
}

// XE_DUMP=<file>: appends commands and dynamic state of every render batch, to compare two builds of the driver
static void dump_batch(const Sim& s, uint64_t va) {
    static FILE* f = getenv("XE_DUMP") ? fopen(getenv("XE_DUMP"), "wb") : nullptr;
    if (!f) return;
    uint64_t state = 0, off = 0;
    auto rd = [&](uint64_t a) { return s.ppgtt_xlate(a, off) ? s.lm32(off) : ~0u; };
    uint64_t end = va;
    for (; rd(end) != 0x05000000; end += 4)
        if (rd(end) == 0x61010014 && !state) state = (uint64_t{rd(end + 28)} << 32 | rd(end + 24)) & ~uint64_t{0xfff};
    fprintf(f, "batch state %d cmd %d\n", state ? int(va - state) : -1, int(end - va));
    uint32_t n = 0;
    for (uint64_t a = state && state < va && va - state < (4u << 20) ? state : va; a < end; a += 4)
        fprintf(f, "%08x%c", rd(a), ++n % 8 ? ' ' : '\n');
    fputc('\n', f), fflush(f);
}

// Executes the leading PIPE_CONTROLs and MI_STORE_DATA_IMMs of a render batch; draws end the walk.
void Sim::exec_stores(uint64_t va) {
    auto rd32 = [&](uint64_t a) { uint32_t v = 0; gpu_rw32(a, &v, nullptr); return v; };
    for (uint32_t first = 1;; first = 0) {
        const uint32_t h = rd32(va), op = h >> 23;
        if (h >> 16 == 0x7a00) { va += 24; continue; }
        if (op != 0x20) return;
        if (first) err("MI_STORE_DATA_IMM without a stall before it");
        const uint32_t n = (h & 0x3ff) + 2 - 3;
        const uint64_t dst = (rd32(va + 4) & ~3u) | uint64_t{rd32(va + 8)} << 32;
        const bool qw = h & 1u << 21;
        if (qw ? (n & 1 || dst & 7 || n > 1020) : n != 1) err("MI_STORE_DATA_IMM length or alignment");
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t v = rd32(va + 12 + i * 4);
            gpu_rw32(dst + i * 4, nullptr, &v);
        }
        ++stores, va += 12 + n * 4;
    }
}

bool Sim::gpu_rw32(uint64_t va, uint32_t* rd_val, const uint32_t* wr_val) {
    uint64_t off, pte;
    if (!ppgtt_xlate(va, off, &pte)) {
        err("PPGTT fault");
        return false;
    }
    if (!(pte & 2)) err("PPGTT PTE read-only");
    if (igpu && (pte & (1u << 11))) err("PPGTT PTE with LM on an integrated part");
    if (!igpu && !(pte & (1u << 11))) { // system memory: only pages handed out for DMA, snooped
        const auto it = dma.find(off >> 12);
        if (it == dma.end()) return err("PPGTT PTE points at foreign system memory"), false;
        if (mtl ? (pte & (3u << 3 | 1u << 7 | 1ull << 62)) != 3u << 3 : (pte & (3u << 3 | 1u << 7)) != 0)
            err(mtl ? "system memory PTE not PAT 3 (WB, 1-way coherent)" : "system memory PTE not write-back");
        if (rd_val) memcpy(rd_val, it->second + (off & 0xfff), 4);
        if (wr_val) memcpy(it->second + (off & 0xfff), wr_val, 4);
        return true;
    }
    if (off + 4 > kLmem) {
        err("GPU access outside LMEM");
        return false;
    }
    if (rd_val) memcpy(rd_val, lmem + off, 4);
    if (wr_val) memcpy(lmem + off, wr_val, 4);
    return true;
}

// Render engine commands (Command Type 3, genxml gen120 opcodes).
bool Sim::exec_render(Engine& e, const std::vector<uint32_t>& d) {
    const uint32_t key = d[0] >> 16;
    if (key == 0x7a00) { // PIPE_CONTROL
        ++e.pipe_controls;
        if (d.size() != 6) err("PIPE_CONTROL length is not 6");
        // 12.70: no L3 fabric flush (gen12_emit_fini_breadcrumb_rcs), no Wa_1409600907 depth stall
        if (mtl && d.size() == 6 && (d[1] & (1u << 27 | 1u << 13))) err("PIPE_CONTROL FLUSH_L3 or depth stall on 12.70");
        const uint32_t post = d[1] >> 14 & 3;
        if (post == 1) {
            if (!(d[1] & 1u << 20)) err("PIPE_CONTROL post-sync write without CS stall");
            uint64_t t;
            const uint64_t addr = (d[2] & ~3u) | uint64_t{d[3] & 0xffff} << 32;
            if (addr & 7) err("PIPE_CONTROL QW write address not 8-byte aligned");
            if (d[1] & 1u << 21) { // store data index into the PPHWSP
                if (!ggtt_xlate(e.lrca + (d[2] & 0xff8), t)) return err("PPHWSP not mapped"), false;
            } else if (d[1] & 1u << 24) {
                if (!ggtt_xlate(addr, t)) return err("PIPE_CONTROL GGTT address not mapped"), false;
                uint64_t hws;
                if (ggtt_xlate(stored(e.base + 0x80), hws) && t == hws + 0x100) ++e.seqno_writes;
                else if (drop_post_sync) return true;
            } else {
                if (!ppgtt_xlate(addr, t)) return err("PIPE_CONTROL PPGTT address not mapped"), false;
            }
            lm32w(t, d[4]);
            lm32w(t + 4, d[5]);
            ++e.post_sync_writes;
        } else if (post) {
            err("PIPE_CONTROL post-sync op other than an immediate write");
        }
        return true;
    }
    if (mtl && key == 0x7877) { // 3DSTATE_MESH_CONTROL (gen125.xml), Wa_14019789679
        ++e.mesh_controls;
        if (d.size() != 3 || d[1] || d[2]) err("3DSTATE_MESH_CONTROL not 3 dwords of zero");
        return true;
    }
    if (key == 0x6904) { // PIPELINE_SELECT
        ++e.pipeline_selects;
        if (d.size() != 1) err("PIPELINE_SELECT length is not 1");
        const uint32_t mask = d[0] >> 8 & 0xff;
        if (mtl && mask != 0x93) err("PIPELINE_SELECT mask bits not 0x93 on Gfx12.5");
        if (mask & 3) e.pipeline = d[0] & 3;
        return true;
    }
    err("unknown render command");
    return false;
}

bool Sim::exec_cmd(Engine& e, uint32_t& pos, uint32_t avail) {
    uint64_t ring;
    auto ring_dw = [&](uint32_t i) {
        const uint32_t o = (pos + i * 4) % e.ring_size;
        return ggtt_xlate(e.ring_start + o, ring) ? lm32(ring) : 0xdeadbeefu;
    };
    const uint32_t dw0 = ring_dw(0);
    uint32_t len = 1;
    const uint32_t type = dw0 >> 29;
    const bool render = e.cls == 0;
    if (type == 0) {
        const uint32_t op = dw0 >> 23 & 0x3f;
        switch (op) {
        case 0x00: case 0x02: case 0x05: case 0x08: len = 1; break;
        case 0x22: len = (dw0 & 0xff) + 2; break;
        case 0x31:
            if (!render) return err("MI_BATCH_BUFFER_START on the copy engine"), false;
            len = (dw0 & 0xff) + 2;
            break;
        case 0x26:
            if (render) return err("MI_FLUSH_DW on the render engine"), false;
            len = (dw0 & 0x3f) + 2;
            break;
        default: err("unknown MI command"); return false;
        }
    } else if (type == 2 && !render) {
        len = (dw0 & 0xff) + 2;
    } else if (type == 3 && render) {
        len = (dw0 >> 16) == 0x6904 ? 1 : (dw0 & 0xff) + 2;
    } else {
        err("unknown command type");
        return false;
    }
    if (len > avail) {
        err("command crosses RING_TAIL");
        return false;
    }
    Cmd c;
    for (uint32_t i = 0; i < len; ++i) c.dw.push_back(ring_dw(i));
    pos = (pos + len * 4) % e.ring_size;
    if (e.history.size() >= 4096) e.history.erase(e.history.begin(), e.history.begin() + 2048);
    e.history.push_back(c);
    const auto& d = c.dw;
    if (type == 0) {
        const uint32_t op = dw0 >> 23 & 0x3f;
        if (op == 0x31) {
            if (len != 3) err("MI_BATCH_BUFFER_START length is not 3");
            if (!(dw0 & 1u << 8)) err("MI_BATCH_BUFFER_START not through the PPGTT");
            const uint64_t va = (d[1] & ~3u) | uint64_t{d[2] & 0xffff} << 32;
            uint64_t off;
            if (!ppgtt_xlate(va, off)) return err("MI_BATCH_BUFFER_START address not mapped"), false;
            e.batches.push_back(va);
            dump_batch(*this, va);
            exec_stores(va);
            if (on_batch) on_batch(va);
            return true;
        }
        if (op == 0x22) {
            for (uint32_t i = 1; i + 1 < len; i += 2) {
                const uint32_t r = d[i] & 0x7ffffc;
                e.lri[r] = d[i + 1];
                if (masked(r)) {
                    const uint32_t m = d[i + 1] >> 16;
                    regs[r] = (stored(r) & ~m) | (d[i + 1] & m & 0xffff);
                } else {
                    regs[r] = d[i + 1];
                }
            }
        } else if (op == 0x26) {
            ++e.flushes;
            if (len != 4) err("MI_FLUSH_DW length is not 4");
            if (dw0 & 1u << 18) ++e.tlb_inval_cmds;
            if ((dw0 >> 14 & 3) == 1) {
                uint64_t t;
                if (dw0 & 1u << 21) { // store index into the PPHWSP
                    if (!ggtt_xlate(e.lrca + (d[1] & 0xffc), t)) return err("PPHWSP not mapped"), false;
                } else if (d[1] & 4) {
                    if (d[1] & 1u << 5) err("MI_FLUSH_DW GGTT address with bit 5 set");
                    if (!ggtt_xlate(d[1] & ~7u, t)) return err("MI_FLUSH_DW GGTT address not mapped"), false;
                    uint64_t hws;
                    if (ggtt_xlate(stored(e.base + 0x80), hws) && t == hws + 0x100) ++e.seqno_writes;
                } else {
                    err("MI_FLUSH_DW post-sync through the PPGTT");
                    return false;
                }
                lm32w(t, d[3]);
            }
        }
        return true;
    }
    if (render) return exec_render(e, d);
    const uint32_t op = dw0 >> 22 & 0x7f;
    if (op == 0x50) { // XY_COLOR_BLT, gen50.xml layout with a 64-bit address (7 dwords)
        ++e.color_blts;
        if (len != 7) err("XY_COLOR_BLT length is not 7");
        if ((dw0 >> 20 & 3) != 3) err("XY_COLOR_BLT 32bpp byte mask is not RGBA");
        if ((d[1] >> 24 & 7) != 3) err("XY_COLOR_BLT color depth is not 32 bit");
        if ((d[1] >> 16 & 0xff) != 0xf0) err("XY_COLOR_BLT ROP is not PATCOPY");
        const uint32_t pitch = d[1] & 0xffff, x1 = d[2] & 0xffff, y1 = d[2] >> 16, x2 = d[3] & 0xffff, y2 = d[3] >> 16;
        const uint64_t base = d[4] | uint64_t{d[5]} << 32;
        if (base & 63) err("XY_COLOR_BLT base not 64-byte aligned");
        if (!pitch || (pitch & 3) || x2 <= x1 || y2 <= y1) return err("XY_COLOR_BLT bad rectangle"), false;
        for (uint32_t y = y1; y < y2; ++y)
            for (uint32_t x = x1; x < x2; ++x)
                if (!gpu_rw32(base + uint64_t{y} * pitch + x * 4, nullptr, &d[6])) return false;
        return true;
    }
    if (op == 0x42) { // XY_FAST_COPY_BLT, i915 intel_migrate.c layout (10 dwords)
        ++e.fast_copies;
        if (len != 10) err("XY_FAST_COPY_BLT length is not 10");
        if (dw0 & (3u << 20 | 3u << 13)) err("XY_FAST_COPY_BLT tiled surface");
        if ((d[1] >> 24 & 3) != 3) err("XY_FAST_COPY_BLT color depth is not 32 bit");
        const uint32_t dp = d[1] & 0xffff, sp = d[7] & 0xffff;
        const uint32_t dx1 = d[2] & 0xffff, dy1 = d[2] >> 16, dx2 = d[3] & 0xffff, dy2 = d[3] >> 16;
        const uint32_t sx1 = d[6] & 0xffff, sy1 = d[6] >> 16;
        const uint64_t dst = d[4] | uint64_t{d[5]} << 32, src = d[8] | uint64_t{d[9]} << 32;
        if ((dst | src) & 63) err("XY_FAST_COPY_BLT base not 64-byte aligned");
        if (!dp || !sp || (dp & 3) || (sp & 3) || dx2 <= dx1 || dy2 <= dy1) return err("XY_FAST_COPY_BLT bad rect"), false;
        const uint32_t w = dx2 - dx1, h = dy2 - dy1;
        const uint64_t d0 = dst + uint64_t{dy1} * dp + dx1 * 4, d1 = dst + uint64_t{dy2 - 1} * dp + dx2 * 4;
        const uint64_t s0 = src + uint64_t{sy1} * sp + sx1 * 4, s1 = src + uint64_t{sy1 + h - 1} * sp + (sx1 + w) * 4;
        if (d0 < s1 && s0 < d1) {
            // Byte ranges intersect; only a real pixel overlap is undefined for the engine.
            for (uint32_t y = 0; y < h; ++y) {
                const uint64_t ra = dst + uint64_t{dy1 + y} * dp + dx1 * 4;
                for (uint32_t yy = 0; yy < h; ++yy) {
                    const uint64_t rb = src + uint64_t{sy1 + yy} * sp + sx1 * 4;
                    if (ra < rb + w * 4 && rb < ra + w * 4) return err("XY_FAST_COPY_BLT source and destination overlap"), false;
                }
            }
        }
        std::vector<uint32_t> row(w);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x)
                if (!gpu_rw32(src + uint64_t{sy1 + y} * sp + (sx1 + x) * 4, &row[x], nullptr)) return false;
            for (uint32_t x = 0; x < w; ++x)
                if (!gpu_rw32(dst + uint64_t{dy1 + y} * dp + (dx1 + x) * 4, nullptr, &row[x])) return false;
        }
        return true;
    }
    if (op == 0x41 || op == 0x44) { // XY_BLOCK_COPY_BLT, XY_FAST_COLOR_BLT (gen120.xml; Gfx12.5: ACM vol 2a)
        const bool blt = op == 0x41;
        ++(blt ? e.block_copies : e.fast_colors);
        const uint32_t depth = dw0 >> 19 & 7, cpp = depth == 5 ? 16 : 1u << depth;
        if (len != (mtl ? (blt ? 22u : 16u) : (blt ? 12u : 11u))) return err("2D command length"), false;
        if (dw0 & 0x0007ff00u || depth > (blt ? 5u : 2u) || depth == 4) return err("2D command color depth or reserved bits"), false;
        // surface: pitch in dwords when tiled (bits 31:30 = 1 Y tiles, Gfx12.5 2 Tile4), 128 byte x 32 row tiles
        struct Surf2d {
            uint64_t base;
            uint32_t pitch;
            bool tiled, t4;
            uint64_t at(uint32_t xb, uint32_t y) const {
                if (!tiled) return base + uint64_t{y} * pitch + xb;
                const uint64_t tile = base + uint64_t{y / 32} * pitch * 32 + xb / 128 * 4096;
                return tile + (t4 ? tile4(xb % 128, y % 32) : xb % 128 / 16 * 512 + y % 32 * 16 + xb % 16);
            }
        };
        const uint32_t mocs = mtl ? 9u << 1 : igpu ? 3u << 1 : 2u, tiling = mtl ? 2u : 1u;
        auto surf = [&](uint32_t dw, uint64_t base) {
            if ((dw >> 21 & 0x7f) != mocs || (dw & (1u << 18 | 1u << 19 | 1u << 20)) || (!mtl && dw & (1u << 28 | 1u << 29)))
                err("2D command MOCS or reserved bits");
            if (dw >> 30 && dw >> 30 != tiling) err("2D command tiling");
            const bool t = dw >> 30 == tiling;
            const uint32_t p = ((dw & 0x3ffff) + 1) * (t ? 4 : 1);
            if (t && (p % 128 || base & 4095)) err("tiled pitch or base");
            return Surf2d{base, p, t, mtl};
        };
        // Gfx12.5 surface state: 2D, the rectangle inside width x height (U14-1), no LOD, array index or offsets
        auto surf_state = [&](const uint32_t* st, uint32_t x1, uint32_t y1, bool need) {
            if (!need && !st[0] && !st[1] && !st[2]) return;
            const uint32_t w = (st[0] >> 14 & 0x3fff) + 1, h = (st[0] & 0x3fff) + 1;
            if (st[0] >> 29 != 1) err("2D command surface type is not 2D");
            if (x1 > w || y1 > h) err("2D command rectangle outside the surface");
            if (st[1] >> 21 || st[1] & 0xf || st[2] >> 21) err("2D command depth, LOD or array index");
        };
        const Surf2d to = surf(d[1], d[4] | uint64_t{d[5]} << 32);
        const uint32_t w0 = d[2] & 0xffff, y0 = d[2] >> 16, x1 = d[3] & 0xffff, y1 = d[3] >> 16;
        if (x1 <= w0 || y1 <= y0 || x1 > 0x7fff || y1 > 0x7fff || x1 * cpp > to.pitch) return err("2D command rectangle"), false;
        if (d[6] || (blt && d[11])) err("2D command offsets");
        if (mtl) {
            for (uint32_t i = blt ? 12 : 11; i < (blt ? 16u : 13u); ++i)
                if (d[i]) err("2D command compression or clear value");
            surf_state(&d[blt ? 16 : 13], x1, y1, blt || to.tiled);
        }
        const uint32_t w = (x1 - w0) * cpp, h = y1 - y0;
        if (!blt) {
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t i = 0; i < w; ++i) {
                    uint8_t* p = gpu_span(to.at(w0 * cpp + i, y0 + y), 1);
                    if (!p) return false;
                    *p = static_cast<uint8_t>(d[7] >> 8 * (i % cpp));
                }
            return true;
        }
        const Surf2d from = surf(d[8], d[9] | uint64_t{d[10]} << 32);
        const uint32_t sx = (d[7] & 0xffff) * cpp, sy = d[7] >> 16;
        if (sx + w > from.pitch) return err("2D command source rectangle"), false;
        if (mtl) surf_state(&d[19], (d[7] & 0xffff) + (x1 - w0), sy + h, true);
        if (!to.tiled && !from.tiled)
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t yy = 0; yy < h; ++yy) {
                    const uint64_t a = to.at(w0 * cpp, y0 + y), c = from.at(sx, sy + yy);
                    if (a < c + w && c < a + w) return err("XY_BLOCK_COPY_BLT source and destination overlap"), false;
                }
        const uint32_t run = to.tiled || from.tiled ? 1 : w;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t i = 0; i < w; i += run) {
                const uint64_t a = to.at(w0 * cpp + i, y0 + y);
                const uint64_t c = from.at(sx + i, sy + y);
                uint64_t off, pte = 0;
                std::vector<uint8_t> sys;
                const uint8_t* q = nullptr;
                if (ppgtt_xlate(c, off, &pte) && !(pte & 1u << 11)) {
                    for (uint32_t k = 0; k < run; ++k) {
                        uint32_t v;
                        if (!gpu_rw32((c + k) & ~3ull, &v, nullptr)) return false;
                        sys.push_back(reinterpret_cast<uint8_t*>(&v)[(c + k) & 3]);
                    }
                    q = sys.data();
                } else {
                    q = gpu_span(c, run);
                }
                if (!q || !ppgtt_xlate(a, off, &pte)) return err("2D command fault"), false;
                if (pte & 1u << 11) {
                    uint8_t* p = gpu_span(a, run);
                    if (!p) return false;
                    memcpy(p, q, run);
                    continue;
                }
                for (uint32_t k = 0; k < run; ++k) { // system memory, checked there
                    uint32_t v;
                    if (!gpu_rw32((a + k) & ~3ull, &v, nullptr)) return false;
                    reinterpret_cast<uint8_t*>(&v)[(a + k) & 3] = q[k];
                    if (!gpu_rw32((a + k) & ~3ull, nullptr, &v)) return false;
                }
            }
        return true;
    }
    err("unknown 2D command");
    return false;
}

void Sim::engine_exec(Engine& e) {
    uint32_t budget = exec_budget; // dwords per tick; small budgets keep the context active across submissions
    while (e.head != e.tail && budget && e.errors.empty()) {
        const uint32_t avail = ((e.tail + e.ring_size - e.head) % e.ring_size) / 4;
        uint32_t pos = e.head;
        if (!exec_cmd(e, pos, avail)) break;
        const uint32_t used = ((pos + e.ring_size - e.head) % e.ring_size) / 4;
        budget = used > budget ? 0 : budget - used;
        e.head = pos;
    }
}

void Sim::engine_tick(Engine& e) {
    cur = &e;
    if (engine_hang || e.hung || !e.errors.empty()) return;
    if (e.pending) {
        const uint32_t lrca = static_cast<uint32_t>(e.desc & 0xfffff000u), id = mtl ? e.desc >> 39 & 0xffff : e.desc >> 37 & 0x7ff;
        const bool lite = e.active && lrca == e.lrca && !(e.desc & 4);
        if (e.desc & 4) ++e.force_restores;
        const uint32_t away = e.active ? e.ctx_id : mtl ? 0xffff : 0x7ff;
        e.lrca = lrca;
        e.ctx_id = id;
        if (lite) ++e.lite_restores;
        engine_restore(e, !lite);
        // Xe-HP CSB (ACM vol 2d "Context Status"): IDs in 25:10, switched to the new queue in bit 1 of the upper dword
        if (mtl) csb_write(e, id << 10, away << 10 | 2);
        else csb_write(e, 1u | id << 15, away << 15);
        e.active = true;
        e.pending = false;
    }
    if (!e.active) return;
    engine_exec(e);
    if (e.head == e.tail || !e.errors.empty()) {
        uint64_t img; // context save: RING_HEAD and the cleared restore-inhibit
        if (ggtt_xlate(e.lrca + 4096, img)) {
            lm32w(img + 5 * 4, e.head);
            lm32w(img + 3 * 4, (lm32(img + 3 * 4) & 0xffff) & ~1u);
        }
        if (mtl) csb_write(e, 0xffffu << 10, e.ctx_id << 10);
        else csb_write(e, 0x7ffu << 15, e.ctx_id << 15);
        e.active = false;
    }
    cur = &eng;
}

} // namespace sim
