// Host test of the Qualcomm Adreno 7xx driver: chip table, PM4, RPMh votes, page tables, HFI and a GMU model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/gmu.h"
#include "drivers/qcom-adreno/gpu.h"
#include "drivers/qcom-adreno/border.h"
#include "drivers/qcom-adreno/cs.h"
#include "drivers/qcom-adreno/rt.h"
#include "drivers/qcom-adreno/gfx.h"
#include "drivers/qcom-adreno/prim.h"
#include "drivers/qcom-adreno/vfd.h"
#include "drivers/qcom-adreno/blit.h"
#include "drivers/qcom-adreno/tex.h"
#include "drivers/qcom-adreno/mem.h"
#include "drivers/qcom-adreno/prog.h"
#include "drivers/qcom-adreno/surf.h"
#include "drivers/qcom-adreno/queue.h"
#include "drivers/qcom-adreno/hooks.h"
#include "drivers/qcom-adreno/static_regs.h"
#include "drivers/qcom-adreno/draw.h"
#include "drivers/qcom-adreno/border.h"
#include "drivers/qcom-adreno/desc.h"
#include "drivers/qcom-adreno/layout.h"
#include "drivers/qcom-adreno/hfi.h"
#include "drivers/qcom-adreno/mmu.h"
#include "drivers/qcom-adreno/pm4.h"
#include "drivers/qcom-adreno/regs.h"
#include "drivers/qcom-adreno/rpmh.h"

using namespace fb::adreno;

namespace usr { // the allocator of usr::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                                                   \
    do {                                                                                                           \
        ++g_checks;                                                                                                \
        if (!(c)) {                                                                                                \
            ++g_fail;                                                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                               \
        }                                                                                                          \
    } while (0)
#define CHECK_EQ(a, b)                                                                                             \
    do {                                                                                                           \
        ++g_checks;                                                                                                \
        const unsigned long long va_ = (a), vb_ = (b);                                                             \
        if (va_ != vb_) {                                                                                          \
            ++g_fail;                                                                                              \
            std::printf("FAIL %s:%d: %s = 0x%llx, expected 0x%llx\n", __FILE__, __LINE__, #a, va_, vb_);          \
        }                                                                                                          \
    } while (0)

// ---- DMA memory and physical address space of the model ----

struct PhysBuf {
    uint64_t pa;
    uint8_t* cpu;
    size_t bytes;
};

struct Phys {
    std::vector<PhysBuf> bufs;
    uint64_t next = 0x880000000ull;
    size_t live = 0;

    bool alloc(size_t bytes, DmaBuf& out) {
        const size_t sz = (bytes + 4095) & ~size_t(4095);
        // 2 MiB alignment for large buffers so that block mappings are exercised
        const uint64_t align = sz >= (2u << 20) ? (2u << 20) : 4096;
        next = (next + align - 1) & ~(align - 1);
        uint8_t* p = static_cast<uint8_t*>(std::aligned_alloc(4096, sz));
        if (!p) return false;
        std::memset(p, 0, sz);
        bufs.push_back({next, p, sz});
        out = DmaBuf{p, next, sz};
        next += sz;
        ++live;
        return true;
    }
    void free(DmaBuf& b) {
        for (size_t i = 0; i < bufs.size(); ++i)
            if (bufs[i].cpu == b.cpu) {
                std::free(bufs[i].cpu);
                bufs.erase(bufs.begin() + static_cast<long>(i));
                --live;
                break;
            }
        b = DmaBuf{};
    }
    uint8_t* cpu(uint64_t pa) const {
        for (const PhysBuf& b : bufs)
            if (pa >= b.pa && pa < b.pa + b.bytes) return b.cpu + (pa - b.pa);
        return nullptr;
    }
};

// Own AArch64 stage 1 walk of the model (4 KiB granule), independent of mmu.cc
static uint64_t walk(const Phys& ph, uint64_t ttbr, uint32_t va_bits, uint64_t va, uint64_t* desc_out = nullptr) {
    uint32_t level = va_bits > 39 ? 0 : 1;
    uint64_t table = ttbr;
    for (;; ++level) {
        const uint32_t shift = 39 - 9 * level;
        const uint8_t* t = ph.cpu(table);
        if (!t) return ~0ull;
        uint64_t d;
        std::memcpy(&d, t + 8 * ((va >> shift) & 511), 8);
        if (!(d & 1)) return ~0ull;
        const uint64_t addr = d & 0x0000fffffffff000ull;
        if (level == 3) {
            if ((d & 3) != 3) return ~0ull;
            if (desc_out) *desc_out = d;
            return addr | (va & 0xfff);
        }
        if ((d & 3) == 1) {
            if (level == 0) return ~0ull;
            if (desc_out) *desc_out = d;
            const uint64_t m = (1ull << shift) - 1;
            return (addr & ~m) | (va & m);
        }
        table = addr;
    }
}

// ---- GMU, RSC and GPU register model ----

struct Model {
    Phys phys;
    std::vector<uint32_t> gpu, gmu, rscc, pdc, cx;
    Platform p;
    uint32_t gmu_base = 0; // GPU map dword index of the GMU block
    uint64_t now = 0;

    // GMU firmware state
    bool fw_running = false, fw_dead = false, hfi_dead = false;
    uint32_t intr_info = 0;
    uint32_t itcm_writes = 0, dtcm_writes = 0;
    uint32_t fw_init_value = 0;
    bool boot_regs_ok = false;
    SmmuTables gmu_tables{};
    bool gmu_attached = false;
    uint32_t qmp_msgs = 0;
    bool qmp_ok = true;
    bool secure_scm = false;
    uint32_t power_ons = 0, power_offs = 0, gx_collapses = 0;
    uint64_t hub_hz = 0;

    // HFI as the GMU sees it
    uint32_t expect_seq = 1;
    bool seq_ok = true, pad_ok = true;
    uint32_t inject_error = 0;  // F2H error messages before the next ack
    uint32_t inject_stale = 0;  // acks with a wrong sequence number before the next ack
    uint32_t nack_id = 0xffff;  // command id answered with an error code
    struct Msg {
        uint32_t id, seq;
        std::vector<uint32_t> body; // with header
    };
    std::vector<Msg> msgs;
    bool gx_on = false;

    // Command processor model
    SmmuTables gpu_tables{};
    bool gpu_attached = false;
    uint64_t cur_ttbr0 = 0;
    uint32_t cur_asid = 0, pt_switches = 0;
    uint32_t cp_rptr = 0;
    uint32_t thread = 3;
    bool cp_stalled = false, cp_bad = false;
    std::vector<uint32_t> me_init;
    std::vector<uint32_t> ops; // type 7 opcodes in ring order
    uint32_t ibs_run = 0, secure_off = 0, fence_irqs = 0, blits = 0;
    struct Exec {
        uint32_t groups[3];
        uint64_t base;
        uint32_t consts_vec4;
    };
    std::vector<Exec> execs;
    struct DrawRec {
        uint32_t initiator, instances, count;
        uint64_t vs_base, fs_base, index_iova;
    };
    std::vector<DrawRec> draws;
    uint32_t last_consts = 0;
    bool smmu_fault_pending = false;
    uint64_t fault_iova = 0;
    std::string cp_error;

    // The CP_PROTECT ranges the driver programmed; with them off, everything below 0x1000
    bool protected_reg(uint32_t r) const {
        const uint32_t cntl = gpu[reg::kCpProtectCntl];
        if (!(cntl & reg::kProtectAccessEn)) return r < 0x1000;
        for (uint32_t i = 0; i < 48; ++i) {
            const uint32_t v = gpu[reg::kCpProtect0 + i], base = v & 0x3ffff, len = (v >> 18) & 0x1fff;
            if (!v) continue;
            if (r >= base && (r <= base + len || (i == 47 && cntl & reg::kProtectLastSpanInfRange))) return true;
        }
        return false;
    }

    Model() {
        gpu.assign(0x40000 / 4, 0);
        gmu.assign(0x35000 / 4, 0);
        rscc.assign(0x10000 / 4, 0);
        pdc.assign(0x10000 / 4, 0);
        cx.assign(0x2000 / 4, 0); // SM8650 size, SW_FUSE_VALUE lies above 4 KiB
        p.gpu = {gpu.data(), 0x03d00000, 0x40000};
        p.gmu = {gmu.data(), 0x03d6a000, 0x35000};
        p.rscc = {rscc.data(), 0x03d50000, 0x10000};
        p.pdc = {pdc.data(), 0x0b280000, 0x10000};
        p.cx_mem = {cx.data(), 0x03d9e000, 0x2000};
        gmu_base = (0x03d6a000 - 0x03d00000) / 4;
        p.ctx = this;
        p.dma_alloc = [](void* c, size_t b, DmaBuf& o) { return static_cast<Model*>(c)->phys.alloc(b, o); };
        p.dma_free = [](void* c, DmaBuf& b) { static_cast<Model*>(c)->phys.free(b); };
        p.delay_us = [](void* c, uint32_t us) { static_cast<Model*>(c)->now += us; };
        p.now_us = [](void* c) { return static_cast<Model*>(c)->now; };
        p.power_on = [](void* c, uint64_t hub) {
            Model* m = static_cast<Model*>(c);
            ++m->power_ons, m->hub_hz = hub;
            return true;
        };
        p.power_off = [](void* c) { ++static_cast<Model*>(c)->power_offs; };
        p.gx_collapse = [](void* c) {
            Model* m = static_cast<Model*>(c);
            ++m->gx_collapses, m->gx_on = false;
        };
        p.secure_init = [](void* c) { return static_cast<Model*>(c)->secure_scm ? 1 : 0; };
        p.qmp_send = [](void* c, const char* msg) {
            Model* m = static_cast<Model*>(c);
            ++m->qmp_msgs;
            return m->qmp_ok && std::strcmp(msg, "{class: gpu, res: acd, val: 1}") == 0;
        };
        p.smmu_attach = [](void* c, SmmuContext ctx, const SmmuTables& t, uint32_t& cb) {
            Model* m = static_cast<Model*>(c);
            if (ctx == SmmuContext::kGpu) {
                m->gpu_tables = t, m->gpu_attached = true, cb = 0;
                m->cur_ttbr0 = t.ttbr0, m->cur_asid = t.asid;
                return true;
            }
            m->gmu_tables = t, m->gmu_attached = true, cb = 5;
            return true;
        };
        p.smmu_detach = [](void* c, SmmuContext ctx) {
            Model* m = static_cast<Model*>(c);
            (ctx == SmmuContext::kGpu ? m->gpu_attached : m->gmu_attached) = false;
        };
        p.smmu_fault = [](void* c, SmmuFault& f) {
            Model* m = static_cast<Model*>(c);
            if (!m->smmu_fault_pending) return false;
            f.iova = m->fault_iova;
            return true;
        };
        p.smmu_resume = [](void* c, bool) { static_cast<Model*>(c)->smmu_fault_pending = false; };
    }

    uint8_t* gmu_va(uint32_t iova) const {
        const uint64_t pa = walk(phys, gmu_tables.ttbr0, gmu_tables.va_bits, iova);
        return pa == ~0ull ? nullptr : phys.cpu(pa);
    }
    uint32_t hfi_ld(uint32_t dword) const {
        uint32_t v = 0;
        if (uint8_t* b = gmu_va(gmu[reg::kGmuHfiQtblAddr - gmu_base] + 4 * dword)) std::memcpy(&v, b, 4);
        return v;
    }
    void hfi_st(uint32_t dword, uint32_t v) {
        if (uint8_t* b = gmu_va(gmu[reg::kGmuHfiQtblAddr - gmu_base] + 4 * dword)) std::memcpy(b, &v, 4);
    }
    static uint32_t qh(uint32_t q, uint32_t f) { return 6 + 12 * q + f; }

    void respond(const std::vector<uint32_t>& m) {
        const uint32_t size = hfi_ld(qh(1, 3));
        uint32_t w = hfi_ld(qh(1, 11));
        for (uint32_t v : m) hfi_st(1024 * 2 + w, v), w = (w + 1) % size;
        while (w % 4) hfi_st(1024 * 2 + w, 0xfafafafau), w = (w + 1) % size;
        hfi_st(qh(1, 11), w);
    }

    void process_commands() {
        if (hfi_dead || !fw_running) return;
        const uint32_t size = hfi_ld(qh(0, 3));
        uint32_t r = hfi_ld(qh(0, 10));
        const uint32_t w = hfi_ld(qh(0, 11));
        while (r != w) {
            const uint32_t h = hfi_ld(1024 + r);
            const uint32_t n = (h >> 8) & 0xff;
            Msg m{h & 0xff, h >> 20, {}};
            for (uint32_t i = 0; i < n; ++i) m.body.push_back(hfi_ld(1024 + r)), r = (r + 1) % size;
            while (r % 4) {
                if (hfi_ld(1024 + r) != 0xfafafafau) pad_ok = false;
                r = (r + 1) % size;
            }
            if (((h >> 16) & 0xf) != 0 || m.seq != expect_seq) seq_ok = false;
            expect_seq = (m.seq + 1) % 0xfff;
            for (; inject_error; --inject_error) respond({100u | 3u << 8, 0x1234u, 0});
            for (; inject_stale; --inject_stale) respond({126u | 3u << 8 | 1u << 16, h ^ (1u << 20), 0});
            const bool nack = m.id == nack_id;
            respond({126u | 4u << 8 | 1u << 16, h, nack ? 22u : 0u, 0xc0ffee00u | m.id});
            if (m.id == hfi::kH2fStart) gx_on = true;
            if (m.id == hfi::kH2fPrepareSlumber) gx_on = false;
            msgs.push_back(std::move(m));
        }
        hfi_st(qh(0, 10), r);
        intr_info |= reg::kGmu2HostMsgq;
    }

    uint32_t rd(volatile uint32_t* a) {
        auto in = [&](std::vector<uint32_t>& v) {
            return a >= v.data() && a < v.data() + v.size() ? static_cast<uint32_t>(a - v.data()) : ~0u;
        };
        if (uint32_t i = in(gmu); i != ~0u) {
            const uint32_t r = i + gmu_base;
            if (r == reg::kGmuGmu2HostIntrInfo) return intr_info;
            if (r == reg::kGmuAoGpuCxBusyStatus) return 0;
            if (r == reg::kGmuSptpracPwrClkStatus) return gx_on ? 0 : (reg::kGxHmGdscPowerOff | reg::kGxHmClkOff);
            return gmu[i];
        }
        if (uint32_t i = in(rscc); i != ~0u) {
            if (i >= reg::kRscTcs0Drv0Status && i < reg::kRscTcs0Drv0Status + 10 * 0xa8 + 8) return 1;
            return rscc[i];
        }
        for (auto* v : {&gpu, &pdc, &cx})
            if (uint32_t i = in(*v); i != ~0u) return (*v)[i];
        std::printf("FAIL: read outside the model at %p\n", static_cast<volatile void*>(a));
        ++g_fail;
        return 0;
    }

    void wr(volatile uint32_t* a, uint32_t v) {
        auto in = [&](std::vector<uint32_t>& vec) {
            return a >= vec.data() && a < vec.data() + vec.size() ? static_cast<uint32_t>(a - vec.data()) : ~0u;
        };
        if (uint32_t i = in(gmu); i != ~0u) {
            const uint32_t r = i + gmu_base;
            const uint32_t old = gmu[i];
            gmu[i] = v;
            if (r >= reg::kGmuCm3ItcmStart && r < reg::kGmuCm3ItcmStart + 0x1000) ++itcm_writes;
            if (r >= reg::kGmuCm3DtcmStart && r < reg::kGmuCm3DtcmStart + 0x1000) ++dtcm_writes;
            if (r == reg::kGmuCm3Sysreset) {
                if (v) fw_running = false;
                if (!v && old == 1 && !fw_dead) {
                    boot_regs_ok = gmu[reg::kGmuCm3BootConfig - gmu_base] == 2 &&
                                   gmu[reg::kGmuHfiQtblInfo - gmu_base] == 1 &&
                                   gmu[reg::kGmuCm3Cfg - gmu_base] == 0x4052 &&
                                   gmu[reg::kGmuHfiQtblAddr - gmu_base] == kGmuHfiIova;
                    fw_running = true;
                    gmu[reg::kGmuCm3FwInitResult - gmu_base] =
                        gmu[reg::kGmuCoreFwVersion - gmu_base] > 0x20010004u ? 0x100u : 0xbabefaceu;
                    fw_init_value = gmu[reg::kGmuCm3FwInitResult - gmu_base];
                }
            } else if (r == reg::kGmuHfiCtrlInit && v == 1 && fw_running) {
                gmu[reg::kGmuHfiCtrlStatus - gmu_base] = 1;
            } else if (r == reg::kGmuHost2GmuIntrSet) {
                if (v & 1) process_commands();
                if (fw_running && (v & (1u << 30))) intr_info |= 1u << 31;
                if (fw_running && (v & (1u << 28))) intr_info |= 1u << 30;
                gmu[i] = 0;
            } else if (r == reg::kGmuGmu2HostIntrClr) {
                intr_info &= ~v;
            } else if (r == reg::kGmuRscControlReq) {
                gmu[reg::kGmuRscControlAck - gmu_base] = v & 2;
                if (v == 1) rscc[reg::kRscStatus0Drv0] |= 1u << 16;
            }
            return;
        }
        if (uint32_t i = in(gpu); i != ~0u) {
            if (i == reg::kRbbmIntClearCmd) {
                gpu[reg::kRbbmInt0Status] &= ~v;
                return;
            }
            gpu[i] = v;
            if (i == reg::kGbifHalt) gpu[reg::kGbifHaltAck] = v;
            if (i == reg::kRbbmGbifHalt) gpu[reg::kRbbmGbifHaltAck] = v;
            if (i == reg::kCpSqeCntl && v == 1) cp_start();
            if (i == reg::kCpRbWptr) cp_run();
            return;
        }
        for (auto* vec : {&rscc, &pdc, &cx})
            if (uint32_t i = in(*vec); i != ~0u) {
                (*vec)[i] = v;
                return;
            }
        std::printf("FAIL: write outside the model at %p\n", static_cast<volatile void*>(a));
        ++g_fail;
    }

    // GPU access through the SMMU: bit 48 selects TTBR1; unprivileged accesses need the EL0 permission
    uint8_t* gpu_va(uint64_t va, bool write, bool priv) {
        const bool upper = va & mmu::kUpperHalf;
        uint64_t d = 0;
        const uint64_t pa = walk(phys, upper ? gpu_tables.ttbr1 : cur_ttbr0, 48, va & mmu::kVaMask, &d);
        if (pa == ~0ull || (write && (d & mmu::kDescApReadOnly)) || (!priv && !(d & mmu::kDescApUnpriv))) {
            if (!smmu_fault_pending) fault_iova = va;
            smmu_fault_pending = true;
            return nullptr;
        }
        return phys.cpu(pa);
    }
    bool gpu_ld(uint64_t va, uint32_t& v, bool priv) {
        uint8_t* b = gpu_va(va, false, priv);
        if (b) std::memcpy(&v, b, 4);
        return b;
    }
    bool gpu_st(uint64_t va, uint32_t v, bool priv) {
        uint8_t* b = gpu_va(va, true, priv);
        if (b) std::memcpy(b, &v, 4);
        return b;
    }
    uint64_t reg64(uint32_t r) const { return gpu[r] | static_cast<uint64_t>(gpu[r + 1]) << 32; }

    void cp_start() {
        cp_rptr = 0, cp_stalled = false;
        // The SQE runs the firmware at SQE_INSTR_BASE
        uint32_t w = 0;
        if (!gpu_ld(reg64(reg::kCpSqeInstrBase), w, true) || w != 0x5ce00001u) cp_fail("SQE image");
    }
    void cp_fail(const char* why) {
        if (cp_error.empty()) cp_error = why;
        cp_bad = true;
    }
    static bool parity_ok(uint32_t v, uint32_t bit) { return ((__builtin_popcount(v) & 1) ^ 1) == bit; }

    // Runs one packet stream; ring words come from fetch(i). Returns false when the CP stops in it.
    bool cp_exec(const std::function<uint32_t(uint32_t)>& fetch, uint32_t dwords, bool ring, uint32_t& pos) {
        while (pos < dwords) {
            const uint32_t h = fetch(pos);
            const uint32_t t = h >> 28;
            uint32_t n = 0;
            if (t == 4) {
                n = h & 0x7f;
                const uint32_t r = (h >> 8) & 0x3ffff;
                if (!parity_ok(n, (h >> 7) & 1) || !parity_ok(r, (h >> 27) & 1)) return cp_fail("type 4 parity"), false;
                for (uint32_t i = 0; !ring && i < n; ++i)
                    if (protected_reg(r + i)) return cp_fail("protected register from an IB"), false;
                for (uint32_t i = 0; i < n; ++i) {
                    gpu[r + i] = fetch(pos + 1 + i);
                    if (r + i == reg::kRbbmPerfctrSramInitCmd) gpu[reg::kRbbmPerfctrSramInitStatus] = 1;
                }
            } else if (t == 7) {
                n = h & 0x3fff;
                const uint32_t op = (h >> 16) & 0x7f;
                if (!parity_ok(n, (h >> 15) & 1) || !parity_ok(op, (h >> 23) & 1) || (h & 0x0f004000u))
                    return cp_fail("type 7 header"), false;
                auto a = [&](uint32_t i) { return fetch(pos + 1 + i); };
                auto a64 = [&](uint32_t i) { return a(i) | static_cast<uint64_t>(a(i + 1)) << 32; };
                if (ring) ops.push_back(op);
                switch (op) {
                    case pm4::kNop:
                        if (n == 1 && a(0) == 0xdeadbeefu) return cp_stalled = true, false;
                        break;
                    case pm4::kThreadControl:
                        if (n != 1) return cp_fail("THREAD_CONTROL size"), false;
                        thread = a(0) & 3;
                        break;
                    case pm4::kMeInit:
                        if (n != 7) return cp_fail("ME_INIT size"), false;
                        me_init.clear();
                        for (uint32_t i = 0; i < 7; ++i) me_init.push_back(a(i));
                        break;
                    case pm4::kSmmuTableUpdate:
                        if (!ring || n != 4 || thread != pm4::kThreadBr) return cp_fail("SMMU_TABLE_UPDATE"), false;
                        cur_ttbr0 = a(0) | static_cast<uint64_t>(a(1) & 0xffff) << 32, cur_asid = a(1) >> 16;
                        if (!phys.cpu(cur_ttbr0)) return cp_fail("TTBR0 not a table"), false;
                        ++pt_switches;
                        break;
                    case pm4::kMemWrite:
                        for (uint32_t i = 2; i < n; ++i)
                            if (!gpu_st(a64(0) + 4 * (i - 2), a(i), ring)) return false;
                        break;
                    case pm4::kEventWrite7:
                        if (n == 4 && (a(0) & pm4::kEvWriteEnabled)) {
                            if (!gpu_st(a64(1), a(3), ring)) return false;
                            if (a(0) & pm4::kEvIrq) gpu[reg::kRbbmInt0Status] |= reg::kIntCpCacheFlushTs, ++fence_irqs;
                        } else if (n != 1) {
                            return cp_fail("EVENT_WRITE size"), false;
                        }
                        break;
                    case pm4::kWaitTimestamp: {
                        uint32_t v = 0;
                        if (n != 4 || !gpu_ld(a64(1), v, ring)) return cp_fail("WAIT_TIMESTAMP"), false;
                        if (static_cast<int32_t>(v - a(3)) < 0) return cp_stalled = true, false;
                        break;
                    }
                    case pm4::kWaitRegMem:
                        if (n != 6 || (a(0) & 7) != pm4::kWaitEq) return cp_fail("WAIT_REG_MEM"), false;
                        if ((gpu[a(1)] & a(4)) != a(3)) return cp_stalled = true, false;
                        break;
                    case pm4::kIndirectBuffer: {
                        if (!ring || n != 3) return cp_fail("IB"), false;
                        const uint64_t ib = a64(0);
                        const uint32_t sz = a(2);
                        uint32_t ipos = 0;
                        bool fault = false;
                        auto ifetch = [&](uint32_t i) {
                            uint32_t v = 0;
                            if (!gpu_ld(ib + 4ull * i, v, false)) fault = true;
                            return fault ? 0x70108000u : v; // NOPs after a fault
                        };
                        const bool ok = cp_exec(ifetch, sz, false, ipos);
                        if (fault) return false;
                        if (!ok) return false;
                        ++ibs_run;
                        break;
                    }
                    case pm4::kSetSecureMode:
                        if (n == 1 && a(0) == 0) ++secure_off;
                        break;
                    case pm4::kExecCs:
                        if (n != 4 || ring) return cp_fail("EXEC_CS"), false;
                        execs.push_back({{a(1), a(2), a(3)}, reg64(reg::kSpCsBase), last_consts});
                        break;
                    case pm4::kDrawIndxOffset:
                        if ((n != 3 && n != 7) || ring) return cp_fail("DRAW_INDX_OFFSET"), false;
                        draws.push_back({a(0), a(1), a(2), reg64(reg::kSpVsBase), reg64(reg::kSpPsBase), n == 7 ? a64(4) : 0});
                        break;
                    case pm4::kLoadState6Geom:
                    case pm4::kLoadState6Frag:
                        if (n < 3 || ring) return cp_fail("LOAD_STATE6"), false;
                        if (((a(0) >> 14) & 3) == pm4::kStConstants) {
                            last_consts = a(0) >> 22;
                            if (n != 3 + 4 * last_consts) return cp_fail("LOAD_STATE6 size"), false;
                        }
                        break;
                    case pm4::kWaitForIdle:
                        if (n) return cp_fail("WAIT_FOR_IDLE size"), false;
                        break;
                    case pm4::kSetMarker:
                    case pm4::kResetContextState:
                        break;
                    case pm4::kSkipIb2EnableGlobal:
                    case pm4::kSkipIb2EnableLocal:
                    case pm4::kSetVisibilityOverride:
                        if (n != 1 || ring) return cp_fail("render pass packet"), false;
                        break;
                    case pm4::kBlit:
                        if (n != 1 || ring || a(0) != pm4::kBlitOpScale) return cp_fail("BLIT"), false;
                        ++blits;
                        break;
                    default:
                        return cp_fail("unknown opcode"), false;
                }
            } else {
                std::printf("CP: bad header 0x%08x at rptr %u + %u, ring %d:", h, cp_rptr, pos, ring);
                for (uint32_t i = 0; i < 4 && i <= pos; ++i) std::printf(" %08x", fetch(i));
                std::printf("\n");
                return cp_fail("bad packet type"), false;
            }
            pos += 1 + n;
        }
        return true;
    }

    void cp_run() {
        if (gpu[reg::kCpSqeCntl] != 1 || cp_bad) return;
        const uint64_t base = reg64(reg::kCpRbBase);
        const uint32_t size = 2u << (gpu[reg::kCpRbCntl] & 0x3f); // 8 byte units to dwords
        const uint32_t wptr = gpu[reg::kCpRbWptr];
        auto fetch = [&](uint32_t i) {
            uint32_t v = 0;
            (void)gpu_ld(base + 4ull * ((cp_rptr + i) % size), v, true);
            return v;
        };
        // Packets in order from rptr; a stalled packet is retried on the next doorbell
        const uint32_t todo = (wptr + size - cp_rptr) % size;
        uint32_t pos = 0;
        cp_stalled = false;
        while (pos < todo && !cp_stalled && !cp_bad && !smmu_fault_pending) {
            const uint32_t start = pos;
            const uint32_t h = fetch(pos);
            const uint32_t n = (h >> 28) == 4 ? (h & 0x7f) : (h & 0x3fff);
            uint32_t one = 0;
            auto f1 = [&](uint32_t i) { return fetch(start + i); };
            if (!cp_exec(f1, 1 + n, true, one)) break;
            pos = start + 1 + n;
        }
        cp_rptr = (cp_rptr + pos) % size;
        gpu[reg::kCpRbRptr] = cp_rptr;
        (void)gpu_st(reg64(reg::kCpRbRptrAddr), cp_rptr, true);
        if (smmu_fault_pending) gpu[reg::kRbbmInt0Status] |= reg::kIntUcheOobAccess;
    }

    size_t count(uint32_t id) const {
        size_t n = 0;
        for (const Msg& m : msgs) n += m.id == id;
        return n;
    }
    const Msg* last(uint32_t id) const {
        for (size_t i = msgs.size(); i; --i)
            if (msgs[i - 1].id == id) return &msgs[i - 1];
        return nullptr;
    }
};

static Model* g_model = nullptr;

namespace fb::adreno {
uint32_t mmio_rd(volatile uint32_t* r) { return g_model->rd(r); }
void mmio_wr(volatile uint32_t* r, uint32_t v) { g_model->wr(r, v); }
} // namespace fb::adreno

// ---- cmd-db and OPP fixtures (RPMh corner values as in include/dt-bindings/power/qcom-rpmpd.h) ----

static const uint16_t kGfxLvl[] = {0, 16, 48, 56, 64, 80, 128, 144, 192, 256, 320, 336, 384, 416, 0, 0};
static const uint16_t kMxLvl[] = {0, 16, 48, 64, 128, 192, 256, 320, 384, 416};
static const uint16_t kCxLvl[] = {0, 16, 48, 64, 80, 128, 192, 256, 384};
static const uint16_t kGmxcLvl[] = {0, 48, 128, 256, 416};

static void fill_cmd_db(Platform& p, bool gmxc) {
    p.gfx_lvl = {kGfxLvl, 16};
    p.mx_lvl = {kMxLvl, 10};
    p.cx_lvl = {kCxLvl, 9};
    p.gmxc_lvl = gmxc ? ArcLevels{kGmxcLvl, 5} : ArcLevels{};
    p.sh0 = {0x50000, 2000000, 1, 0, true};
    p.mc0 = {0x50010, 1000000, 2, 1, true};
    p.acv = {0x50020, 1, 1, 1, true};
    p.cn0 = {0x50030, 1, 1, 2, true};
}

// ---- tests ----

static void test_chip() {
    uint32_t id = 0;
    CHECK(parse_compatible("qcom,adreno-730.1", 18, id));
    CHECK_EQ(id, 0x07030001u);
    CHECK(parse_compatible("qcom,adreno-43050c01\0", 22, id));
    CHECK_EQ(id, 0x43050c01u);
    CHECK(!parse_compatible("qcom,adreno-gmu-x1-85.1", 23, id));
    CHECK(!parse_compatible("qcom,adreno-4305", 16, id));
    const ChipInfo* a730 = find_chip(0x07030001);
    const ChipInfo* a740 = find_chip(0x43050a01);
    const ChipInfo* x185 = find_chip(0x43050c01);
    const ChipInfo* a750 = find_chip(0x43051401);
    CHECK(a730 && a740 && x185 && a750);
    if (!a730 || !a740 || !x185 || !a750) return;
    CHECK(!find_chip(0x06060001));
    CHECK_EQ(gmu_chip_id(*a730), 0x07030100u);
    CHECK_EQ(gmu_chip_id(*x185), 0x07050001u);
    CHECK(!a740_family(*a730) && a740_family(*a740) && a740_family(*x185) && a740_family(*a750));
    CHECK(!a750_family(*x185) && a750_family(*a750));
    CHECK(std::strcmp(x185->sqe_fw, "qcom/gen70500_sqe.fw") == 0);
}

static void test_pm4() {
    using namespace pm4;
    // Raw dwords of an a6xx command stream dump (Mesa src/freedreno/.gitlab-ci/reference)
    CHECK_EQ(type7(0x46, 1), 0x70460001u);
    CHECK_EQ(type7(0x26, 0), 0x70268000u);
    CHECK_EQ(type7(0x46, 4), 0x70460004u);
    CHECK_EQ(type7(0x2c, 1), 0x702c0001u);
    CHECK_EQ(type4(0xbb08, 1), 0x40bb0801u);
    CHECK_EQ(type4(0xae04, 1), 0x48ae0401u);
    CHECK_EQ(type4(0xbe00, 1), 0x48be0001u);
    CHECK_EQ(type4(0x8e07, 1), 0x408e0701u);
    CHECK_EQ(type7(kNop, 0), 0x70108000u);
    uint32_t bad = 0;
    for (uint32_t op = 0; op < 128; ++op)
        for (uint32_t n : {0u, 1u, 2u, 7u, 0x80u, 0x3fffu}) {
            const Header h = decode(type7(op, n));
            bad += h.type != 7 || h.op != op || h.count != n || !h.parity_ok;
        }
    for (uint32_t r : {0u, 1u, 0x800u, 0x1f994u, 0x3ffffu})
        for (uint32_t n : {1u, 2u, 0x7fu}) {
            const Header h = decode(type4(r, n));
            bad += h.type != 4 || h.reg != r || h.count != n || !h.parity_ok;
        }
    CHECK_EQ(bad, 0u);
    CHECK(!decode(type7(0x46, 1) ^ (1u << 15)).parity_ok);
    CHECK(!decode(type4(0x800, 1) ^ (1u << 27)).parity_ok);
    CHECK(!decode(type7(0x46, 1) | (1u << 24)).parity_ok);
}

static void test_rpmh() {
    using namespace rpmh;
    CHECK_EQ(bcm_cmd(true, true, 0, 1), 0x60000001u);
    CHECK_EQ(bcm_cmd(true, false, 0, 0), 0x40000000u);
    const ArcLevels gfx{kGfxLvl, 16}, mx{kMxLvl, 10};
    CHECK_EQ(arc_index(gfx, 0, false), 0);
    CHECK_EQ(arc_index(gfx, 130, false), 7);
    CHECK_EQ(arc_index(gfx, 500, false), -1);
    CHECK_EQ(arc_index(gfx, 500, true), 13); // trailing zero padding is not a corner
    const uint32_t levels[] = {0, 56, 128, 336, 416};
    uint32_t v[5];
    CHECK(arc_votes(gfx, mx, levels, 5, v));
    CHECK_EQ(v[0], 0u);
    CHECK_EQ(v[1], (56u << 16) | (3u << 8) | 3u);   // mx: 64 is the first >= 56
    CHECK_EQ(v[2], (128u << 16) | (4u << 8) | 6u);
    CHECK_EQ(v[3], (336u << 16) | (8u << 8) | 11u); // mx: 384 is the first >= 336
    CHECK_EQ(v[4], (416u << 16) | (9u << 8) | 13u);
    const uint32_t too_high[] = {500};
    CHECK(!arc_votes(gfx, mx, too_high, 1, v));

    Platform p;
    fill_cmd_db(p, false);
    const Opp gpu[] = {{220000000, 56, 2136718, 0}, {400000000, 128, 6074218, 0}, {600000000, 256, 6074218, 0},
                       {680000000, 384, 16500000, 0}};
    const Opp gmu[] = {{200000000, 48, 0, 0}, {500000000, 128, 0, 0}};
    p.gpu_opp = gpu, p.gpu_opp_count = 4, p.gmu_opp = gmu, p.gmu_opp_count = 2;
    const ChipInfo& a740 = *find_chip(0x43050a01);
    Votes vt;
    CHECK(build(a740, p, vt));
    CHECK_EQ(vt.gx_count, 5u);
    CHECK_EQ(vt.gx[0].vote, 0u);
    CHECK_EQ(vt.gx[4].freq_khz, 680000u);
    CHECK_EQ(vt.gx[4].vote, (384u << 16) | (8u << 8) | 12u);
    CHECK_EQ(vt.cx_count, 3u);
    CHECK_EQ(vt.cx[1].vote, (48u << 16) | (2u << 8) | 2u);
    CHECK_EQ(vt.cx[2].freq_khz, 500000u);
    // Bandwidth: off and three distinct peaks
    CHECK_EQ(vt.bw.levels, 4u);
    CHECK_EQ(vt.bw_kbps[1], 2136718u);
    CHECK_EQ(vt.bw_kbps[3], 16500000u);
    CHECK_EQ(vt.bw.ddr_cmds, 3u);
    CHECK_EQ(vt.bw.ddr_addr[1], 0x50010u);
    // SH0 vcd 0, MC0 and ACV vcd 1: SH0 and ACV commit
    CHECK_EQ(vt.bw.ddr_wait, 0x5u);
    CHECK_EQ(vt.bw.ddr_data[0][0], 0x40000000u);
    CHECK_EQ(vt.bw.ddr_data[0][1], 0x00000000u);
    // SH0: 2136718 * 1 / 16 * 1000 / 2000000 = 66; MC0: 2136718 * 2 / 4 * 1000 / 1000000 = 1068
    CHECK_EQ(vt.bw.ddr_data[1][0], bcm_cmd(true, true, 66, 66));
    CHECK_EQ(vt.bw.ddr_data[1][1], bcm_cmd(false, true, 1068, 1068));
    CHECK_EQ(vt.bw.ddr_data[1][2], bcm_cmd(true, true, 0, 0));
    CHECK_EQ(vt.bw.ddr_data[3][2], bcm_cmd(true, true, 0, 1u << 3)); // ACV perf mode at 16.5 GB/s
    CHECK_EQ(vt.bw.ddr_data[3][1], bcm_cmd(false, true, 8250, 8250)); // 16500000 * 2 / 4 * 1000 / 1000000
    CHECK_EQ(vt.bw.cnoc_data[1][0], 0x60000001u);
    CHECK_EQ(bw_index_for(vt, p, 0), 0u);
    CHECK_EQ(bw_index_for(vt, p, 2), 2u);
    CHECK_EQ(bw_index_for(vt, p, 3), 2u);
    CHECK_EQ(bw_index_for(vt, p, 4), 3u);

    // gmxc present: secondary rail of the GX votes
    fill_cmd_db(p, true);
    CHECK(build(a740, p, vt));
    CHECK_EQ(vt.gx[2].vote, (128u << 16) | (2u << 8) | 6u);
    // More OPPs than the GMU takes: the fastest 15 stay
    std::vector<Opp> many;
    for (uint32_t i = 0; i < 20; ++i) many.push_back({300000000ull + i * 50000000ull, 128, 0, 0});
    p.gpu_opp = many.data(), p.gpu_opp_count = 20;
    CHECK(build(a740, p, vt));
    CHECK_EQ(vt.gx_count, 16u);
    CHECK_EQ(vt.gx[1].freq_khz, 550000u);
    CHECK_EQ(vt.bw.levels, 1u);
    // OPPs without bandwidth (SM8450): levels from the HAL list
    const uint32_t extra[] = {6074218, 2136718, 6074218};
    p.bw_kbps = extra, p.bw_kbps_count = 3;
    CHECK(build(a740, p, vt));
    CHECK_EQ(vt.bw.levels, 3u);
    CHECK_EQ(vt.bw_kbps[2], 6074218u);
    p.cn0.present = false;
    CHECK(!build(a740, p, vt));
}

static void test_mmu() {
    Model m;
    g_model = &m;
    {
        mmu::PageTable pt;
        CHECK(pt.init(m.p));
        CHECK_EQ(pt.table_pages(), 1u);
        DmaBuf big{};
        CHECK(m.phys.alloc(4u << 20, big));
        // 4 MiB at a 2 MiB aligned VA in the upper half: two blocks
        const uint64_t va = mmu::kUpperHalf | 0x100000000ull;
        CHECK(pt.map(va, big.pa, 4u << 20, mmu::kRead | mmu::kWrite | mmu::kPriv));
        CHECK_EQ(pt.table_pages(), 3u);
        uint64_t d = 0;
        CHECK_EQ(pt.translate(va + 0x234567, &d), big.pa + 0x234567);
        CHECK_EQ(d & 3, 1u);
        CHECK_EQ(walk(m.phys, pt.root_pa(), 48, (va & mmu::kVaMask) + 0x3ffffc), big.pa + 0x3ffffc);
        CHECK(!(d & mmu::kDescApUnpriv));
        CHECK(d & mmu::kDescNg);
        // Overlap fails and leaves the old mapping alone
        CHECK(!pt.map(va + 0x200000, big.pa, 4096, mmu::kRead));
        CHECK_EQ(pt.translate(va + 0x200000), big.pa + 0x200000);
        // Unmapping one page splits the block, the rest stays mapped
        pt.unmap(va + 0x1000, 4096);
        CHECK_EQ(pt.translate(va + 0x1000), ~0ull);
        CHECK_EQ(pt.translate(va + 0x2000), big.pa + 0x2000);
        CHECK_EQ(walk(m.phys, pt.root_pa(), 48, (va & mmu::kVaMask) + 0x1ff000), big.pa + 0x1ff000);
        CHECK_EQ(walk(m.phys, pt.root_pa(), 48, (va & mmu::kVaMask) + 0x1000), ~0ull);
        // Unaligned pages, read-only, then a failed map that rolls back the pages it made
        DmaBuf small{};
        CHECK(m.phys.alloc(3 * 4096, small));
        CHECK(pt.map(0x1000000, small.pa, 3 * 4096, mmu::kRead | mmu::kNoExec));
        CHECK(pt.translate(0x1002000, &d) == small.pa + 0x2000);
        CHECK((d & mmu::kDescApReadOnly) && (d & mmu::kDescXn) && (d & mmu::kDescApUnpriv));
        CHECK(!pt.map(0xffe000, small.pa, 3 * 4096, mmu::kRead));
        CHECK_EQ(pt.translate(0xffe000), ~0ull);
        CHECK_EQ(pt.translate(0x1000000), small.pa);
        CHECK(!pt.map(0x1000, small.pa + 1, 4096, mmu::kRead));
        CHECK(!pt.map(1ull << 48, small.pa, 4096, mmu::kRead) || pt.translate(1ull << 48) == small.pa);
        pt.unmap(va, 4u << 20);
        CHECK_EQ(pt.translate(va + 0x300000), ~0ull);
        m.phys.free(big);
        m.phys.free(small);
        // 39 bit tables start at level 1
        mmu::PageTable pt39;
        CHECK(pt39.init(m.p, 39));
        CHECK(!pt39.map(1ull << 39, 0x100000000ull, 4096, mmu::kRead));
        CHECK(pt39.map(0x60000000, 0x100000000ull, 4096, mmu::kRead));
        CHECK_EQ(walk(m.phys, pt39.root_pa(), 39, 0x60000abc), 0x100000abcull);
    }
    CHECK_EQ(m.phys.live, 0u);
    CHECK_EQ(mmu::kMair, 0xf404ff44ull);
}

static void test_hfi_queues() {
    std::vector<uint8_t> mem(hfi::kBufferBytes + 64);
    hfi::Queues q(mem.data(), 0x60020000);
    q.init();
    CHECK_EQ(q.qhdr(hfi::kResponse, hfi::kQIova), 0x60022000u);
    CHECK_EQ(q.qhdr(hfi::kDebug, hfi::kQType), (10u << 8) | 2u);
    uint32_t msg[7] = {hfi::header(4, 7, 1)};
    for (uint32_t i = 1; i < 7; ++i) msg[i] = i;
    uint32_t sent = 0;
    while (q.write(hfi::kCommand, msg, 7)) ++sent;
    // 1024 dwords, one free slot: 127 padded messages of 8
    CHECK_EQ(sent, 127u);
    CHECK_EQ(q.qhdr(hfi::kCommand, hfi::kQDropped), 1u);
    CHECK_EQ(q.data(hfi::kCommand, 7), hfi::kPadCookie);
    // Move the read side and wrap the writer
    q.set_qhdr(hfi::kCommand, hfi::kQReadIndex, 1016);
    CHECK(q.write(hfi::kCommand, msg, 7));
    CHECK_EQ(q.qhdr(hfi::kCommand, hfi::kQWriteIndex), 0u);
    // Reader: response of 5 dwords across the end of the ring
    q.set_qhdr(hfi::kResponse, hfi::kQReadIndex, 1020);
    q.set_qhdr(hfi::kResponse, hfi::kQWriteIndex, 1020);
    const uint32_t r[5] = {hfi::header(126, 5, 0, hfi::kTypeAck), 9, 0, 0xaa, 0xbb};
    CHECK(q.write(hfi::kResponse, r, 5));
    uint32_t out[hfi::kResponseDwords]{};
    CHECK_EQ(q.read(hfi::kResponse, out, 4), 5u); // too small: nothing popped
    CHECK_EQ(q.read(hfi::kResponse, out, hfi::kResponseDwords), 5u);
    CHECK_EQ(out[4], 0xbbu);
    CHECK_EQ(q.qhdr(hfi::kResponse, hfi::kQReadIndex), 4u);
    CHECK(q.empty(hfi::kResponse));
    CHECK_EQ(q.read(hfi::kResponse, out, hfi::kResponseDwords), 0u);
    CHECK_EQ(hfi::kPerfTableDwords, 59u);
    CHECK_EQ(hfi::kBwTableDwords, 160u);
}

// Synthetic GMU image: ITCM, DTCM with the firmware version word, icache, dummy and one block outside every region
static std::vector<uint8_t> gmu_image(uint32_t version) {
    std::vector<uint8_t> img;
    auto blk = [&](uint32_t addr, std::vector<uint32_t> data) {
        const uint32_t hdr[4] = {addr, static_cast<uint32_t>(data.size() * 4), 0, 0};
        img.insert(img.end(), reinterpret_cast<const uint8_t*>(hdr), reinterpret_cast<const uint8_t*>(hdr) + 16);
        img.insert(img.end(), reinterpret_cast<const uint8_t*>(data.data()),
                   reinterpret_cast<const uint8_t*>(data.data()) + data.size() * 4);
    };
    blk(0x0, {0x20004000, 0x101, 0x1f1, 0x1f3});
    blk(0x10004000 + 0x3fe0, {version});
    blk(0x4000, {0xdead0001, 0xdead0002});
    blk(0x60000100, {0x11111111});
    blk(0x50000000, {0x22222222});
    blk(0x8000, {}); // empty block
    return img;
}

struct Rig {
    Model m;
    std::vector<Opp> gpu_opp{{220000000, 56, 2136718, 0}, {500000000, 128, 6074218, 1},
                             {680000000, 384, 16500000, 2}};
    std::vector<Opp> gmu_opp{{200000000, 48, 0, 0}, {500000000, 128, 0, 0}};
    std::vector<uint8_t> fw;
    explicit Rig(uint32_t version = 0x30000000u) : fw(gmu_image(version)) {
        g_model = &m;
        fill_cmd_db(m.p, false);
        m.p.gpu_opp = gpu_opp.data(), m.p.gpu_opp_count = static_cast<uint32_t>(gpu_opp.size());
        m.p.gmu_opp = gmu_opp.data(), m.p.gmu_opp_count = static_cast<uint32_t>(gmu_opp.size());
    }
};

static void test_gmu_boot(uint32_t chip_id) {
    Rig rig;
    Model& m = rig.m;
    const ChipInfo& chip = *find_chip(chip_id);
    if (a750_family(chip)) m.secure_scm = false; // fuse register path
    {
        Io io(m.p);
        Gmu gmu(chip, io);
        CHECK(gmu.init(rig.fw.data(), rig.fw.size()));
        CHECK(m.gmu_attached);
        CHECK_EQ(m.gmu_tables.va_bits, 39u);
        CHECK(m.gmu_va(kGmuHfiIova) && m.gmu_va(kGmuIcacheIova + kGmuIcacheBytes - 4) && m.gmu_va(kGmuLogIova));
        CHECK(!m.gmu_va(kGmuIcacheIova - 4));
        uint64_t d = 0;
        walk(m.phys, m.gmu_tables.ttbr0, 39, kGmuIcacheIova, &d);
        CHECK(!(d & mmu::kDescApUnpriv));
        walk(m.phys, m.gmu_tables.ttbr0, 39, kGmuHfiIova, &d);
        CHECK(d & mmu::kDescApUnpriv);

        CHECK(gmu.resume());
        CHECK(gmu.status().phase == GmuPhase::kReady);
        CHECK(m.boot_regs_ok);
        CHECK_EQ(m.fw_init_value, 0x100u);
        CHECK_EQ(m.hub_hz, a740_family(chip) ? 200000000u : 150000000u);
        CHECK_EQ(m.itcm_writes, 4u);
        CHECK_EQ(m.gmu[reg::kGmuCm3ItcmStart + 2 - m.gmu_base], 0x1f1u);
        CHECK_EQ(gmu.status().fw_unmatched, 1u);
        CHECK_EQ(gmu.status().fw_version, 0x30000000u);
        CHECK(m.phys.cpu(walk(m.phys, m.gmu_tables.ttbr0, 39, 0x4004)) &&
              *reinterpret_cast<uint32_t*>(m.gmu_va(0x4004)) == 0xdead0002u);
        CHECK(*reinterpret_cast<uint32_t*>(m.gmu_va(0x60000100)) == 0x11111111u);
        CHECK_EQ(m.gmu[reg::kGmuGeneral10 - m.gmu_base], gmu_chip_id(chip));
        CHECK_EQ(m.gmu[reg::kGmuGeneral8 - m.gmu_base], kGmuLogIova | 3u);
        CHECK_EQ(m.gmu[reg::kGmuAhbFenceRange0 - m.gmu_base], 0x80c808a0u);
        CHECK_EQ(m.gpu[reg::kGbifQsbSide0 + 3], 0x71620u);
        CHECK_EQ(m.cx[reg::kCxMiscTcmRetCntl], 1u);
        // RSC sequencer at the family's offset, PDC enabled
        const uint32_t seq = a740_family(chip) ? reg::kRscSeqMem0Drv0A740 : reg::kRscSeqMem0Drv0A730;
        CHECK_EQ(m.rscc[seq], 0xeaaae5a0u);
        CHECK_EQ(m.rscc[seq + 4], 0x0020edadu);
        CHECK_EQ(m.rscc[reg::kRscHiddenTcsCmd0Data + 4], a740_family(chip) ? 0x80000021u : 0x80000000u);
        CHECK_EQ(m.pdc[reg::kPdcGpuEnablePdc], 0x80000001u);
        CHECK_EQ(m.cx[reg::kCxMiscSwFuseValue], a750_family(chip) ? 0x7u : 0u);

        // HFI session: tables, features, start, then the highest perf level
        CHECK(m.seq_ok && m.pad_ok);
        std::vector<uint32_t> ids;
        for (const Model::Msg& x : m.msgs) ids.push_back(x.id);
        std::vector<uint32_t> want = {hfi::kH2fPerfTable, hfi::kH2fBwTable, hfi::kH2fFeatureCtrl, hfi::kH2fAcd};
        if (chip.ifpc) want.push_back(hfi::kH2fFeatureCtrl);
        for (uint32_t id : {hfi::kH2fCoreFwStart, hfi::kH2fStart, hfi::kH2fGxBwPerfVote}) want.push_back(id);
        CHECK(ids == want);
        const Model::Msg* perf = m.last(hfi::kH2fPerfTable);
        CHECK(perf && perf->body.size() == 59);
        if (perf && perf->body.size() == 59) {
            CHECK_EQ(perf->body[1], 4u);
            CHECK_EQ(perf->body[2], 3u);
            CHECK_EQ(perf->body[3 + 3 * 3 + 0], (384u << 16) | (8u << 8) | 12u);
            CHECK_EQ(perf->body[3 + 3 * 3 + 1], 0xffffffffu);
            CHECK_EQ(perf->body[3 + 3 * 3 + 2], 680000u);
            CHECK_EQ(perf->body[3 + 48 + 2 * 2 + 1], 500000u);
        }
        const Model::Msg* bw = m.last(hfi::kH2fBwTable);
        CHECK(bw && bw->body.size() == 160 && bw->body[1] == 4 && bw->body[3] == 3);
        const Model::Msg* acd = m.last(hfi::kH2fAcd);
        CHECK(acd && acd->body.size() == 37);
        if (acd && acd->body.size() == 37) {
            CHECK_EQ(acd->body[2], 0xcu); // levels 2 and 3 have an ACD level
            CHECK_EQ(acd->body[4], 2u);
            CHECK_EQ(acd->body[6], 2u);
        }
        CHECK(gmu.status().acd);
        if (chip.ifpc) {
            const Model::Msg& f = m.msgs[4];
            CHECK(f.body[1] == hfi::kFeatureIfpc && f.body[2] == 1 && f.body[3] == 0x1680);
        }
        const Model::Msg* vote = m.last(hfi::kH2fGxBwPerfVote);
        CHECK(vote && vote->body[1] == 1 && vote->body[2] == 3);
        if (vote) {
            // a750 family: AB vote of 25% next to the IB index
            const uint32_t want_bw = a750_family(chip) ? (3u | 1u << 8 | (0xfffeu / 4u) << 16) : 3u;
            CHECK_EQ(vote->body[3], want_bw);
        }

        // OOB handshake
        CHECK(gmu.set_oob(GmuOob::kGpuSet));
        CHECK_EQ(m.intr_info & (1u << 31), 0u);
        gmu.clear_oob(GmuOob::kGpuSet);
        CHECK(gmu.set_oob(GmuOob::kPerfcounterSet));

        // Error messages and stale acks before the answer are skipped; an error code fails the command
        m.inject_error = 2, m.inject_stale = 1;
        CHECK(gmu.set_perf(1));
        CHECK_EQ(gmu.status().perf_index, 1u);
        CHECK_EQ(gmu.status().last_error_code, 0x1234u);
        m.nack_id = hfi::kH2fGxBwPerfVote;
        CHECK(!gmu.set_perf(2));
        CHECK_EQ(gmu.status().last_error_code, 22u);
        m.nack_id = 0xffff;
        CHECK(!gmu.set_perf(9));

        // Slumber, then warm boot without a firmware reload
        gmu.suspend(false);
        CHECK(gmu.status().phase == GmuPhase::kOff);
        CHECK(m.last(hfi::kH2fPrepareSlumber));
        CHECK_EQ(m.gx_collapses, 0u);
        CHECK_EQ(m.power_offs, 1u);
        CHECK(!m.fw_running);
        m.msgs.clear();
        const uint32_t itcm = m.itcm_writes;
        CHECK(gmu.resume());
        CHECK_EQ(m.itcm_writes, itcm);
        CHECK_EQ(gmu.status().warm_boots, 1u);
        CHECK(m.seq_ok);
        CHECK_EQ(m.count(hfi::kH2fPerfTable), 1u);

        // Forced off after a fault: GX collapsed by the host, GPU reset pulsed
        gmu.suspend(true);
        CHECK_EQ(m.gx_collapses, 1u);
        CHECK_EQ(m.gpu[reg::kRbbmSwResetCmd], 0u);
        CHECK_EQ(m.power_offs, 2u);
    }
    CHECK(!m.gmu_attached);
    CHECK_EQ(m.phys.live, 0u);
}

static void test_gmu_failures() {
    {
        Rig rig;
        Io io(rig.m.p);
        Gmu gmu(*find_chip(0x43050a01), io);
        CHECK(!gmu.init(nullptr, 0));
        CHECK(gmu.status().phase == GmuPhase::kNoFirmware);
        std::vector<uint8_t> bad = rig.fw;
        bad.resize(bad.size() - 2);
        CHECK(!gmu.init(bad.data(), bad.size()));
        CHECK(gmu.status().phase == GmuPhase::kBadFirmware);
    }
    {
        Rig rig;
        rig.m.fw_dead = true;
        Io io(rig.m.p);
        Gmu gmu(*find_chip(0x43050a01), io);
        CHECK(gmu.init(rig.fw.data(), rig.fw.size()));
        CHECK(!gmu.resume());
        CHECK(gmu.status().phase == GmuPhase::kFwTimeout);
        gmu.suspend(true);
    }
    {
        // Firmware from before 2.1.4 reports 0xbabeface
        Rig rig(0x20010004u);
        Io io(rig.m.p);
        Gmu gmu(*find_chip(0x07030001), io);
        CHECK(gmu.init(rig.fw.data(), rig.fw.size()));
        CHECK(gmu.resume());
        CHECK_EQ(rig.m.fw_init_value, 0xbabefaceu);
    }
    {
        Rig rig;
        rig.m.hfi_dead = true;
        Io io(rig.m.p);
        Gmu gmu(*find_chip(0x43050c01), io);
        CHECK(gmu.init(rig.fw.data(), rig.fw.size()));
        CHECK(!gmu.resume());
        CHECK(gmu.status().phase == GmuPhase::kHfiFailed);
        CHECK(gmu.status().hfi_errors >= 1);
    }
    {
        // No QMP: ACD stays off, the rest boots
        Rig rig;
        rig.m.qmp_ok = false;
        Io io(rig.m.p);
        Gmu gmu(*find_chip(0x43050a01), io);
        CHECK(gmu.init(rig.fw.data(), rig.fw.size()));
        CHECK(gmu.resume());
        CHECK(!gmu.status().acd);
        CHECK_EQ(rig.m.count(hfi::kH2fAcd), 0u);
    }
    {
        // a750 with SCM: the fuse register stays untouched
        Rig rig;
        rig.m.secure_scm = true;
        Io io(rig.m.p);
        Gmu gmu(*find_chip(0x43051401), io);
        CHECK(gmu.init(rig.fw.data(), rig.fw.size()));
        CHECK(gmu.resume());
        CHECK_EQ(rig.m.cx[reg::kCxMiscSwFuseValue], 0u);
    }
    {
        // cmd-db without the primary rail level of an OPP
        Rig rig;
        rig.gpu_opp.push_back({900000000, 500, 0, 0});
        rig.m.p.gpu_opp = rig.gpu_opp.data(), rig.m.p.gpu_opp_count = 4;
        Io io(rig.m.p);
        Gmu gmu(*find_chip(0x43050a01), io);
        CHECK(!gmu.init(rig.fw.data(), rig.fw.size()));
        CHECK(gmu.status().phase == GmuPhase::kPowerFailed);
    }
}

// ---- GPU core against the CP model ----

struct GpuRig : Rig {
    std::vector<uint32_t> sqe{0x01020304u, 0x5ce00001u, 0x5ce00002u, 0x5ce00003u};
    int zap = 0;
    uint32_t fw_loads = 0, fw_frees = 0;
    GpuRig() {
        m.p.ctx = this;
        static_assert(sizeof(GpuRig*) == sizeof(void*));
        rewire();
        m.p.ubwc = {0x40000000u, 16, true, true};
        m.p.dma_coherent = true;
    }
    // The model callbacks take the Model, the firmware and zap ones the rig
    void rewire() {
        Platform& p = m.p;
        Model* mm = &m;
        static GpuRig* self;
        self = this;
        p.ctx = mm;
        p.fw_load = [](void*, const char* name, uint8_t** data, size_t* bytes) {
            const bool is_sqe = std::strstr(name, "sqe") != nullptr;
            const size_t n = is_sqe ? self->sqe.size() * 4 : self->fw.size();
            uint8_t* b = static_cast<uint8_t*>(std::malloc(n));
            std::memcpy(b, is_sqe ? static_cast<const void*>(self->sqe.data()) : self->fw.data(), n);
            *data = b, *bytes = n, ++self->fw_loads;
            return true;
        };
        p.fw_free = [](void*, uint8_t* d) { std::free(d), ++self->fw_frees; };
        p.zap_load = [](void*) { return self->zap; };
    }
};

static uint32_t pwrup_find(const Gpu& g, uint32_t r, uint32_t* value) {
    const uint32_t* w = reinterpret_cast<const uint32_t*>(g.pwrup().mem.cpu);
    const uint32_t plain = (w[3] >> 8) & 0xff;
    for (uint32_t i = 0; i < plain; ++i)
        if (w[4 + 2 * i] == r) return *value = w[5 + 2 * i], 1;
    return 0;
}

static void test_gpu(uint32_t chip_id, int zap) {
    GpuRig rig;
    rig.zap = zap;
    Model& m = rig.m;
    const ChipInfo& chip = *find_chip(chip_id);
    m.gpu[reg::kRbbmSecvidTrustCntl] = 0xffffffffu;
    {
        Gpu g(chip, m.p);
        CHECK(g.init());
        CHECK(m.gpu_attached && m.gpu_tables.ttbr1 == g.global().root_pa() && m.gpu_tables.va_bits == 48);
        CHECK(g.ring().iova >= kGlobalVaBase && (g.ring().iova & mmu::kUpperHalf));
        CHECK(g.start());
        CHECK(g.status().phase == GpuPhase::kReady);
        CHECK_EQ(m.cp_bad, false);
        if (!m.cp_error.empty()) std::printf("CP error: %s\n", m.cp_error.c_str());
        CHECK_EQ(rig.fw_loads, 2u);

        // Init state
        CHECK_EQ(m.gpu[reg::kCpProtect0], reg::protect_entry(0, 0x4ff, false));
        CHECK_EQ(m.gpu[reg::kCpProtect0 + 2], 0x8000050eu);
        CHECK_EQ(m.gpu[reg::kCpProtect0 + 45], 0u);
        CHECK_EQ(m.gpu[reg::kCpProtect0 + 47], 0x8001f8c0u);
        CHECK_EQ(m.gpu[reg::kCpProtectCntl], 0xbu);
        CHECK_EQ(m.gpu[reg::kRbNcModeCntl], 0x816u);
        CHECK_EQ(m.gpu[reg::kTpl1NcModeCntl], 0x6u);
        CHECK_EQ(m.gpu[reg::kSpNcModeCntl], 0x26u);
        CHECK_EQ(m.gpu[reg::kGrasNcModeCntl], 0x60u);
        CHECK_EQ(m.gpu[reg::kUcheModeCntl], 0x600000u);
        CHECK_EQ(m.gpu[reg::kRbbmNcModeCntl], 1u);
        CHECK_EQ(m.gpu[reg::kCpApertureCntlHost], 0u);
        CHECK_EQ(m.gpu[reg::kCpRbCntl], 12u | 2u << 8);
        CHECK_EQ(m.reg64(reg::kUcheTrapBase), 0x1fffffffff000ull);
        CHECK_EQ(m.reg64(reg::kUcheGmemRangeMin), a740_family(chip) ? 16u << 20 : 0u);
        CHECK_EQ(m.reg64(reg::kUcheGmemRangeMax), a740_family(chip) ? (16u << 20) + (3u << 20) - 1 : 0u);
        CHECK_EQ(m.gpu[reg::kCpAprivCntl], 0x6fu);
        CHECK_EQ(m.gpu[reg::kCpBvAprivCntl], 0xfu);
        CHECK_EQ(m.gpu[reg::kRbbmInt0Mask], 0x33d283c2u);
        CHECK_EQ(m.gpu[reg::kTpl1DbgEcoCntl1], a750_family(chip) ? 0xc0700u : 0u);
        CHECK_EQ(m.gpu[reg::kRbCmpDbgEcoCntl], a750_family(chip) ? 1u << 19 : 1u << 11);
        CHECK(m.me_init.size() == 7);
        if (m.me_init.size() == 7) {
            CHECK_EQ(m.me_init[0], 0x14bu);
            CHECK_EQ(m.me_init[4] | static_cast<uint64_t>(m.me_init[5]) << 32, g.pwrup().iova);
            CHECK_EQ(m.me_init[6], 0x80000000u);
        }
        CHECK(m.ops.size() >= 2 && m.ops[0] == pm4::kThreadControl && m.ops[1] == pm4::kMeInit);
        uint32_t v = 0;
        CHECK(pwrup_find(g, reg::kUcheTrapBase + 1, &v) && v == 0x1ffffu);
        CHECK(pwrup_find(g, reg::kCpProtect0 + 47, &v) && v == 0x8001f8c0u);
        CHECK(!pwrup_find(g, reg::kCpRbBase, &v));
        const uint32_t* pw = reinterpret_cast<const uint32_t*>(g.pwrup().mem.cpu);
        CHECK_EQ(pw[3] >> 16, 2u); // GRAS_NC_MODE_CNTL on BR and BV
        CHECK_EQ(g.status().restore_regs, ((pw[3] >> 8) & 0xff) + 2);
        CHECK_EQ(m.secure_off, zap > 0 ? 1u : 0u);
        CHECK_EQ(m.gpu[reg::kRbbmSecvidTrustCntl], zap > 0 ? 0xffffffffu : 0u);

        // A user context with an IB in its own address space
        Context ctx;
        CHECK(g.create_context(ctx));
        CHECK(ctx.asid != 0);
        DmaBuf ib{};
        CHECK(m.phys.alloc(4096, ib));
        CHECK(ctx.pt.map(kUserVaBase, ib.pa, 4096, mmu::kRead | mmu::kWrite));
        uint32_t* ibw = reinterpret_cast<uint32_t*>(ib.cpu);
        ibw[0] = pm4::type4(0x8e01, 1), ibw[1] = 0x1234;
        ibw[2] = pm4::type7(pm4::kNop, 1), ibw[3] = 7;
        Ib one{kUserVaBase, 4};
        uint32_t seq = 0;
        CHECK(g.submit(ctx, &one, 1, seq));
        CHECK_EQ(seq, 1u);
        CHECK_EQ(m.cur_ttbr0, ctx.pt.root_pa());
        CHECK_EQ(m.cur_asid, ctx.asid);
        CHECK_EQ(m.gpu[0x8e01], 0x1234u);
        CHECK(m.protected_reg(0x8e00) && m.protected_reg(0x20000) && !m.protected_reg(reg::kUcheUnknown0e10) &&
              !m.protected_reg(reg::kSpUnknown0ce2 + 5));
        CHECK_EQ(m.ibs_run, 1u);
        CHECK(g.irq());
        CHECK_EQ(g.retired(), 1u);
        CHECK_EQ(m.gpu[reg::kRbbmInt0Status], 0u);
        CHECK_EQ(m.gpu[reg::kCpScratch0 + 2], 1u);
        CHECK(g.wait(1, 10));
        // Same context: no second table switch; many submissions wrap the ring
        for (uint32_t i = 0; i < 400; ++i) CHECK(g.submit(ctx, &one, 1, seq));
        CHECK_EQ(m.pt_switches, 1u);
        CHECK_EQ(g.retired(), 401u);
        CHECK(g.wptr() < kRingDwords);
        CHECK(!m.cp_bad);
        // A second context switches tables again, the first one back
        Context ctx2;
        CHECK(g.create_context(ctx2));
        CHECK(ctx2.pt.map(kUserVaBase, ib.pa, 4096, mmu::kRead));
        CHECK(g.submit(ctx2, &one, 1, seq));
        CHECK_EQ(m.cur_asid, ctx2.asid);
        CHECK(g.submit(ctx, &one, 1, seq));
        CHECK_EQ(m.pt_switches, 3u);
        CHECK_EQ(g.retired(), seq);
        CHECK(!g.hang_check());

        // A compute dispatch built by cs::emit runs from a user IB
        {
            usr::Vec<uint32_t> cib;
            cs::Program prog;
            prog.iova = kUserVaBase + 0x800, prog.instrlen = 1, prog.full_regs = 2, prog.constlen = 4;
            cs::Dispatch dsp;
            const uint32_t k[4] = {1, 2, 3, 4};
            dsp.consts = k, dsp.const_vec4 = 1;
            dsp.local[0] = 64, dsp.groups[0] = 3, dsp.groups[1] = 2;
            CHECK(cs::emit(cib, prog, dsp));
            CHECK(cib.size() * 4 <= 0x800);
            std::memcpy(ibw, cib.begin(), cib.size() * 4);
            Ib cs_ib{kUserVaBase, static_cast<uint32_t>(cib.size())};
            CHECK(g.submit(ctx, &cs_ib, 1, seq));
            CHECK_EQ(g.retired(), seq);
            CHECK(m.execs.size() == 1);
            if (m.execs.size() == 1) {
                CHECK_EQ(m.execs[0].groups[0], 3u);
                CHECK_EQ(m.execs[0].groups[1], 2u);
                CHECK_EQ(m.execs[0].groups[2], 1u);
                CHECK_EQ(m.execs[0].base, kUserVaBase + 0x800);
                CHECK_EQ(m.execs[0].consts_vec4, 1u);
            }
            CHECK_EQ(m.gpu[reg::kSpCsNdrange0 + 1], 192u);
            CHECK(!m.cp_bad);
        }

        // A user IB may not write the driver's memory: SMMU fault, recovery, the ring works again
        ibw[0] = pm4::type7(pm4::kMemWrite, 3);
        const uint64_t ms_va = g.memstore().iova + kMsFence;
        ibw[1] = static_cast<uint32_t>(ms_va), ibw[2] = static_cast<uint32_t>(ms_va >> 32), ibw[3] = 0x7777;
        CHECK(g.submit(ctx, &one, 1, seq));
        CHECK(g.retired() != seq);
        g.irq();
        CHECK(g.status().phase == GpuPhase::kHung);
        CHECK_EQ(g.status().fault_iova, ms_va);
        CHECK_EQ(g.status().hung_seqno, seq);
        m.cp_bad = false, m.smmu_fault_pending = false;
        CHECK(g.recover());
        CHECK(g.status().phase == GpuPhase::kReady);
        CHECK_EQ(g.retired(), seq);
        CHECK_EQ(m.gx_collapses, 1u);
        ibw[0] = pm4::type7(pm4::kNop, 3);
        CHECK(g.submit(ctx, &one, 1, seq));
        CHECK_EQ(g.retired(), seq);

        // A CP that stops: found by two hang checks without progress
        ibw[0] = pm4::type7(pm4::kNop, 1), ibw[1] = 0xdeadbeefu;
        ibw[2] = ibw[3] = pm4::type7(pm4::kNop, 0);
        CHECK(g.submit(ctx, &one, 1, seq));
        CHECK(!g.hang_check());
        CHECK(g.hang_check());
        CHECK_EQ(g.status().hangs, 1u);
        ibw[1] = 0;
        CHECK(g.recover());
        CHECK_EQ(g.status().recoveries, 2u);
        CHECK(g.submit(ctx, &one, 1, seq));
        CHECK_EQ(g.retired(), seq);
        CHECK(!m.cp_bad);
        if (!m.cp_error.empty()) std::printf("CP error: %s\n", m.cp_error.c_str());

        // Invalid IB sizes are refused before anything reaches the ring
        Ib bad{kUserVaBase, 0};
        const uint32_t w = g.wptr();
        CHECK(!g.submit(ctx, &bad, 1, seq));
        CHECK_EQ(g.wptr(), w);

        g.destroy_context(ctx2);
        g.destroy_context(ctx);
        m.phys.free(ib);
    }
    CHECK(!m.gpu_attached && !m.gmu_attached);
    CHECK_EQ(rig.fw_frees, 2u);
    CHECK_EQ(m.phys.live, 0u);
}

static void test_gpu_failures() {
    {
        GpuRig rig;
        rig.sqe.resize(1);
        Gpu g(*find_chip(0x43050a01), rig.m.p);
        CHECK(!g.init());
        CHECK(g.status().phase == GpuPhase::kBadFirmware);
    }
    {
        GpuRig rig;
        rig.zap = -1;
        Gpu g(*find_chip(0x43050a01), rig.m.p);
        CHECK(g.init());
        CHECK(!g.start());
        CHECK(g.status().phase == GpuPhase::kZapFailed);
    }
    {
        // SQE base without the firmware: the CP model refuses to run
        GpuRig rig;
        rig.sqe[1] = 0;
        Gpu g(*find_chip(0x43050a01), rig.m.p);
        CHECK(g.init());
        CHECK(!g.start());
        CHECK(g.status().phase == GpuPhase::kCpFailed);
    }
    {
        GpuRig rig;
        rig.m.p.ubwc.highest_bank_bit = 12;
        Gpu g(*find_chip(0x43050a01), rig.m.p);
        CHECK(g.init());
        CHECK(!g.start());
    }
}

// ---- surface layouts ----

static void test_layout() {
    using namespace layout;
    Layout L;
    {
        // Three layer RGBA8 array with UBWC: flags of all layers first, layers 4K aligned
        Desc d;
        d.width = d.height = 64, d.layers = 3;
        CHECK(compute(d, L));
        CHECK(L.ubwc && L.layer_first);
        CHECK_EQ(L.levels[0].pitch, 256u);
        CHECK_EQ(L.levels[0].meta_pitch, 64u);
        CHECK_EQ(L.levels[0].meta_size, 4096u);
        CHECK_EQ(L.layer_stride, 16384u);
        CHECK_EQ(L.meta_layer_stride, 4096u);
        CHECK_EQ(L.surface_offset(0, 2), 12288u + 2 * 16384u);
        CHECK_EQ(L.meta_offset(0, 2), 8192u);
        CHECK_EQ(L.size, 61440u);
        CHECK_EQ(L.base_align, 4096u);
    }
    {
        // 3D with mipmaps: no UBWC; slices stop shrinking once the pitch no longer halves
        Desc d;
        d.width = 32, d.height = 24, d.depth = 8, d.levels = 3, d.is_3d = true;
        CHECK(compute(d, L));
        CHECK(!L.ubwc && !L.layer_first);
        CHECK(L.levels[0].tile == Tile::kTiled && L.levels[1].tile == Tile::kTiled);
        CHECK(L.levels[2].tile == Tile::kLinear);
        CHECK_EQ(L.levels[0].size0, 8192u);
        CHECK_EQ(L.levels[1].size0, 4096u);
        CHECK_EQ(L.min_slice, 4096u);
        CHECK_EQ(L.levels[1].offset, 65536u);
        CHECK_EQ(L.levels[2].size0, 4096u);
        CHECK_EQ(L.levels[2].offset, 81920u);
        CHECK_EQ(L.levels[2].pitch, 256u);
        CHECK_EQ(L.surface_offset(1, 3), 65536u + 3 * 4096u);
        CHECK_EQ(L.size, 90112u);
        // Without mipmaps 3D keeps UBWC, flags for every slice
        d.levels = 1;
        CHECK(compute(d, L));
        CHECK(L.ubwc && L.levels[0].ubwc);
        CHECK_EQ(L.meta_layer_stride, 4096u);
        CHECK_EQ(L.levels[0].offset, 8u * 4096);
    }
    {
        // Imported linear buffer: 64 byte rows suffice, the offset counts into the size
        Desc d;
        d.width = 100, d.height = 10, d.tile = Tile::kLinear, d.pitch = 448, d.offset = 4096;
        CHECK(compute(d, L));
        CHECK(!L.ubwc);
        CHECK_EQ(L.levels[0].offset, 4096u);
        CHECK_EQ(L.levels[0].size0, 448u * 12);
        CHECK_EQ(L.size, 8192u + 4096u);
        d.pitch = 450;
        CHECK(!compute(d, L));
        d.cpp = 16, d.pitch = 1600;
        CHECK(!compute(d, L));
        d.pitch = 1792;
        CHECK(compute(d, L));
    }
    {
        // 64 bytes per pixel with 4x MSAA: tiled without UBWC
        Desc d;
        d.width = d.height = 64, d.cpp = 16, d.samples = 4;
        CHECK(compute(d, L));
        CHECK(!L.ubwc && L.cpp == 64);
        CHECK_EQ(L.levels[0].pitch, 4096u);
    }
    {
        // Depth tiles every level, also the narrow ones
        Desc d;
        d.width = d.height = 8, d.levels = 4, d.depth_stencil = true, d.ubwc = false;
        CHECK(compute(d, L));
        for (const Level& l : L.levels) CHECK(l.tile == Tile::kTiled);
        d.depth_stencil = false;
        CHECK(compute(d, L));
        for (const Level& l : L.levels) CHECK(l.tile == Tile::kLinear);
    }
    {
        // RG8 has its own tile and flag block shape
        Desc d;
        d.width = d.height = 64, d.cpp = 2, d.rg8 = true;
        CHECK(compute(d, L));
        CHECK_EQ(L.levels[0].pitch, 128u);
        CHECK_EQ(L.meta_block_w, 16u);
        CHECK_EQ(L.meta_block_h, 8u);
        CHECK_EQ(L.base_align, 4096u);
        CHECK_EQ(L.levels[0].size0, 128u * 64);
    }
    {
        // Three channel formats: linear, pitch aligned as for four channels
        Desc d;
        d.cpp = 3, d.width = 100;
        CHECK(compute(d, L));
        CHECK(L.levels[0].tile == Tile::kLinear && !L.ubwc);
        CHECK_EQ(L.levels[0].pitch, 512u);
        d.cpp = 0;
        CHECK(!compute(d, L));
        // Narrow surfaces are linear without UBWC, unless shared with UBWC
        d = Desc{};
        d.width = 8, d.height = 64;
        CHECK(compute(d, L));
        CHECK(!L.ubwc && L.levels[0].tile == Tile::kLinear);
        d.force_ubwc = true;
        CHECK(compute(d, L));
        CHECK(L.ubwc && L.levels[0].tile == Tile::kTiled);
        d.cpp = 16, d.samples = 4;
        CHECK(!compute(d, L));
        // UBWC mips: small linear levels have no flags
        d = Desc{};
        d.width = d.height = 64, d.levels = 7;
        CHECK(compute(d, L));
        CHECK(L.levels[2].ubwc && !L.levels[3].ubwc && L.levels[3].tile == Tile::kLinear);
        CHECK_EQ(L.levels[3].meta_size, 0u);
        // 16 bit MSAA has its own flag blocks
        uint32_t bw = 0, bh = 0;
        CHECK(ubwc_block(2, 4, false, bw, bh) && bw == 4 && bh == 4);
        CHECK(ubwc_block(1, 8, false, bw, bh) && bw == 4 && bh == 2);
        CHECK(ubwc_block(4, 4, false, bw, bh) && bw == 4 && bh == 4);
        CHECK(!ubwc_block(16, 4, false, bw, bh));
        d = Desc{};
        d.width = d.height = 64, d.levels = 8;
        CHECK(!compute(d, L));
        d.levels = 7;
        CHECK(compute(d, L));
        CHECK_EQ(L.levels.size(), 7u);
        d = Desc{};
        d.depth = 2;
        CHECK(!compute(d, L));
        d.is_3d = true, d.samples = 4;
        CHECK(!compute(d, L));
    }
}

// ---- compute dispatch packets ----

struct Regs {
    std::vector<std::pair<uint32_t, uint32_t>> w;
    std::vector<uint32_t> ops;
    bool parse(const usr::Vec<uint32_t>& ib) {
        for (size_t i = 0; i < ib.size();) {
            const pm4::Header h = pm4::decode(ib[i]);
            if (!h.type || i + 1 + h.count > ib.size()) return false;
            if (h.type == 4)
                for (uint32_t k = 0; k < h.count; ++k) w.push_back({h.reg + k, ib[i + 1 + k]});
            else
                ops.push_back(h.op);
            i += 1 + h.count;
        }
        return true;
    }
    bool get(uint32_t r, uint32_t& v) const {
        bool f = false;
        for (auto& e : w)
            if (e.first == r) v = e.second, f = true;
        return f;
    }
    uint32_t at(uint32_t r) const {
        uint32_t v = 0xdeadbeefu;
        get(r, v);
        return v;
    }
};

static void test_cs() {
    using namespace reg;
    cs::Program p;
    p.iova = 0x1000040, p.instrlen = 3, p.full_regs = 10, p.half_regs = 4, p.branchstack = 3, p.constlen = 260;
    p.local_id_reg = 0, p.wg_id_reg = 0x20, p.shared_bytes = 4096, p.nuav = 2, p.bindless = kXsConfigBindlessUav;
    p.pvt_per_fiber = 1024, p.pvt_per_sp = 1u << 20, p.pvt_iova = 0x2000000;
    cs::Dispatch d;
    d.local[0] = 8, d.local[1] = 12, d.local[2] = 2;
    d.groups[0] = 5, d.groups[1] = 6, d.groups[2] = 7;
    std::vector<uint32_t> consts(4 * 3, 0x3f800000u);
    d.consts = consts.data(), d.const_vec4 = 3;
    cs::Ubo u{0x1234500000ull, 100};
    d.ubos = &u, d.ubo_count = 1;
    d.bindless[1] = 0x3000000;
    d.border = 0x4000080;
    usr::Vec<uint32_t> ib;
    CHECK(cs::emit(ib, p, d));
    Regs r;
    CHECK(r.parse(ib));
    CHECK(!r.ops.empty() && r.ops.front() == pm4::kSetMarker);
    CHECK(r.ops.size() >= 3 && r.ops[r.ops.size() - 3] == pm4::kExecCs);
    CHECK_EQ(r.at(kSpCsConstConfig), 65u | kConstConfigEnabled);
    CHECK_EQ(r.at(kSpCsConfig), kXsConfigBindlessUav | kXsConfigEnabled | 2u << 22);
    CHECK_EQ(r.at(kSpCsWieCntl0), 0x20u | 0xfcu << 8 | 0xfcu << 16 | 0u << 24);
    CHECK_EQ(r.at(kSpCsWieCntl1), 0xfcu | kWieCntl1RastOrderTiled);
    CHECK_EQ(r.at(kSpCsWgeCntl), 0xfcu | kWgeCntlZFirst | 4u << 20 | 5u << 26);
    const uint32_t ls = 7u << 2 | 11u << 12 | 1u << 22;
    CHECK_EQ(r.at(kSpCsNdrange7), ls);
    CHECK_EQ(r.at(kSpCsNdrange0), 3u | ls);
    CHECK_EQ(r.at(kSpCsNdrange0 + 1), 40u);
    CHECK_EQ(r.at(kSpCsNdrange0 + 3), 72u);
    CHECK_EQ(r.at(kSpCsNdrange0 + 5), 14u);
    CHECK_EQ(r.at(kSpCsKernelGroupX + 2), 7u);
    CHECK_EQ(r.at(kSpCsCntl0), 4u << 1 | 10u << 7 | 4u << 13 | kXsCntl0MergedRegs);
    CHECK_EQ(r.at(kSpCsInstrSize), 3u);
    CHECK_EQ(r.at(kSpCsBase), 0x1000040u);
    CHECK_EQ(r.at(kSpCsBase + 1), 0u);
    CHECK_EQ(r.at(kSpCsPvtMemParam), 2u);
    CHECK_EQ(r.at(kSpCsPvtMemSize), 256u | 1u << 31);
    CHECK_EQ(r.at(kSpCsPvtMemStackOffset), 512u);
    CHECK_EQ(r.at(kSpCsCntl1), 3u | 3u << 5);
    CHECK_EQ(r.at(kSpCsBindlessBase + 2), 0x3000000u | kBindlessDesc64B);
    CHECK_EQ(r.at(kTpl1CsBorderColorBase), 0x4000080u);
    uint32_t v = 0;
    CHECK(!r.get(kSpCsBindlessBase, v));
    CHECK(!r.get(kSpPsInstrSize, v));
    // The UBO descriptor: address and size in vec4
    bool ubo = false;
    for (size_t i = 0; i + 4 < ib.size(); ++i)
        if (ib[i] == pm4::type7(pm4::kLoadState6Frag, 5) &&
            ib[i + 1] == pm4::load_state6(0, pm4::kStUbo, pm4::kSsDirect, pm4::kSbCsShader, 1))
            ubo = ib[i + 4] == 0x34500000u && ib[i + 5] == (0x12u | 7u << 17);
    CHECK(ubo);

    // Long programs get the instruction size workaround
    p.instrlen = 200;
    usr::Vec<uint32_t> ib2;
    CHECK(cs::emit(ib2, p, d));
    Regs r2;
    CHECK(r2.parse(ib2));
    CHECK_EQ(r2.at(kSpPsInstrSize), 200u);

    // Refused: bad sizes, misaligned program, too many invocations, missing constants
    auto refused = [&](auto change) {
        cs::Program q = p;
        cs::Dispatch e = d;
        change(q, e);
        usr::Vec<uint32_t> x;
        return !cs::emit(x, q, e) && x.size() == 0;
    };
    CHECK(refused([](cs::Program& q, cs::Dispatch&) { q.iova += 4; }));
    CHECK(refused([](cs::Program& q, cs::Dispatch&) { q.instrlen = 0; }));
    CHECK(refused([](cs::Program& q, cs::Dispatch&) { q.constlen = 6; }));
    CHECK(refused([](cs::Program& q, cs::Dispatch&) { q.shared_bytes = 40000; }));
    CHECK(refused([](cs::Program&, cs::Dispatch& e) { e.local[0] = 64, e.local[1] = 32; }));
    CHECK(refused([](cs::Program&, cs::Dispatch& e) { e.groups[1] = 0; }));
    CHECK(refused([](cs::Program&, cs::Dispatch& e) { e.consts = nullptr; }));
    CHECK(refused([](cs::Program& q, cs::Dispatch&) { q.pvt_iova = 0; }));
    CHECK(refused([](cs::Program&, cs::Dispatch& e) { e.border += 64; }));
}

// ---- formats and descriptors ----

static void test_desc() {
    using P = abi::PipeFmt;
    CHECK_EQ(fmt::info(P::kR8G8B8A8Unorm).tex, 0x30u);
    CHECK(fmt::info(P::kB8G8R8A8Unorm).swap == fmt::Swap::kWxyz);
    CHECK_EQ(fmt::info(P::kR10G10B10A2Unorm).rt, 0x37u);
    CHECK_EQ(fmt::info(P::kR9G9B9E5Float).rt, fmt::kFmtNone);
    CHECK_EQ(fmt::info(P::kBc3Unorm).block_w, 4u);
    CHECK_EQ(fmt::info(P::kB2G3R3Unorm).cpp, 0u);
    CHECK(fmt::info(P::kR8G8Unorm).flags & fmt::kRg8);
    // Every supported format is consistent: a hardware format, and render formats only for single texel blocks
    for (uint32_t i = 1; i < uint32_t(P::kCount); ++i) {
        const fmt::Info fi = fmt::info(P(i));
        if (!fi.cpp) continue;
        CHECK(fi.tex != fmt::kFmtNone);
        CHECK(fi.rt == fmt::kFmtNone || (fi.block_w == 1 && (fi.cpp & (fi.cpp - 1)) == 0));
    }

    uint32_t d[desc::kDwords];
    layout::Layout L;
    layout::Desc ld;
    ld.width = ld.height = 64;
    CHECK(layout::compute(ld, L));
    desc::View v;
    v.format = P::kR8G8B8A8Unorm;
    CHECK(desc::image(d, L, 0x100000, v));
    CHECK_EQ(d[0], 3u | (0u << 4 | 1u << 7 | 2u << 10 | 3u << 13) | 0x30u << 22);
    CHECK_EQ(d[1], 64u | 64u << 15);
    CHECK_EQ(d[2], 2u | 256u << 7 | 1u << 29);
    CHECK_EQ(d[3], 4u | 1u << 28);
    CHECK_EQ(d[4], 0x101000u);
    CHECK_EQ(d[5], 1u << 17);
    CHECK_EQ(d[7], 0x100000u);
    CHECK_EQ(d[9], 64u);
    CHECK_EQ(d[10], 1u | 2u << 8 | 4u << 12);
    v.format = P::kR16Float; // other block size
    CHECK(!desc::image(d, L, 0x100000, v));
    v.format = P::kR8G8B8A8Unorm;
    CHECK(!desc::image(d, L, 0x100010, v));
    v.levels = 2;
    CHECK(!desc::image(d, L, 0x100000, v));

    // Linear BGRA keeps its swap; tiled ones always use WZYX
    ld = layout::Desc{};
    ld.width = 100, ld.height = 10, ld.tile = layout::Tile::kLinear;
    CHECK(layout::compute(ld, L));
    v = desc::View{};
    v.format = P::kB8G8R8A8Unorm;
    CHECK(desc::image(d, L, 0, v));
    CHECK_EQ(d[0] >> 30, uint32_t(fmt::Swap::kWxyz));
    CHECK_EQ(d[0] & 3u, 0u);
    CHECK_EQ(d[3] >> 28 & 1u, 0u);
    // RGB565 reads alpha as one, also through a view swizzle
    ld = layout::Desc{};
    ld.width = ld.height = 32, ld.cpp = 2;
    CHECK(layout::compute(ld, L));
    v.format = P::kB5G6R5Unorm;
    v.swiz[0] = fmt::kW;
    CHECK(desc::image(d, L, 0, v));
    CHECK_EQ(d[0] >> 4 & 7u, uint32_t(fmt::kOne));
    CHECK_EQ(d[0] >> 13 & 7u, uint32_t(fmt::kOne));
    CHECK_EQ(d[0] >> 30, 0u);

    // 3D: depth and the minimum slice size; cube: depth counts cubes
    ld = layout::Desc{};
    ld.width = 32, ld.height = 24, ld.depth = 8, ld.levels = 3, ld.is_3d = true;
    CHECK(layout::compute(ld, L));
    v = desc::View{};
    v.format = P::kR8G8B8A8Unorm, v.type = desc::Type::k3d, v.levels = 3;
    CHECK(desc::image(d, L, 0, v));
    CHECK_EQ(d[5] >> 17, 8u);
    CHECK_EQ(d[3], 2u | 1u << 23);
    CHECK_EQ(d[2] >> 29, 3u);
    ld = layout::Desc{};
    ld.width = ld.height = 16, ld.layers = 12;
    CHECK(layout::compute(ld, L));
    v = desc::View{};
    v.format = P::kR8G8B8A8Unorm, v.type = desc::Type::kCube, v.layers = 12;
    CHECK(desc::image(d, L, 0, v));
    CHECK_EQ(d[5] >> 17, 2u);
    v.layers = 7;
    CHECK(!desc::image(d, L, 0, v));

    // Buffers: 64 byte base, texel offset; three component texels move the base further down
    CHECK(desc::buffer(d, P::kR32G32B32A32Float, 0x10010, 160));
    CHECK_EQ(d[4], 0x10000u);
    CHECK_EQ(d[2], 1u << 16 | 4u << 29);
    CHECK_EQ(d[1], 10u);
    CHECK(desc::buffer(d, P::kR32G32B32Float, 0x10044, 120));
    CHECK_EQ(d[4], 0xffc0u);
    CHECK_EQ(d[2] >> 16 & 0x3fu, 11u);
    CHECK(!desc::buffer(d, P::kBc1Unorm, 0, 64));

    // Samplers
    desc::Sampler sm;
    sm.min = sm.mag = abi::PipeFilter::kLinear, sm.mip = sm.mip_linear = true;
    sm.wrap[0] = abi::PipeWrap::kClampToEdge, sm.wrap[2] = abi::PipeWrap::kClamp;
    sm.lod_bias = -1, sm.compare = true, sm.func = abi::PipeCompare::kLess, sm.max_aniso = 16, sm.border = 3;
    uint32_t ss[desc::kSamplerDwords], sat = 0;
    CHECK(desc::sampler(ss, sm, &sat));
    CHECK_EQ(sat, 4u);
    CHECK_EQ(ss[0], 1u | 2u << 1 | 2u << 3 | 1u << 5 | 0u << 8 | 3u << 11 | 4u << 14 | 0x1f00u << 19);
    CHECK_EQ(ss[1], 1u << 1 | 4095u << 8);
    CHECK_EQ(ss[2], 1u << 5 | 3u << 7);
    sm = desc::Sampler{};
    CHECK(desc::sampler(ss, sm, &sat));
    CHECK_EQ(ss[0], 0u);
    CHECK_EQ(ss[1], 1u << 6 | 4095u << 8);
}

// ---- border colours ----

static void test_border() {
    using P = abi::PipeFmt;
    CHECK_EQ(border::float_to_half(1.0f), 0x3c00u);
    CHECK_EQ(border::float_to_half(-2.0f), 0xc000u);
    CHECK_EQ(border::float_to_half(65504.0f), 0x7bffu);
    CHECK_EQ(border::float_to_half(1e6f), 0x7c00u);
    CHECK_EQ(border::float_to_half(0x1p-24f), 0x0001u);
    CHECK_EQ(border::float_to_half(0x1p-25f), 0x0000u);   // tie to even
    CHECK_EQ(border::float_to_half(0x1.8p-24f), 0x0002u); // tie to even
    CHECK_EQ(border::float_to_half(0x1p-14f), 0x0400u);
    CHECK_EQ(border::float_to_half(1.0f + 0x1p-11f), 0x3c00u);
    CHECK_EQ(border::float_to_half(1.0f + 0x1.8p-10f), 0x3c02u);
    CHECK_EQ(border::float_to_half(__builtin_nanf("")) & 0x7e00u, 0x7e00u);

    uint8_t e[border::kEntryBytes];
    auto u16 = [&](uint32_t o) { return uint32_t(e[o] | e[o + 1] << 8); };
    auto u32 = [&](uint32_t o) { return uint32_t(e[o] | e[o + 1] << 8 | e[o + 2] << 16 | uint32_t(e[o + 3]) << 24); };
    const uint32_t red[4] = {__builtin_bit_cast(uint32_t, 1.0f), 0, __builtin_bit_cast(uint32_t, -0.5f),
                             __builtin_bit_cast(uint32_t, 2.0f)};
    CHECK(border::entry(e, P::kR8G8B8A8Unorm, red));
    CHECK_EQ(u32(0), 0x3f800000u);
    CHECK_EQ(u16(16), 0xffffu);
    CHECK_EQ(u16(16 + 4), 0u);  // unorm clamps -0.5 to 0
    CHECK_EQ(u16(24 + 4), uint32_t(uint16_t(-16384)));
    CHECK_EQ(u16(32 + 6), 0x4000u); // fp16 of 2.0
    CHECK_EQ(u16(64 + 6), 0x3c00u); // clamped for sRGB
    CHECK_EQ(e[48], 0xffu);
    CHECK_EQ(e[51], 0xffu);
    CHECK_EQ(u16(40), 0x1fu);
    CHECK_EQ(u16(42), 0x801fu);
    CHECK_EQ(u16(44), 0xf00fu);
    CHECK_EQ(u32(56), 0x3ffu | 3u << 30);
    CHECK_EQ(u32(60), 0xffffffu);
    // Formats without alpha read it as one: no entry for it
    CHECK(border::entry(e, P::kB5G6R5Unorm, red));
    CHECK_EQ(u32(12), 0u);
    // Integers clamp to the channel size in the 16 bit slots, the 32 bit slots keep the bits
    const uint32_t big[4] = {300, uint32_t(-200), 70000, 5};
    CHECK(border::entry(e, P::kR8G8B8A8Sint, big));
    CHECK_EQ(u32(0), 300u);
    CHECK_EQ(u16(32), 127u);
    CHECK_EQ(u16(34), uint32_t(uint16_t(-128)));
    CHECK(border::entry(e, P::kR10G10B10A2Uint, big));
    CHECK_EQ(u16(32), 300u);
    CHECK_EQ(u16(38), 3u);
    // Stencil view: the value in X
    const uint32_t st[4] = {0, 0, 0, 0};
    const uint32_t st1[4] = {0x55, 0, 0, 0};
    CHECK(border::entry(e, P::kS8Uint, st1));
    CHECK_EQ(u16(32), 0x55u);
    CHECK(border::entry(e, P::kS8Uint, st));
    CHECK(!border::entry(e, P::kB2G3R3Unorm, st));
}

// ---- render targets ----

static void test_rt() {
    using namespace reg;
    using P = abi::PipeFmt;
    const ChipInfo* a730 = find_chip(0x07030001);
    const ChipInfo* a740 = find_chip(0x43050a01);
    const ChipInfo* a750 = find_chip(0x43051401);
    CHECK(a730 && a740 && a750);
    if (!a730 || !a740 || !a750) return;

    layout::Layout c0, c2, zs, s8;
    layout::Desc ld;
    ld.width = 256, ld.height = 128, ld.layers = 4;
    CHECK(layout::compute(ld, c0));
    ld = layout::Desc{};
    ld.width = 300, ld.height = 128, ld.tile = layout::Tile::kLinear, ld.ubwc = false;
    CHECK(layout::compute(ld, c2));
    ld = layout::Desc{};
    ld.width = 256, ld.height = 128, ld.layers = 2, ld.depth_stencil = true;
    CHECK(layout::compute(ld, zs));
    rt::Framebuffer fb;
    fb.width = 256, fb.height = 128;
    fb.color[0] = {&c0, 0x10000000, P::kR8G8B8A8Srgb, 0, 1, 3};
    fb.color[2] = {&c2, 0x20000000, P::kR32Uint, 0, 0, 1};
    fb.zs = {&zs, 0x30000000, P::kZ24UnormS8Uint, 0, 0, 2};
    usr::Vec<uint32_t> ib;
    CHECK(rt::begin_sysmem(ib, *a740, fb));
    Regs r;
    CHECK(r.parse(ib));
    CHECK(!r.ops.empty() && r.ops.front() == pm4::kSetMarker);
    CHECK_EQ(r.at(kGrasScWindowScissorBr), 255u | 127u << 16);
    CHECK_EQ(r.at(kGrasA2dScissorBr), 255u | 127u << 16);
    CHECK_EQ(r.at(kRbBufferCntl), 0x3ffu);
    CHECK_EQ(r.at(kGrasScBinCntl), 0u);
    const uint32_t m0 = kRbMrt, m2 = kRbMrt + 2 * kRbMrtStride;
    CHECK_EQ(r.at(m0 + kRbMrtBufInfo), 0x30u | 3u << 8 | kMrtBufLossless);
    CHECK_EQ(r.at(m0 + kRbMrtPitch), c0.levels[0].pitch >> 6);
    CHECK_EQ(r.at(m0 + kRbMrtArrayPitch), uint32_t(c0.layer_stride >> 6));
    CHECK_EQ(r.at(m0 + kRbMrtBase), uint32_t(0x10000000 + c0.surface_offset(0, 1)));
    CHECK_EQ(r.at(kRbColorFlagBuffer), uint32_t(0x10000000 + c0.meta_offset(0, 1)));
    CHECK_EQ(r.at(kRbColorFlagBuffer + 2), c0.levels[0].meta_pitch >> 6 | uint32_t(c0.meta_layer_stride >> 9) << 11);
    CHECK_EQ(r.at(kSpPsMrt), 0x30u);
    CHECK_EQ(r.at(m2 + kRbMrtBufInfo), 0x4bu | uint32_t(fmt::Swap::kWzyx) << 13);
    CHECK_EQ(r.at(m2 + kRbMrtPitch), c2.levels[0].pitch >> 6);
    CHECK_EQ(r.at(m2 + kRbMrtBase), 0x20000000u);
    CHECK_EQ(r.at(kSpPsMrt + 2), 0x4bu | kPsMrtUint);
    CHECK_EQ(r.at(kRbColorFlagBuffer + 2 * 3 + 2), 0u);
    CHECK_EQ(r.at(kRbMrt + kRbMrtStride + kRbMrtBufInfo), 0xdeadbeefu); // unbound slots stay untouched
    CHECK_EQ(r.at(kRbSrgbCntl), 1u);
    CHECK_EQ(r.at(kSpSrgbCntl), 1u);
    CHECK_EQ(r.at(kGrasLrzMrtBufferInfo0), 0x30u);
    CHECK_EQ(r.at(kRbDepthBufferInfo), kDepth6_24_8 | 3u << 5 | kDepthBufLossless);
    CHECK_EQ(r.at(kGrasSuDepthBufferInfo), kDepth6_24_8);
    CHECK_EQ(r.at(kRbDepthBufferPitch), zs.levels[0].pitch >> 6);
    CHECK_EQ(r.at(kRbDepthBufferBase), uint32_t(0x30000000 + zs.surface_offset(0, 0))); // flags first
    CHECK_EQ(r.at(kRbDepthFlagBufferBase), uint32_t(0x30000000 + zs.meta_offset(0, 0)));
    CHECK_EQ(r.at(kRbStencilBufferInfo), 0u);
    CHECK_EQ(r.at(kGrasClArraySize), 0u); // the shortest: one layer of colour target 2
    CHECK_EQ(r.at(kRbDestMsaaCntl), kMsaaDisable);
    CHECK_EQ(r.at(kRbResolveGmemBufferInfo), 0u);
    // Sysmem CCU split: depth caches first, then colour (6 CCUs: 1.5 MiB)
    CHECK_EQ(r.at(kRbCcuCacheCntl), 0x180000u << 11);
    CHECK_EQ(r.at(kVpcAttrBufGmemSize), 0xdeadbeefu);

    // Layered: the smallest layer count of the bound targets
    fb.color[2] = {};
    ib = usr::Vec<uint32_t>{};
    CHECK(rt::begin_sysmem(ib, *a740, fb));
    Regs r2;
    CHECK(r2.parse(ib));
    CHECK_EQ(r2.at(kGrasClArraySize), 1u);

    // a730: 4 CCUs; a750: the vertex attribute buffer behind the colour caches
    ib = usr::Vec<uint32_t>{};
    CHECK(rt::begin_sysmem(ib, *a730, fb));
    Regs r3;
    CHECK(r3.parse(ib));
    CHECK_EQ(r3.at(kRbCcuCacheCntl), 0x100000u << 11);
    const rt::Ccu cc = rt::sysmem_ccu(*a750);
    CHECK_EQ(cc.color_offset, 0x180000u);
    CHECK_EQ(cc.attr_offset, 0x1e0000u);
    CHECK_EQ(cc.attr_size, 0x20000u);
    ib = usr::Vec<uint32_t>{};
    CHECK(rt::begin_sysmem(ib, *a750, fb));
    Regs r4;
    CHECK(r4.parse(ib));
    CHECK_EQ(r4.at(kVpcAttrBufGmemBase), 0x1e0000u);
    CHECK_EQ(r4.at(kPcAttrBufGmemSize), 0x20000u);

    // Stencil only
    ld = layout::Desc{};
    ld.width = 256, ld.height = 128, ld.cpp = 1, ld.depth_stencil = true, ld.ubwc = false;
    CHECK(layout::compute(ld, s8));
    rt::Framebuffer sf;
    sf.width = 200, sf.height = 100;
    sf.zs = {&s8, 0x40000000, P::kS8Uint, 0, 0, 1};
    ib = usr::Vec<uint32_t>{};
    CHECK(rt::begin_sysmem(ib, *a740, sf));
    Regs r5;
    CHECK(r5.parse(ib));
    CHECK_EQ(r5.at(kRbDepthBufferInfo), kDepth6_32 | 3u << 5);
    CHECK_EQ(r5.at(kRbDepthBufferBase), 0u);
    CHECK_EQ(r5.at(kRbStencilBufferInfo), kStencilBufSeparate | 3u << 2);
    CHECK_EQ(r5.at(kRbStencilBufferPitch), s8.levels[0].pitch >> 6);
    CHECK_EQ(r5.at(kRbStencilBufferBase), 0x40000000u);
    CHECK_EQ(r5.at(kGrasLrzMrtBufferInfo0), 0u);
    CHECK_EQ(r5.at(kGrasClArraySize), 0u);

    // Z32F with its separate stencil plane (Z32F_S8)
    layout::Layout z32;
    ld = layout::Desc{};
    ld.width = 256, ld.height = 128, ld.cpp = 4, ld.depth_stencil = true;
    CHECK(layout::compute(ld, z32));
    rt::Framebuffer zf;
    zf.width = 200, zf.height = 100;
    zf.zs = {&z32, 0x40000000, P::kZ32Float, 0, 0, 1};
    zf.stencil = {&s8, 0x48000000, P::kS8Uint, 0, 0, 1};
    ib = usr::Vec<uint32_t>{};
    CHECK(rt::begin_sysmem(ib, *a740, zf));
    Regs r5b;
    CHECK(r5b.parse(ib));
    CHECK_EQ(r5b.at(kRbDepthBufferInfo) & 7u, uint32_t(kDepth6_32));
    CHECK_EQ(r5b.at(kRbDepthBufferBase), 0x40000000u + uint32_t(z32.surface_offset(0, 0)));
    CHECK_EQ(r5b.at(kRbStencilBufferInfo), kStencilBufSeparate | 3u << 2);
    CHECK_EQ(r5b.at(kRbStencilBufferBase), 0x48000000u);
    zf.zs.format = P::kZ24UnormS8Uint; // has its own stencil
    ib = usr::Vec<uint32_t>{};
    CHECK(!rt::begin_sysmem(ib, *a740, zf));

    // MSAA
    layout::Layout ms;
    ld = layout::Desc{};
    ld.width = 64, ld.height = 64, ld.samples = 4;
    CHECK(layout::compute(ld, ms));
    rt::Framebuffer mf;
    mf.width = mf.height = 64, mf.samples = 4;
    mf.color[0] = {&ms, 0x50000000, P::kR8G8B8A8Unorm, 0, 0, 1};
    ib = usr::Vec<uint32_t>{};
    CHECK(rt::begin_sysmem(ib, *a740, mf));
    Regs r6;
    CHECK(r6.parse(ib));
    CHECK_EQ(r6.at(kTpl1RasMsaaCntl), 2u);
    CHECK_EQ(r6.at(kGrasScDestMsaaCntl), 2u);
    CHECK_EQ(r6.at(kRbResolveGmemBufferInfo), 2u << 3);
    CHECK_EQ(r6.at(kRbDepthBufferInfo), kDepth6None);

    // Refused framebuffers leave the IB unchanged
    auto refused = [&](auto change) {
        rt::Framebuffer f = fb;
        change(f);
        usr::Vec<uint32_t> v;
        CHECK(v.push(0x12345678u));
        const bool ok = rt::begin_sysmem(v, *a740, f);
        return !ok && v.size() == 1 && v[0] == 0x12345678u;
    };
    CHECK(refused([](rt::Framebuffer& f) { f.width = 0; }));
    CHECK(refused([](rt::Framebuffer& f) { f.height = rt::kMaxSize + 1; }));
    CHECK(refused([](rt::Framebuffer& f) { f.width = 257; }));                // larger than the targets
    CHECK(refused([](rt::Framebuffer& f) { f.samples = 3; }));
    CHECK(refused([](rt::Framebuffer& f) { f.samples = 4; }));                // targets are single sampled
    CHECK(refused([](rt::Framebuffer& f) { f.color[0].format = P::kBc1Unorm; })); // no render target format
    CHECK(refused([](rt::Framebuffer& f) { f.color[0].format = P::kR16Float; })); // other block size
    CHECK(refused([](rt::Framebuffer& f) { f.color[0].layer = 3; }));            // past the last layer
    CHECK(refused([](rt::Framebuffer& f) { f.color[0].level = 1; }));
    CHECK(refused([](rt::Framebuffer& f) { f.color[0].iova += 32; }));
    CHECK(refused([](rt::Framebuffer& f) { f.zs.format = P::kR8G8B8A8Unorm; }));
    CHECK(refused([](rt::Framebuffer& f) { f.zs.format = P::kZ32Float; f.zs.layers = 0; }));
}

// ---- fixed function graphics state ----

static void test_gfx() {
    using namespace reg;
    using P = abi::PipeFmt;
    auto f = [](float v) { return __builtin_bit_cast(uint32_t, v); };
    // Guard band: freedreno's 3.6 float, rounded down
    CHECK_EQ(gfx::guardband(960, 960), 5u << 6 | 2u);
    CHECK_EQ(gfx::guardband(0, 1), 0x1ffu);
    CHECK_EQ(gfx::guardband(0, 0), 0x1ffu);
    CHECK_EQ(gfx::guardband(8192, 8192), 1u << 6 | 31u); // (32767 - 8192) / 8192 = 2.9999: 1.49994 * 2
    CHECK_EQ(gfx::guardband(100, -50), gfx::guardband(100, 50));

    gpu::pipe::Raster rs;
    abi::PipePolyMode pm;
    rs.poly_front = abi::PipePolyMode::kLine, rs.poly_back = abi::PipePolyMode::kPoint;
    CHECK(!gfx::polygon_mode(rs, pm));
    rs.cull = abi::PipeCull::kBack;
    CHECK(gfx::polygon_mode(rs, pm) && pm == abi::PipePolyMode::kLine);
    rs.cull = abi::PipeCull::kFront;
    CHECK(gfx::polygon_mode(rs, pm) && pm == abi::PipePolyMode::kPoint);

    static gpu::pipe::State st;
    st.rs = gpu::pipe::Raster{};
    st.rs.cull = abi::PipeCull::kBack, st.rs.line_width = 2.0f, st.rs.point_size = 3.5f;
    st.rs.flags = abi::kPipeRsFrontCcw | abi::kPipeRsOffsetFill | abi::kPipeRsMultisample | abi::kPipeRsFlatFirst;
    st.rs.offset_factor = 1.5f, st.rs.offset_units = 2.0f;
    st.vp = {10, 20, 100, 50, 0, 1};
    st.scissor_en = true, st.scissor = {5, 6, 7, 8};
    st.views = 2;
    st.more_views[0].vp = {0, 0, 64, -32, 0.25f, 0.75f};
    st.ds.depth_test = st.ds.depth_write = true, st.ds.depth_func = abi::PipeCompare::kLessEqual;
    st.ds.stencil = true;
    st.ds.front = {abi::PipeCompare::kEqual, abi::PipeStencilOp::kZero, abi::PipeStencilOp::kIncrWrap,
                   abi::PipeStencilOp::kReplace, 0x12, 0x34, 0x56};
    st.ds.back.ref = 0x78;
    st.blend[0].enable = true;
    st.blend[0].src_rgb = abi::PipeBlendFactor::kSrcAlpha, st.blend[0].dst_rgb = abi::PipeBlendFactor::kOneMinusSrcAlpha;
    st.blend[0].eq_a = abi::PipeBlendEq::kMax, st.blend[0].src_a = abi::PipeBlendFactor::kDstColor;
    st.blend[0].color_mask = 0x7;
    st.blend[1].enable = true; // integer target: no blending
    st.blend[2].logic = true, st.blend[2].logic_op = abi::PipeLogicOp::kXor;
    st.blend[3].logic = true, st.blend[3].logic_op = abi::PipeLogicOp::kXor; // float target: no logic op
    st.blend_color[0] = 0.5f;
    st.ms.mask = 0xffff00ffu;
    gfx::Targets t;
    t.width = 300, t.height = 200;
    t.color[0] = P::kR8G8B8A8Unorm, t.color[1] = P::kR32Uint, t.color[2] = P::kR8G8B8A8Unorm, t.color[3] = P::kR16Float;
    t.depth = t.stencil = true;
    usr::Vec<uint32_t> ib;
    pm4::Writer o{ib};
    CHECK(gfx::emit(o, st, t, true));
    Regs r;
    CHECK(r.parse(ib));
    CHECK_EQ(r.at(kGrasClCntl), kClZClampEnable | kClVpClipCodeIgnore);
    CHECK_EQ(r.at(kGrasSuCntl), kSuCullBack | 4u << 3 | kSuPolyOffset | kSuLineModeRect);
    CHECK_EQ(r.at(kGrasSuPointSize), 56u);
    CHECK_EQ(r.at(kGrasSuPointMinmax), 56u | 56u << 16);
    CHECK_EQ(r.at(kGrasSuPolyOffsetScale), f(1.5f));
    CHECK_EQ(r.at(kGrasSuPolyOffsetOffset), f(2.0f));
    CHECK_EQ(r.at(kPcCntl), 0u);
    CHECK_EQ(r.at(kVpcRastCntl), kPolyTriangles);
    CHECK_EQ(r.at(kGrasClViewport + 0), f(60.0f));
    CHECK_EQ(r.at(kGrasClViewport + 1), f(50.0f));
    CHECK_EQ(r.at(kGrasClViewport + 2), f(45.0f));
    CHECK_EQ(r.at(kGrasClViewport + 3), f(25.0f));
    CHECK_EQ(r.at(kGrasClViewport + 4), f(0.5f));
    CHECK_EQ(r.at(kGrasClViewport + 5), f(0.5f));
    CHECK_EQ(r.at(kGrasScViewportScissor), 10u | 20u << 16);
    CHECK_EQ(r.at(kGrasScViewportScissor + 1), 109u | 69u << 16);
    CHECK_EQ(r.at(kGrasScScreenScissor), 5u | 6u << 16);
    CHECK_EQ(r.at(kGrasScScreenScissor + 1), 11u | 13u << 16);
    // Viewport 1: flipped, no scissor: the whole target
    CHECK_EQ(r.at(kGrasClViewport + 6 + 3), f(-16.0f));
    CHECK_EQ(r.at(kGrasScViewportScissor + 2), 0u);
    CHECK_EQ(r.at(kGrasScViewportScissor + 3), 63u);
    CHECK_EQ(r.at(kGrasScScreenScissor + 3), 299u | 199u << 16);
    CHECK_EQ(r.at(kGrasClViewportZclamp + 2), f(0.0f));
    CHECK_EQ(r.at(kGrasClViewportZclamp + 3), f(1.0f));
    CHECK_EQ(r.at(kGrasClGuardbandClipAdj), gfx::guardband(60, 50) < gfx::guardband(32, 32)
                                                ? gfx::guardband(60, 50) | gfx::guardband(16, -16) << 10
                                                : gfx::guardband(32, 32) | gfx::guardband(16, -16) << 10);
    CHECK_EQ(r.at(kRbDepthCntl), kDepthTest | kDepthWrite | 3u << 2 | kDepthClamp | kDepthRead);
    CHECK_EQ(r.at(kGrasSuDepthCntl), 1u);
    CHECK_EQ(r.at(kRbStencilCntl), kStencilEnable | kStencilEnableBf | kStencilRead | 2u << 8 | 1u << 11 | 2u << 14 |
                                       6u << 17 | 7u << 20);
    CHECK_EQ(r.at(kRbStencilRefCntl), 0x12u | 0x78u << 8);
    CHECK_EQ(r.at(kRbStencilMask), 0x34u | 0xffu << 8);
    CHECK_EQ(r.at(kRbStencilWriteMask), 0x56u | 0xffu << 8);
    CHECK_EQ(r.at(kRbMrt + kRbMrtControl), kMrtColorBlend | kMrtAlphaBlend | 12u << 3 | 7u << 7);
    CHECK_EQ(r.at(kRbMrt + kRbMrtBlendControl), 6u | 0u << 5 | 7u << 8 | 1u << 16 | 4u << 21 | 1u << 24);
    CHECK_EQ(r.at(kRbMrt + kRbMrtStride + kRbMrtControl), 12u << 3 | 0xfu << 7);
    CHECK_EQ(r.at(kRbMrt + 2 * kRbMrtStride + kRbMrtControl), kMrtRop | 6u << 3 | 0xfu << 7);
    CHECK_EQ(r.at(kRbMrt + 3 * kRbMrtStride + kRbMrtControl), 12u << 3 | 0xfu << 7);
    CHECK_EQ(r.at(kRbMrt + 4 * kRbMrtStride + kRbMrtControl), 0u); // unbound: no components written
    CHECK_EQ(r.at(kSpBlendCntl), 1u | kBlendIndependent);
    CHECK_EQ(r.at(kRbBlendCntl), 5u | kBlendIndependent | 0x00ffu << 16);
    CHECK_EQ(r.at(kRbBlendConstant), f(0.5f));

    // GL logic op numbering to a3xx_rop_code
    const uint32_t rops[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
    for (uint32_t i = 0; i < 16; ++i) {
        st.blend[2].logic_op = abi::PipeLogicOp(i);
        usr::Vec<uint32_t> v;
        pm4::Writer w{v};
        CHECK(gfx::emit(w, st, t, true));
        Regs q;
        CHECK(q.parse(v));
        CHECK_EQ(q.at(kRbMrt + 2 * kRbMrtStride + kRbMrtControl) >> 3 & 0xfu, rops[i]);
    }

    // Without targets for them, depth and stencil are off; depth clamping clamps to the depth range
    t.depth = t.stencil = false;
    st.rs.flags |= abi::kPipeRsDepthClamp | abi::kPipeRsClipHalfZ;
    st.views = 1, st.vp = {0, 0, 16, 16, 0.75f, 0.25f};
    st.scissor = {0, 0, 0, 4};
    usr::Vec<uint32_t> v2;
    pm4::Writer w2{v2};
    CHECK(gfx::emit(w2, st, t, true));
    Regs r2;
    CHECK(r2.parse(v2));
    CHECK_EQ(r2.at(kRbDepthCntl), 0u);
    CHECK_EQ(r2.at(kRbStencilCntl), 0u);
    CHECK_EQ(r2.at(kGrasClCntl), kClZnearClipDisable | kClZfarClipDisable | kClZClampEnable | kClZeroGbScaleZ |
                                     kClVpClipCodeIgnore);
    CHECK_EQ(r2.at(kGrasClViewport + 4), f(0.75f));
    CHECK_EQ(r2.at(kGrasClViewport + 5), f(-0.5f));
    CHECK_EQ(r2.at(kGrasClViewportZclamp), f(0.25f));
    CHECK_EQ(r2.at(kRbViewportZclampMax), f(0.75f));
    CHECK_EQ(r2.at(kGrasScScreenScissor), 1u | 1u << 16); // empty scissor
    CHECK_EQ(r2.at(kGrasScScreenScissor + 1), 0u);
    // Lines: no culling and no polygon offset; differing polygon modes need two passes
    usr::Vec<uint32_t> v3;
    pm4::Writer w3{v3};
    CHECK(gfx::emit(w3, st, t, false));
    Regs r3;
    CHECK(r3.parse(v3));
    CHECK_EQ(r3.at(kGrasSuCntl) & (kSuCullBack | kSuPolyOffset), 0u);
    // Primitive restart only with a restart index the index type holds
    st.ib.index_bytes = 2, st.ib.restart = true;
    for (const uint32_t index : {0xffffffffu, 0xffffu}) {
        st.ib.restart_index = index;
        usr::Vec<uint32_t> v;
        pm4::Writer w{v};
        CHECK(gfx::emit(w, st, t, false));
        Regs q;
        CHECK(q.parse(v));
        CHECK_EQ(q.at(kPcCntl) & kPcPrimitiveRestart, index == 0xffffu ? kPcPrimitiveRestart : 0u);
    }
    st.ib = gpu::pipe::IndexBuffer{};
    st.rs.cull = abi::PipeCull::kNone, st.rs.poly_front = abi::PipePolyMode::kLine;
    usr::Vec<uint32_t> v4;
    pm4::Writer w4{v4};
    CHECK(!gfx::emit(w4, st, t, true));
    st.views = gfx::kMaxViewports + 1;
    CHECK(!gfx::emit(w4, st, t, false));
}

// ---- primitives, draw packets and vertex fetch ----

static void test_prim() {
    using P = abi::PipePrim;
    CHECK_EQ(prim::hw_type(P::kTriangles, 3), 4u);
    CHECK_EQ(prim::hw_type(P::kPoints, 3), 9u);
    CHECK_EQ(prim::hw_type(P::kTriangleStripAdj, 3), 0xdu);
    CHECK_EQ(prim::hw_type(P::kPatches, 3), 0x22u);
    CHECK_EQ(prim::hw_type(P::kPatches, 33), 0u);
    CHECK_EQ(prim::hw_type(P::kQuads, 3), 0u);
    CHECK_EQ(prim::hw_type(P::kLineLoop, 3), 0u);
    CHECK(prim::converted(P::kLineLoop) == P::kLineStrip);
    CHECK(prim::converted(P::kPolygon) == P::kTriangles);

    auto conv = [](P p, std::vector<uint32_t> src, bool restart, bool first) {
        usr::Vec<uint32_t> out;
        const bool ok = prim::convert(p, uint32_t(src.size()), restart, 0xffffu, first,
                                      [&](uint32_t i) { return src[i]; }, out);
        std::vector<uint32_t> v;
        for (size_t i = 0; i < out.size(); ++i) v.push_back(out[i]);
        return ok ? v : std::vector<uint32_t>{0xdead};
    };
    using V = std::vector<uint32_t>;
    // Last vertex provokes: quads keep their last vertex last, polygons vertex 0
    CHECK(conv(P::kQuads, {0, 1, 2, 3, 4, 5, 6, 7, 8}, false, false) == (V{0, 1, 3, 1, 2, 3, 4, 5, 7, 5, 6, 7}));
    CHECK(conv(P::kQuads, {0, 1, 2, 3}, false, true) == (V{0, 1, 2, 0, 2, 3}));
    CHECK(conv(P::kQuadStrip, {0, 1, 2, 3, 4, 5, 6}, false, false) == (V{0, 1, 3, 2, 0, 3, 2, 3, 5, 4, 2, 5}));
    CHECK(conv(P::kQuadStrip, {0, 1, 2, 3}, false, true) == (V{0, 1, 3, 0, 3, 2}));
    CHECK(conv(P::kPolygon, {0, 1, 2, 3, 4}, false, false) == (V{1, 2, 0, 2, 3, 0, 3, 4, 0}));
    CHECK(conv(P::kPolygon, {0, 1, 2, 3}, false, true) == (V{0, 1, 2, 0, 2, 3}));
    CHECK(conv(P::kLineLoop, {5, 6, 7}, false, false) == (V{5, 6, 7, 5}));
    CHECK(conv(P::kLineLoop, {5}, false, false) == V{});
    // Restart: every piece converts on its own; line strips separate their loops by ~0u
    CHECK(conv(P::kLineLoop, {1, 2, 0xffff, 0xffff, 3, 4, 5}, true, false) == (V{1, 2, 1, ~0u, 3, 4, 5, 3}));
    CHECK(conv(P::kQuads, {0, 1, 2, 0xffff, 3, 4, 5, 6}, true, false) == (V{3, 4, 6, 4, 5, 6}));
    CHECK(conv(P::kPolygon, {0, 1, 2, 0xffff, 3, 4, 5}, false, false) == (V{1, 2, 0, 2, 0xffff, 0, 0xffff, 3, 0, 3, 4, 0, 4, 5, 0}));
    CHECK(conv(P::kTriangles, {0, 1, 2}, false, false) == V{0xdead});

    // Each converted triangle keeps the winding of its source polygon (positive area for a convex CCW one)
    const float px[6] = {0, 2, 3, 2, 0, -1}, py[6] = {0, 0, 1, 2, 2, 1};
    for (bool first : {false, true}) {
        const V t = conv(P::kPolygon, {0, 1, 2, 3, 4, 5}, false, first);
        for (size_t i = 0; i + 2 < t.size(); i += 3) {
            const float a = (px[t[i + 1]] - px[t[i]]) * (py[t[i + 2]] - py[t[i]]) -
                            (px[t[i + 2]] - px[t[i]]) * (py[t[i + 1]] - py[t[i]]);
            CHECK(a > 0);
        }
        const V q = conv(P::kQuads, {0, 1, 3, 4}, false, first);
        const V s = conv(P::kQuadStrip, {0, 1, 5, 2, 4, 3}, false, first);
        for (const V* w : {&q, &s})
            for (size_t i = 0; i + 2 < w->size(); i += 3) {
                const V& u = *w;
                const float a = (px[u[i + 1]] - px[u[i]]) * (py[u[i + 2]] - py[u[i]]) -
                                (px[u[i + 2]] - px[u[i]]) * (py[u[i + 1]] - py[u[i]]);
                CHECK(a > 0);
            }
    }

    usr::Vec<uint32_t> ib;
    pm4::Writer o{ib};
    prim::Draw d;
    d.type = 4, d.count = 6, d.instances = 2;
    CHECK(prim::emit(o, d));
    d.index_iova = 0x123456002, d.index_bytes = 2, d.index_size = 100, d.first = 3, d.gs = true;
    CHECK(prim::emit(o, d));
    CHECK_EQ(ib.size(), 12u);
    CHECK_EQ(ib[0], pm4::type7(pm4::kDrawIndxOffset, 3));
    CHECK_EQ(ib[1], 4u | 2u << 6 | 1u << 8);
    CHECK_EQ(ib[2], 2u);
    CHECK_EQ(ib[3], 6u);
    CHECK_EQ(ib[4], pm4::type7(pm4::kDrawIndxOffset, 7));
    CHECK_EQ(ib[5], 4u | 1u << 8 | 1u << 10 | 1u << 16);
    CHECK_EQ(ib[8], 3u);
    CHECK_EQ(ib[9], 0x23456002u);
    CHECK_EQ(ib[10], 0x1u);
    CHECK_EQ(ib[11], 50u);
    d.index_iova += 1;
    CHECK(!prim::emit(o, d));
    d.index_bytes = 3;
    CHECK(!prim::emit(o, d));
    d = prim::Draw{};
    CHECK(!prim::emit(o, d));
}

static void test_vfd() {
    using namespace reg;
    static gpu::pipe::State st;
    st.attrib[0] = {0, 1, abi::PipeFmt::kR32G32B32Float, 12};
    st.attrib[1] = {3, 0, abi::PipeFmt::kR8G8B8A8Uint, 4};
    st.attrib[2] = {5, 2, abi::PipeFmt::kB8G8R8A8Unorm, 0};
    st.nattrib = 3;
    st.vb[0] = {{0x1000, 256}, 8, 0, 0};
    st.vb[1] = {{0x2000, 512}, 24, 0, 0};
    st.vb[2] = {{0x3000, 64}, 4, 2, 0};
    const vfd::Input in[] = {{0, 4, 0x7}, {3, 8, 0xf}, {5, 12, 0xf}, {7, 16, 0xf}};
    vfd::Memory m{0x100000000ull, 0x200000040ull};
    usr::Vec<uint32_t> ib;
    pm4::Writer o{ib};
    CHECK(vfd::emit(o, st, in, 4, m));
    vfd::draw_params(o, 7, 2, true, 0xffff);
    Regs r;
    CHECK(r.parse(ib));
    CHECK_EQ(r.at(kVfdCntl0), 4u | 4u << 8);
    CHECK_EQ(r.at(kVfdFetchInstr), 1u | 12u << 5 | 0x74u << 20 | kFetchUnk30 | kFetchFloat);
    CHECK_EQ(r.at(kVfdFetchInstr + 1), 1u);
    CHECK_EQ(r.at(kVfdFetchInstr + 2), 0u | 4u << 5 | 0x33u << 20 | kFetchUnk30); // integer: no float conversion
    CHECK_EQ(r.at(kVfdFetchInstr + 4), 2u | kFetchInstanced | 0x30u << 20 | uint32_t(fmt::Swap::kWxyz) << 28 | kFetchUnk30 |
                                           kFetchFloat);
    CHECK_EQ(r.at(kVfdFetchInstr + 5), 2u);
    CHECK_EQ(r.at(kVfdFetchInstr + 6), 31u | 112u << 5 | 0x83u << 20 | kFetchUnk30); // current value of location 7
    CHECK_EQ(r.at(kVfdDestCntl), 0x7u | 4u << 4);
    CHECK_EQ(r.at(kVfdDestCntl + 3), 0xfu | 16u << 4);
    CHECK_EQ(r.at(kVfdVertexBuffer + 4), 0x2000u);
    CHECK_EQ(r.at(kVfdVertexBuffer + 5), 1u);
    CHECK_EQ(r.at(kVfdVertexBuffer + 6), 512u);
    CHECK_EQ(r.at(kVfdVertexBuffer + 7), 24u);
    CHECK_EQ(r.at(kVfdVertexBuffer + 4 * 5), 0u); // unbound: size 0
    CHECK_EQ(r.at(kVfdVertexBuffer + 4 * 5 + 2), 0u);
    CHECK_EQ(r.at(kVfdVertexBuffer + 4 * 31), 0x40u);
    CHECK_EQ(r.at(kVfdVertexBuffer + 4 * 31 + 3), 0u);
    CHECK_EQ(r.at(kVfdIndexOffset), 7u);
    CHECK_EQ(r.at(kVfdInstanceStartOffset), 2u);
    CHECK_EQ(r.at(kPcRestartIndex), 0xffffu);
    // Formats the fetch cannot read, offsets past the field
    st.attrib[0].fmt = abi::PipeFmt::kBc1Unorm;
    CHECK(!vfd::emit(o, st, in, 1, m));
    st.attrib[0].fmt = abi::PipeFmt::kR32Float, st.attrib[0].offset = 4096;
    CHECK(!vfd::emit(o, st, in, 1, m));
    m.values_iova = 0;
    CHECK(!vfd::emit(o, st, in + 3, 1, m));
}

// ---- 2D engine ----

static void test_blit() {
    using namespace reg;
    using P = abi::PipeFmt;
    auto f = [](float v) { return __builtin_bit_cast(uint32_t, v); };
    const ChipInfo* a740 = find_chip(0x43050a01);
    CHECK(a740);
    if (!a740) return;
    usr::Vec<uint32_t> ib;
    pm4::Writer o{ib};
    blit::begin(o, *a740);
    layout::Layout c;
    layout::Desc ld;
    ld.width = 128, ld.height = 64, ld.layers = 2;
    CHECK(layout::compute(ld, c));
    rt::Surface s{&c, 0x10000000, P::kR8G8B8A8Srgb, 0, 0, 2};
    const uint32_t col[4] = {f(0.5f), f(1.5f), f(-1.0f), f(0.25f)};
    CHECK(blit::clear(o, s, {8, 4, 16, 8}, col, 0));
    blit::end(o);
    Regs r;
    CHECK(r.parse(ib));
    CHECK(r.ops.size() >= 2 && std::count(r.ops.begin(), r.ops.end(), uint32_t(pm4::kBlit)) == 2);
    CHECK_EQ(r.at(kGrasA2dDestTl), 8u | 4u << 16);
    CHECK_EQ(r.at(kGrasA2dDestBr), 23u | 11u << 16);
    CHECK_EQ(r.at(kRbA2dClearColor), 188u); // sRGB of 0.5
    CHECK_EQ(r.at(kRbA2dClearColor + 1), 255u);
    CHECK_EQ(r.at(kRbA2dClearColor + 2), 0u);
    CHECK_EQ(r.at(kRbA2dClearColor + 3), 64u); // alpha stays linear
    CHECK_EQ(r.at(kRbA2dBltCntl), kA2dSolidColor | 0x30u << 8 | 0xfu << 20 | kR2dUnorm8Srgb << 24);
    CHECK_EQ(r.at(kSpA2dOutputInfo), 0x30u << 3 | kA2dOutSrgb | 0xfu << 12);
    CHECK_EQ(r.at(kRbA2dDestBufferInfo), 0x30u | 3u << 8 | kA2dBufFlags | kA2dBufSrgb);
    CHECK_EQ(r.at(kRbA2dDestBufferBase), uint32_t(0x10000000 + c.surface_offset(0, 1)));
    CHECK_EQ(r.at(kRbA2dDestFlagBufferBase), uint32_t(0x10000000 + c.meta_offset(0, 1)));
    CHECK_EQ(r.at(kRbA2dDestBufferPitch), c.levels[0].pitch >> 6);
    CHECK_EQ(r.at(kRbCcuCacheCntl), 0x180000u << 11);

    // Integer formats clamp to their channel size, half floats convert
    layout::Layout ci;
    ld = layout::Desc{};
    ld.width = ld.height = 32, ld.cpp = 8;
    CHECK(layout::compute(ld, ci));
    const uint32_t iv[4] = {70000, uint32_t(-5), 3, 0x12345};
    usr::Vec<uint32_t> v2;
    pm4::Writer o2{v2};
    CHECK(blit::clear(o2, {&ci, 0x20000000, P::kR16G16B16A16Uint, 0, 0, 1}, {0, 0, 32, 32}, iv, 0));
    Regs r2;
    CHECK(r2.parse(v2));
    CHECK_EQ(r2.at(kRbA2dClearColor), 0xffffu);
    CHECK_EQ(r2.at(kRbA2dClearColor + 1), 0xffffu);
    CHECK_EQ(r2.at(kRbA2dClearColor + 3), 0xffffu);
    CHECK_EQ(r2.at(kRbA2dBltCntl) >> 24 & 7u, kR2dInt16);
    CHECK_EQ(r2.at(kSpA2dOutputInfo) >> 1 & 3u, kA2dOutUint);
    usr::Vec<uint32_t> v3;
    pm4::Writer o3{v3};
    const uint32_t hv[4] = {f(1.0f), f(-2.0f), 0, 0};
    CHECK(blit::clear(o3, {&ci, 0x20000000, P::kR16G16B16A16Float, 0, 0, 1}, {0, 0, 1, 1}, hv, 0));
    Regs r3;
    CHECK(r3.parse(v3));
    CHECK_EQ(r3.at(kRbA2dClearColor), 0x3c00u);
    CHECK_EQ(r3.at(kRbA2dClearColor + 1), 0xc000u);

    // Z24S8: depth only keeps the stencil through blending
    layout::Layout z;
    ld = layout::Desc{};
    ld.width = ld.height = 64, ld.depth_stencil = true;
    CHECK(layout::compute(ld, z));
    const uint32_t dv[4] = {f(1.0f), 0x7f, 0, 0};
    usr::Vec<uint32_t> v4;
    pm4::Writer o4{v4};
    CHECK(blit::clear(o4, {&z, 0x30000000, P::kZ24UnormS8Uint, 0, 0, 1}, {0, 0, 64, 64}, dv, blit::kAspectDepth));
    Regs r4;
    CHECK(r4.parse(v4));
    CHECK_EQ(r4.at(kRbA2dClearColor), 0xffu);
    CHECK_EQ(r4.at(kRbA2dClearColor + 2), 0xffu);
    CHECK_EQ(r4.at(kRbA2dClearColor + 3), 0x7fu);
    CHECK_EQ(r4.at(kRbA2dPixelCntl), kA2dPixelBlend | 1u << kA2dColorSrcShift | 1u << kA2dAlphaDstShift);
    CHECK_EQ(r4.at(kRbA2dDestBufferInfo) & 0xffu, 0x91u);
    CHECK_EQ(r4.at(kRbA2dBltCntl) >> 8 & 0xffu, 0xa0u);
    CHECK(!blit::clear(o4, {&z, 0x30000000, P::kZ24UnormS8Uint, 0, 0, 1}, {0, 0, 64, 64}, dv, 0));
    CHECK(!blit::clear(o4, {&z, 0x30000000, P::kZ24UnormS8Uint, 0, 0, 1}, {0, 0, 65, 64}, dv, blit::kAspectDepth));
    CHECK(!blit::clear(o4, {&z, 0x30000000, P::kZ24UnormS8Uint, 0, 0, 2}, {0, 0, 64, 64}, dv, blit::kAspectDepth));
    CHECK(!blit::clear(o4, {&z, 0x30000000, P::kBc1Unorm, 0, 0, 1}, {0, 0, 4, 4}, dv, 0));

    // Colour write masks: all channels of the format, RGB or A alone kept through blending
    uint32_t wr = 0;
    CHECK(blit::clear_channels(P::kB5G6R5Unorm, 0x7, wr) && wr == 0x7);
    CHECK(blit::clear_channels(P::kR8Unorm, 0x9, wr) && wr == 0x1);
    CHECK(blit::clear_channels(P::kR8G8Unorm, 0xc, wr) && wr == 0);
    CHECK(!blit::clear_channels(P::kR8G8Unorm, 0x1, wr));
    CHECK(!blit::clear_channels(P::kR8G8B8A8Unorm, 0x3, wr));
    CHECK(!blit::clear_channels(P::kR8G8B8A8Uint, 0x7, wr));
    CHECK(blit::clear_channels(P::kR8G8B8A8Unorm, 0x8, wr) && wr == 0x8);
    usr::Vec<uint32_t> vm;
    pm4::Writer om{vm};
    CHECK(blit::clear(om, {&z, 0x20000000, P::kR8G8B8A8Unorm, 0, 0, 1}, {0, 0, 1, 1}, dv, 0, 0x8));
    Regs rm;
    CHECK(rm.parse(vm));
    CHECK_EQ(rm.at(kRbA2dPixelCntl), kA2dPixelBlend | 1u << kA2dColorDstShift | 1u << kA2dAlphaSrcShift);
    CHECK(blit::clear(om, {&z, 0x20000000, P::kR8G8B8A8Unorm, 0, 0, 1}, {0, 0, 1, 1}, dv, 0, 0));
    CHECK(!blit::clear(om, {&z, 0x20000000, P::kR8G8B8A8Unorm, 0, 0, 1}, {0, 0, 1, 1}, dv, 0, 0x6));

    // Copies: the widest common alignment, rows of at most 16384 blocks from 64 byte aligned bases
    usr::Vec<uint32_t> v5;
    pm4::Writer o5{v5};
    CHECK(blit::copy(o5, 0x40000010, 0x50000020, 16 * 20000));
    Regs r5;
    CHECK(r5.parse(v5));
    CHECK_EQ(std::count(r5.ops.begin(), r5.ops.end(), uint32_t(pm4::kBlit)), 2);
    CHECK_EQ(r5.at(kRbA2dBltCntl) >> 8 & 0xffu, 0x83u);
    std::vector<uint32_t> xmax, dtl;
    for (auto& e : r5.w) {
        if (e.first == kGrasA2dSrcXmin + 1) xmax.push_back(e.second >> 8);
        if (e.first == kGrasA2dDestTl) dtl.push_back(e.second);
    }
    CHECK(xmax.size() == 2 && dtl.size() == 2);
    if (xmax.size() == 2 && dtl.size() == 2) {
        // First row: the source starts at block 2 of its 64 byte base, so 16382 blocks fit
        CHECK_EQ(xmax[0], 2u + 16382u - 1);
        CHECK_EQ(dtl[0], 1u);
        CHECK_EQ(xmax[1], (0x50000020u + 16382u * 16) % 64 / 16 + (20000u - 16382u) - 1);
    }
    usr::Vec<uint32_t> v6;
    pm4::Writer o6{v6};
    CHECK(blit::copy(o6, 0x40000001, 0x50000000, 100));
    Regs r6;
    CHECK(r6.parse(v6));
    CHECK_EQ(r6.at(kRbA2dBltCntl) >> 8 & 0xffu, 0x03u);
    CHECK_EQ(r6.at(kGrasA2dDestBr), 100u);
    CHECK_EQ(r6.at(kTpl1A2dSrcTextureSize), 100u | 1u << 15);

    // Scaled blits: mirroring, filter, MSAA resolve, sRGB sources
    layout::Layout bs, bd, bm;
    ld = layout::Desc{};
    ld.width = 64, ld.height = 32;
    CHECK(layout::compute(ld, bs));
    ld.width = 128, ld.height = 64;
    CHECK(layout::compute(ld, bd));
    ld.width = 64, ld.height = 32, ld.samples = 4;
    CHECK(layout::compute(ld, bm));
    blit::Blit bb;
    bb.src[0] = 64, bb.src[1] = 0, bb.src[2] = 0, bb.src[3] = 32; // x mirrored
    bb.dst[0] = 0, bb.dst[1] = 0, bb.dst[2] = 128, bb.dst[3] = 64;
    bb.linear = true;
    usr::Vec<uint32_t> v7;
    pm4::Writer o7{v7};
    CHECK(blit::blit(o7, {&bd, 0x60000000, P::kR8G8B8A8Unorm, 0, 0, 1}, {&bs, 0x70000000, P::kR8G8B8A8Srgb, 0, 0, 1}, bb));
    Regs r7;
    CHECK(r7.parse(v7));
    CHECK_EQ(r7.at(kRbA2dBltCntl) & 7u, kA2dHflip);
    CHECK_EQ(r7.at(kRbA2dBltCntl) & kA2dSolidColor, 0u);
    CHECK_EQ(r7.at(kGrasA2dSrcXmin), 0u);
    CHECK_EQ(r7.at(kGrasA2dSrcXmin + 1), 63u << 8);
    CHECK_EQ(r7.at(kGrasA2dSrcXmin + 3), 31u << 8);
    CHECK_EQ(r7.at(kGrasA2dDestBr), 127u | 63u << 16);
    const uint32_t si7 = r7.at(kTpl1A2dSrcTextureInfo);
    CHECK(si7 & kA2dSrcFilter);
    CHECK(si7 & kA2dBufSrgb);
    CHECK(si7 & kA2dBufFlags);
    CHECK_EQ(si7 >> 8 & 3u, 3u);
    CHECK_EQ(r7.at(kTpl1A2dSrcTextureSize), 64u | 32u << 15);
    CHECK_EQ(r7.at(kTpl1A2dSrcTexturePitch), bs.levels[0].pitch << 3);
    CHECK_EQ(r7.at(kTpl1A2dSrcTextureFlagBase), uint32_t(0x70000000 + bs.meta_offset(0, 0)));
    CHECK_EQ(r7.at(kRbA2dDestBufferBase), 0x60000000u + uint32_t(bd.surface_offset(0, 0)));
    // Resolve: averaging for colour, sample count of the source
    bb = blit::Blit{};
    bb.src[2] = bb.dst[2] = 64, bb.src[3] = bb.dst[3] = 32;
    usr::Vec<uint32_t> v8;
    pm4::Writer o8{v8};
    CHECK(blit::blit(o8, {&bs, 0x60000000, P::kR8G8B8A8Unorm, 0, 0, 1}, {&bm, 0x70000000, P::kR8G8B8A8Unorm, 0, 0, 1}, bb));
    Regs r8;
    CHECK(r8.parse(v8));
    CHECK_EQ(r8.at(kTpl1A2dSrcTextureInfo) >> kA2dSrcSamplesShift & 3u, 2u);
    CHECK(r8.at(kTpl1A2dSrcTextureInfo) & kA2dSrcSamplesAverage);
    CHECK_EQ(r8.at(kRbA2dBltCntl) & 7u, kA2dRotate0);
    // Rejected: integer to normalized, linear integer filtering, out of bounds, layer count mismatch
    CHECK(!blit::blit(o8, {&bs, 0x60000000, P::kR8G8B8A8Unorm, 0, 0, 1}, {&bs, 0x70000000, P::kR8G8B8A8Uint, 0, 0, 1}, bb));
    bb.linear = true;
    CHECK(!blit::blit(o8, {&bs, 0x60000000, P::kR8G8B8A8Uint, 0, 0, 1}, {&bs, 0x70000000, P::kR8G8B8A8Uint, 0, 0, 1}, bb));
    bb.linear = false, bb.src[2] = 65;
    CHECK(!blit::blit(o8, {&bs, 0x60000000, P::kR8G8B8A8Unorm, 0, 0, 1}, {&bs, 0x70000000, P::kR8G8B8A8Unorm, 0, 0, 1}, bb));
    bb.src[2] = 64;
    CHECK(!blit::blit(o8, {&bs, 0x60000000, P::kR8G8B8A8Unorm, 0, 0, 1}, {&bs, 0x70000000, P::kR8G8B8A8Unorm, 0, 0, 2}, bb));
    // Scissor and channel mask
    const blit::Rect sc{4, 4, 8, 8};
    bb.scissor = &sc, bb.mask = 0x7;
    usr::Vec<uint32_t> v9;
    pm4::Writer o9{v9};
    CHECK(blit::blit(o9, {&bs, 0x60000000, P::kR8G8B8A8Unorm, 0, 0, 1}, {&bs, 0x70000000, P::kR8G8B8A8Unorm, 0, 0, 1}, bb));
    Regs r9;
    CHECK(r9.parse(v9));
    CHECK_EQ(r9.at(kGrasA2dScissorTl), 4u | 4u << 16);
    CHECK_EQ(r9.at(kGrasA2dScissorBr), 11u | 11u << 16);
    CHECK_EQ(r9.at(kRbA2dBltCntl) & (kA2dScissor | 0xfu << kA2dMaskShift), kA2dScissor | 0x7u << kA2dMaskShift);

    // Block views of compressed levels for copies
    {
        layout::Desc cd;
        cd.width = 30, cd.height = 22, cd.levels = 3, cd.cpp = 16, cd.block_w = cd.block_h = 4, cd.ubwc = false;
        layout::Layout cl, cv;
        CHECK(layout::compute(cd, cl));
        CHECK(layout::block_view(cl, 1, 4, 4, cv));
        CHECK(cv.levels.size() == 1 && cv.width == 4 && cv.height == 3 && cv.cpp == 16);
        CHECK_EQ(cv.surface_offset(0, 0), cl.surface_offset(1, 0));
        CHECK_EQ(cv.levels[0].pitch, cl.levels[1].pitch);
        CHECK(!layout::block_view(cl, 3, 4, 4, cv));
    }

    // Z24S8: as R8G8B8A8, the UBWC variant on compressed sides, stencil selected by the mask
    layout::Layout zt, zl;
    layout::Desc zd;
    zd.width = zd.height = 64, zd.depth_stencil = true;
    CHECK(layout::compute(zd, zt) && zt.levels[0].ubwc);
    zd.tile = layout::Tile::kLinear, zd.ubwc = false;
    CHECK(layout::compute(zd, zl));
    bb = blit::Blit{};
    bb.src[2] = bb.dst[2] = 64, bb.src[3] = bb.dst[3] = 64, bb.mask = 0x8;
    usr::Vec<uint32_t> v10;
    pm4::Writer o10{v10};
    CHECK(blit::blit(o10, {&zt, 0x60000000, P::kZ24UnormS8Uint, 0, 0, 1}, {&zl, 0x70000000, P::kZ24UnormS8Uint, 0, 0, 1}, bb));
    Regs r10;
    CHECK(r10.parse(v10));
    CHECK_EQ(r10.at(kRbA2dBltCntl) >> kA2dFormatShift & 0xffu, 0x91u);
    CHECK_EQ(r10.at(kRbA2dBltCntl) >> kA2dMaskShift & 0xfu, 0x8u);
    CHECK(r10.at(kRbA2dBltCntl) & kA2dSrcYuv);
    CHECK_EQ(r10.at(kRbA2dBltCntl) >> kA2dIfmtShift & 7u, uint32_t(kR2dInt8));
    CHECK_EQ(r10.at(kRbA2dDestBufferInfo) & 0xffu, 0x91u);
    CHECK_EQ(r10.at(kTpl1A2dSrcTextureInfo) & 0xffu, 0x30u);
    usr::Vec<uint32_t> v11;
    pm4::Writer o11{v11};
    CHECK(blit::blit(o11, {&zl, 0x60000000, P::kZ24UnormS8Uint, 0, 0, 1}, {&zt, 0x70000000, P::kZ24UnormS8Uint, 0, 0, 1}, bb));
    Regs r11;
    CHECK(r11.parse(v11));
    CHECK_EQ(r11.at(kRbA2dBltCntl) >> kA2dFormatShift & 0xffu, 0x30u);
    CHECK(!(r11.at(kRbA2dBltCntl) & kA2dSrcYuv));
    CHECK_EQ(r11.at(kTpl1A2dSrcTextureInfo) & 0xffu, 0x91u);
    bb.linear = true;
    CHECK(!blit::blit(o11, {&zl, 0x60000000, P::kZ24UnormS8Uint, 0, 0, 1}, {&zt, 0x70000000, P::kZ24UnormS8Uint, 0, 0, 1}, bb));
    // Stencil bytes to and from Z24S8 as A8_UNORM
    layout::Layout s8l;
    layout::Desc s8d;
    s8d.width = s8d.height = 64, s8d.cpp = 1, s8d.tile = layout::Tile::kLinear, s8d.ubwc = false, s8d.pitch = 128;
    CHECK(layout::compute(s8d, s8l));
    bb.linear = false, bb.mask = 0x8;
    usr::Vec<uint32_t> v12;
    pm4::Writer o12{v12};
    CHECK(blit::blit(o12, {&zt, 0x60000000, P::kZ24UnormS8Uint, 0, 0, 1}, {&s8l, 0x70000000, P::kS8Uint, 0, 0, 1}, bb));
    Regs r12;
    CHECK(r12.parse(v12));
    CHECK_EQ(r12.at(kTpl1A2dSrcTextureInfo) & 0xffu, 0x02u);
    CHECK_EQ(r12.at(kRbA2dBltCntl) >> kA2dFormatShift & 0xffu, 0x91u);
    bb.mask = 0xf;
    usr::Vec<uint32_t> v13;
    pm4::Writer o13{v13};
    CHECK(blit::blit(o13, {&s8l, 0x70000000, P::kS8Uint, 0, 0, 1}, {&zt, 0x60000000, P::kZ24UnormS8Uint, 0, 0, 1}, bb));
    Regs r13;
    CHECK(r13.parse(v13));
    CHECK_EQ(r13.at(kRbA2dBltCntl) >> kA2dFormatShift & 0xffu, 0x02u);
    CHECK_EQ(r13.at(kRbA2dBltCntl) >> kA2dIfmtShift & 7u, uint32_t(kR2dUnorm8));
    CHECK_EQ(r13.at(kTpl1A2dSrcTextureInfo) & 0xffu, 0x91u);
    CHECK_EQ(r13.at(kRbA2dDestBufferInfo) & 0xffu, 0x02u);
    // S8 to S8 stays an integer copy; S8 and Z32F do not pair
    CHECK(!blit::blit(o13, {&s8l, 0x70000000, P::kS8Uint, 0, 0, 1}, {&zt, 0x60000000, P::kZ32Float, 0, 0, 1}, bb));
}

static void test_tex() {
    usr::Vec<uint32_t> ib;
    pm4::Writer o{ib};
    CHECK(tex::emit(o, tex::Stage::kFs, 0x1000040, 3, 0x2000010, 2));
    Regs r;
    CHECK(r.parse(ib));
    CHECK_EQ(r.at(0xa9e0), 0x2000010u);
    CHECK_EQ(r.at(0xa9e4), 0x1000040u);
    CHECK_EQ(r.at(0xa9a7), 3u);
    CHECK(r.ops.size() == 2 && r.ops[0] == pm4::kLoadState6Frag);
    const uint32_t ls_samp = pm4::load_state6(0, pm4::kStShader, pm4::kSsIndirect, pm4::kSbFsTex, 2);
    const uint32_t ls_tex = pm4::load_state6(0, pm4::kStConstants, pm4::kSsIndirect, pm4::kSbFsTex, 3);
    CHECK(std::find(ib.data(), ib.data() + ib.size(), ls_samp) != ib.data() + ib.size());
    CHECK(std::find(ib.data(), ib.data() + ib.size(), ls_tex) != ib.data() + ib.size());
    usr::Vec<uint32_t> v2;
    pm4::Writer o2{v2};
    CHECK(tex::emit(o2, tex::Stage::kVs, 0, 0, 0, 0));
    Regs r2;
    CHECK(r2.parse(v2));
    CHECK(r2.ops.empty());
    CHECK_EQ(r2.at(0xa822), 0u);
    CHECK(tex::emit(o2, tex::Stage::kGs, 0x40, 1, 0x10, 1));
    Regs r3;
    CHECK(r3.parse(v2));
    CHECK(r3.ops.size() == 2 && r3.ops[0] == pm4::kLoadState6Geom);
    CHECK(!tex::emit(o2, tex::Stage::kCs, 0x40, 1, 0, 0));    // textures need a sampler
    CHECK(!tex::emit(o2, tex::Stage::kCs, 0x20, 1, 0x10, 1)); // texture table alignment
    CHECK(!tex::emit(o2, tex::Stage::kCs, 0x40, 256, 0x10, 1));
}

static void test_mem() {
    Model m;
    g_model = &m;
    uint32_t flushes = 0;
    static uint32_t* s_flushes;
    s_flushes = &flushes;
    m.p.smmu_tlb_flush = [](void*, SmmuContext c, uint32_t asid) {
        if (c == SmmuContext::kGpu && asid == 3) ++*s_flushes;
    };
    {
        mmu::PageTable pt;
        CHECK(pt.init(m.p));
        DmaBuf vram{};
        CHECK(m.phys.alloc(4u << 20, vram));
        mem::Space sp;
        CHECK(!sp.init(m.p, pt, 3, vram.pa + 1, 4u << 20, 64u << 20));
        CHECK(sp.init(m.p, pt, 3, vram.pa, 4u << 20, 64u << 20));
        CHECK_EQ(walk(m.phys, pt.root_pa(), 48, mem::Space::iova(0x123456)), vram.pa + 0x123456);
        CHECK_EQ(walk(m.phys, pt.root_pa(), 48, mem::Space::iova(4u << 20)), ~0ull); // guard page
        uint64_t off = 0, size = 0;
        uint8_t* cpu = nullptr;
        CHECK(sp.take(5000, off, cpu, size));
        CHECK(off > (4u << 20) && size == 8192 && cpu);
        CHECK(m.phys.cpu(walk(m.phys, pt.root_pa(), 48, mem::Space::iova(off + 4100))) == cpu + 4100);
        CHECK(sp.cpu(off + 100, 8000) == cpu + 100);
        CHECK(!sp.cpu(off + 100, 8100));
        uint64_t off2 = 0, size2 = 0;
        uint8_t* cpu2 = nullptr;
        CHECK(sp.take(2u << 20, off2, cpu2, size2));
        CHECK_EQ(off2 % (2u << 20), 0u);
        uint64_t d = 0;
        CHECK(m.phys.cpu(pt.translate(mem::Space::iova(off2) + 0x1ff000, &d)) == cpu2 + 0x1ff000);
        CHECK_EQ(d & 3, 1u); // one block
        CHECK(!sp.take(65u << 20, off, cpu, size));
        // Shared buffers only with IO-coherent accesses
        const uint64_t bus[3] = {0x900000000ull, 0x900010000ull, 0x900004000ull};
        uint8_t host[3 * 4096];
        uint64_t moff = 0;
        CHECK(!sp.map(bus, 3, 4096, host, moff));
        m.p.dma_coherent = true;
        CHECK(!sp.map(bus, 3, 2048, host, moff));
        CHECK(sp.map(bus, 3, 4096, host, moff));
        CHECK_EQ(pt.translate(mem::Space::iova(moff + 4096 + 12), &d), 0x900010000ull + 12);
        CHECK_EQ(pt.translate(mem::Space::iova(moff + 8192)), 0x900004000ull);
        CHECK(sp.cpu(moff + 8192, 4096) == host + 8192);
        CHECK_EQ(sp.mappings(), 3u);
        // give only frees take memory, unmap only shared buffers
        CHECK_EQ(sp.give(moff), 0u);
        sp.unmap(off);
        CHECK_EQ(sp.mappings(), 3u);
        const uint32_t f0 = flushes;
        sp.unmap(moff);
        CHECK_EQ(pt.translate(mem::Space::iova(moff)), ~0ull);
        CHECK_EQ(flushes, f0 + 1);
        const size_t live = m.phys.live;
        CHECK_EQ(sp.give(off), 8192u);
        CHECK_EQ(m.phys.live, live - 1);
        CHECK_EQ(pt.translate(mem::Space::iova(off)), ~0ull);
        // Freed space is handed out again
        uint64_t off3 = 0;
        CHECK(sp.take(4096, off3, cpu, size));
        CHECK_EQ(off3, off);
        sp.release();
        CHECK_EQ(pt.translate(mem::Space::iova(0)), ~0ull);
        CHECK_EQ(sp.mappings(), 0u);
        m.phys.free(vram);
    }
    CHECK_EQ(m.phys.live, 0u);
}

static void test_prog() {
    using namespace reg;
    const ChipInfo* a730 = find_chip(0x07030001);
    const ChipInfo* a750 = find_chip(0x43051401);
    CHECK(a730 && a750);
    if (!a730 || !a750) return;
    prog::Vs vs;
    vs.prog.iova = 0x10000, vs.prog.instrlen = 1, vs.prog.full_regs = 3, vs.prog.constlen = 8;
    const prog::VsOutput out[2] = {{5, 4, 0xf}, {9, 12, 0x3}}; // slot 9 is not read
    vs.outputs = out, vs.noutputs = 2, vs.position = 8, vs.vertex_id = 0;
    prog::Fs fs;
    fs.prog.iova = 0x20000, fs.prog.instrlen = 2, fs.prog.full_regs = 2, fs.prog.constlen = 4;
    const prog::FsInput in[2] = {{5, 0, 0xf, false, false}, {6, 4, 0x3, true, false}}; // slot 6 is not written
    fs.inputs = in, fs.ninputs = 2, fs.total_in = 6;
    fs.ij_persp_pixel = 0, fs.color[0] = 4;
    prog::Options opt;
    opt.targets = 0x1;
    usr::Vec<uint32_t> ib;
    pm4::Writer o{ib};
    CHECK(prog::emit(o, *a750, vs, fs, opt));
    Regs r;
    CHECK(r.parse(ib));
    // Slot 5 at location 0, slot 6 reserves 4 and 5, the position follows at 6
    CHECK_EQ(r.at(kSpVsOutputCntl), 2u);
    CHECK_EQ(r.at(kSpVsOutput), 4u | 0xfu << 8 | (8u | 0xfu << 8) << 16);
    CHECK_EQ(r.at(kSpVsVpcDest), 0u | 6u << 8);
    CHECK_EQ(r.at(kVpcVsCntl), 10u | 6u << 8 | 0xffu << 16);
    CHECK_EQ(r.at(kPcVsCntl), 10u);
    CHECK_EQ(r.at(kVpcVaryingLmTransferCntl), ~0x3ffu);
    CHECK_EQ(r.at(kVpcVaryingLmTransferCntl + 1), ~0u);
    CHECK_EQ(r.at(kVpcVaryingInterpMode), kInterpFlat << 8 | kInterpFlat << 10);
    CHECK_EQ(r.at(kVpcPsCntl), 6u | 0xffu << 8 | 1u << 16 | 0xffu << 24);
    CHECK_EQ(r.at(kVfdCntl1), 0u | 0xfcu << 8 | 0xfcu << 16 | 0xfcu << 24);
    CHECK_EQ(r.at(kSpVsCntl0), 3u << 7 | kVsCntl0MergedRegs);
    CHECK_EQ(r.at(kSpVsBase), 0x10000u);
    CHECK_EQ(r.at(kSpPsBase), 0x20000u);
    CHECK_EQ(r.at(kSpVsConstConfig), 2u | kConstConfigEnabled);
    CHECK_EQ(r.at(kSpPsConstConfig), 1u | kConstConfigEnabled);
    CHECK_EQ(r.at(kSpPsCntl0) & (kPsCntl0Varying | kXsCntl0MergedRegs), kPsCntl0Varying | kXsCntl0MergedRegs);
    CHECK_EQ(r.at(kSpPsCntl1) & 0xffu, 2u);
    CHECK_EQ(r.at(kSpRegProgId0 + 1), 0u | 0xfcu << 8 | 0xfcu << 16 | 0xfcu << 24);
    CHECK_EQ(r.at(kGrasClInterpCntl), kIjPerspPixel);
    CHECK_EQ(r.at(kRbInterpCntl), kIjPerspPixel | kRbInterpEnable);
    CHECK_EQ(r.at(kSpPsOutput), 4u);
    CHECK_EQ(r.at(kSpPsOutput + 1), 0xdeadbeefu);
    CHECK_EQ(r.at(kRbPsMrtCntl), 1u);
    CHECK_EQ(r.at(kRbPsOutputMask), 0xfu);
    CHECK_EQ(r.at(kSpPsOutputMask), 0xfu);

    // a730: an odd count of vec4 varyings is padded; fragment coordinates need the linear barycentrics
    fs.total_in = 4, fs.ninputs = 1, fs.frag_coord = 2, fs.coord_mask = 0x3;
    usr::Vec<uint32_t> v2;
    pm4::Writer o2{v2};
    CHECK(prog::emit(o2, *a730, vs, fs, opt));
    Regs r2;
    CHECK(r2.parse(v2));
    CHECK_EQ(r2.at(kVpcPsCntl) & 0xffu, 8u);
    CHECK_EQ(r2.at(kGrasClInterpCntl), kIjPerspPixel | kIjLinearPixel | 3u << kInterpCoordMaskShift);
    CHECK_EQ(r2.at(kSpRegProgId0 + 2), 0xfcu | 0xfcu << 8 | 2u << 16 | 4u << 24);
    CHECK_EQ(r2.at(kSpPsCntl1) & 0xffu, 6u);
    usr::Vec<uint32_t> v3;
    pm4::Writer o3{v3};
    CHECK(prog::emit(o3, *a750, vs, fs, opt));
    Regs r3;
    CHECK(r3.parse(v3));
    CHECK_EQ(r3.at(kVpcPsCntl) & 0xffu, 4u);
    CHECK_EQ(r3.at(kGrasClInterpCntl), kIjPerspPixel | 3u << kInterpCoordMaskShift);

    // Point sprites, point size, clip distances and dual source blending
    const prog::FsInput pc[1] = {{7, 0, 0x3, false, true}};
    fs.inputs = pc, fs.ninputs = 1, fs.total_in = 2, fs.frag_coord = prog::kNoReg, fs.coord_mask = 0;
    fs.dual_src = true, fs.color[1] = 8;
    vs.point_size = 9, vs.clip0 = 10, vs.clip_mask = 0x3, vs.cull_mask = 0x4;
    opt.point_sprite = true, opt.sprite_lower_left = true, opt.clip_planes = 0x1;
    usr::Vec<uint32_t> v4;
    pm4::Writer o4{v4};
    CHECK(prog::emit(o4, *a750, vs, fs, opt));
    Regs r4;
    CHECK(r4.parse(v4));
    CHECK_EQ(r4.at(kVpcVaryingReplaceMode), kReplS | kReplOneMinusT << 2);
    // Locations: point coord 0-1, position 2-5, point size 6, clip distances 7-9
    CHECK_EQ(r4.at(kVpcVsCntl), 10u | 2u << 8 | 6u << 16);
    CHECK_EQ(r4.at(kVpcVsClipCullCntl), 0x7u | 7u << 8 | 0xffu << 16);
    CHECK_EQ(r4.at(kGrasClVsClipCullDistance), 0x1u | 0x4u << 8);
    CHECK_EQ(r4.at(kPcVsCntl), 10u | kPcVsCntlPsize | 7u << kPcVsCntlClipShift);
    CHECK_EQ(r4.at(kSpVsOutputCntl), 3u);
    CHECK_EQ(r4.at(kRbPsMrtCntl), 2u);
    CHECK_EQ(r4.at(kRbPsOutputMask), 0xffu);
    CHECK_EQ(r4.at(kRbPsOutputCntl), kRbPsOutputDualColor);
    // Invalid programs
    vs.prog.iova = 0x10040;
    CHECK(!prog::emit(o4, *a750, vs, fs, opt));
}

static void test_surf() {
    using P = abi::PipeFmt;
    using T = abi::PipeTexTarget;
    gpu::pipe::Texture t;
    t.fmt = P::kR8G8B8A8Unorm, t.target = T::k2DArray, t.width = 64, t.height = 64, t.depth = 3, t.levels = 2;
    surf::Planes p;
    CHECK(surf::planes(surf::shape(t), p));
    layout::Desc ld;
    ld.width = ld.height = 64, ld.layers = 3, ld.levels = 2;
    layout::Layout ref;
    CHECK(layout::compute(ld, ref));
    CHECK_EQ(p.size, ref.size);
    CHECK(p.main.ubwc && p.stencil_offset == 0);
    // Scanout textures stay linear, storage images without UBWC
    t.use = abi::kTexUseScanout;
    CHECK(surf::planes(surf::shape(t), p));
    CHECK(p.main.levels[0].tile == layout::Tile::kLinear && !p.main.ubwc);
    t.use = abi::kTexUseStorage;
    CHECK(surf::planes(surf::shape(t), p));
    CHECK(p.main.levels[0].tile == layout::Tile::kTiled && !p.main.ubwc);
    t.use = 0;
    // Views: level range and layers
    desc::View v;
    bool sp = true;
    t.base_level = 1, t.first_layer = 1, t.layers = 2;
    CHECK(surf::view(t, v, sp));
    CHECK(!sp && v.base_level == 1 && v.levels == 1 && v.base_layer == 1 && v.layers == 2 && v.type == desc::Type::k2d);
    t.first_layer = 2;
    CHECK(!surf::view(t, v, sp));
    t.first_layer = 0, t.layers = 0, t.base_level = 0, t.max_level = 0;
    CHECK(surf::view(t, v, sp));
    CHECK(v.levels == 1 && v.layers == 3);
    t.swizzle[0] = abi::kPipeSwzB, t.swizzle[3] = abi::kPipeSwz1;
    CHECK(surf::view(t, v, sp));
    CHECK(v.swiz[0] == fmt::kZ && v.swiz[3] == fmt::kOne);

    // Format capabilities
    CHECK_EQ(fmt::caps(P::kR8G8B8A8Unorm), abi::kFmtCapRender | abi::kFmtCapBlend | abi::kFmtCapFilter |
                                              abi::kFmtCapMultisample | abi::kFmtCapTexBuffer | abi::kFmtCapVertex);
    CHECK_EQ(fmt::caps(P::kR32G32B32A32Uint) & (abi::kFmtCapBlend | abi::kFmtCapFilter), 0u);
    CHECK(fmt::caps(P::kR32G32B32A32Uint) & abi::kFmtCapRender);
    CHECK_EQ(fmt::caps(P::kBc1Unorm), uint32_t(abi::kFmtCapFilter));
    CHECK_EQ(fmt::caps(P::kZ32FloatS8X24Uint), abi::kFmtCapRender | abi::kFmtCapFilter | abi::kFmtCapMultisample);
    CHECK(fmt::caps(P::kZ24UnormS8Uint) & abi::kFmtCapFilter);
    CHECK(fmt::caps(P::kS8Uint) & abi::kFmtCapTexture);
    CHECK(fmt::caps(P::kX8B8G8R8Unorm) & abi::kFmtCapTexture); // the screen formats: X, B, G, R as 8_8_8_8 XYZW, alpha one
    CHECK(fmt::info(P::kX8B8G8R8Unorm).tex == 0x30 && fmt::info(P::kX8B8G8R8Unorm).swap == fmt::Swap::kXyzw && fmt::info(P::kX8B8G8R8Unorm).swiz[3] == fmt::kOne);
    CHECK_EQ(fmt::caps(P::kB8G8R8Unorm), uint32_t(abi::kFmtCapVertex)); // 8_8_8 only fetches vertices
    // Screen formats sample only with kFmtCapTexture: no filter or texel buffer bit without it
    for (uint32_t f = 0; f < uint32_t(P::kCount); ++f)
        if (gpu::pipe::fmt_texture_by_caps(P(f)) && !(fmt::caps(P(f)) & abi::kFmtCapTexture))
            CHECK_EQ(fmt::caps(P(f)) & (abi::kFmtCapFilter | abi::kFmtCapTexBuffer), 0u);
    CHECK_EQ(fmt::caps(P::kB2G3R3Unorm) & abi::kFmtCapTexture, 0u);
    CHECK_EQ(fmt::caps(P::kR32G32B32Float) & abi::kFmtCapRender, 0u);

    // Formats UBWC cannot compress stay uncompressed in the tiled layout
    for (P f : {P::kR8Unorm, P::kR32Float, P::kR32Uint, P::kR8G8B8A8Snorm, P::kZ16Unorm, P::kZ32Float, P::kR9G9B9E5Float}) {
        gpu::pipe::Texture u;
        u.fmt = f, u.width = u.height = 64;
        CHECK(surf::planes(surf::shape(u), p));
        CHECK(!p.main.ubwc);
    }
    for (P f : {P::kR8G8Unorm, P::kB8G8R8A8Srgb, P::kR16G16B16A16Float, P::kR32G32B32A32Uint, P::kZ24UnormS8Uint}) {
        gpu::pipe::Texture u;
        u.fmt = f, u.width = u.height = 64;
        CHECK(surf::planes(surf::shape(u), p));
        CHECK(p.main.ubwc);
    }

    // Z32F_S8: depth and a page aligned stencil plane
    gpu::pipe::Texture z;
    z.fmt = P::kZ32FloatS8X24Uint, z.width = 100, z.height = 50;
    CHECK(surf::planes(surf::shape(z), p));
    CHECK(p.stencil_offset && p.stencil_offset % surf::kAlign == 0 && p.stencil_offset >= p.main.size);
    CHECK_EQ(p.size, p.stencil_offset + p.stencil.size);
    CHECK_EQ(p.stencil.cpp, 1u);
    z.stencil = true;
    CHECK(surf::view(z, v, sp));
    CHECK(sp && v.format == P::kS8Uint);
    gpu::pipe::Surface zs;
    zs.fmt = z.fmt, zs.tex_width = 100, zs.tex_height = 50;
    rt::Surface rs;
    CHECK(surf::target(zs, p, 0x100000, true, rs));
    CHECK(rs.iova == 0x100000 + p.stencil_offset && rs.format == P::kS8Uint && rs.layout == &p.stencil);
    CHECK(surf::target(zs, p, 0x100000, false, rs));
    CHECK(rs.iova == 0x100000 && rs.format == P::kZ32Float);
    zs.level = 1;
    CHECK(!surf::target(zs, p, 0x100000, false, rs));

    // Stencil of Z24S8: 8_8_8_8_UINT, swap XYZW
    z.fmt = P::kZ24UnormS8Uint;
    CHECK(surf::planes(surf::shape(z), p));
    CHECK(surf::view(z, v, sp));
    CHECK(!sp && v.z24s8_stencil);
    uint32_t d[desc::kDwords];
    CHECK(desc::image(d, p.main, 0x200000, v));
    CHECK_EQ(d[0] >> 22 & 0xffu, uint32_t(fmt::info(P::kR8G8B8A8Uint).tex));
    CHECK_EQ(d[0] >> 30, 3u);
    z.fmt = P::kZ16Unorm;
    CHECK(!surf::view(z, v, sp));
    // Buffers and unknown formats have no driver layout
    t.target = T::kBuffer;
    CHECK(!surf::planes(surf::shape(t), p));
    t.target = T::k2D, t.fmt = P::kNone;
    CHECK(!surf::planes(surf::shape(t), p));
}

static void test_queue() {
    GpuRig rig;
    Model& m = rig.m;
    const ChipInfo& chip = *find_chip(0x43050a01);
    {
        Gpu g(chip, m.p);
        CHECK(g.init() && g.start());
        Context ctx;
        CHECK(g.create_context(ctx));
        Queue q;
        CHECK(q.init(g, ctx, true));
        CHECK_EQ(q.fence(), 0u);
        CHECK(q.wait_idle(10));
        q.cmd().reg(0x8e05, 0x55);
        const uint64_t t1 = q.fence();
        CHECK_EQ(t1, 1u);
        CHECK(q.passed(t1));
        CHECK_EQ(m.gpu[0x8e05], 0x55u);
        CHECK(q.empty());
        // Work held by WAIT_REG_MEM: its chunk stays in use, scratch moves to a new one
        uint64_t va = 0;
        uint8_t* cpu = nullptr;
        CHECK(q.scratch(Queue::kChunkBytes - 4096, 64, va, cpu));
        q.cmd().pkt(pm4::kWaitRegMem, 6);
        for (uint32_t w : {uint32_t(pm4::kWaitEq), 0x8e01u, 0u, 1u, 1u, 0u}) q.cmd().put(w);
        q.cmd().reg(0x8e02, 0x66);
        const uint64_t t2 = q.fence();
        CHECK_EQ(t2, 2u);
        CHECK(!q.passed(t2) && q.passed(t1));
        CHECK_EQ(m.gpu[0x8e02], 0u);
        const uint32_t n = q.chunks();
        CHECK(q.scratch(Queue::kChunkBytes / 2, 64, va, cpu));
        CHECK_EQ(q.chunks(), n + 1);
        // Another context's submission in between: tokens stay monotonic
        Context other;
        CHECK(g.create_context(other));
        m.gpu[0x8e01] = 1;
        q.cmd().reg(0x8e03, 0x77);
        const uint64_t t3 = q.fence();
        CHECK_EQ(t3, 3u);
        CHECK(q.passed(t2) && q.passed(t3));
        CHECK_EQ(m.gpu[0x8e02], 0x66u);
        CHECK_EQ(m.gpu[0x8e03], 0x77u);
        CHECK(q.wait_idle(10));
        // Retired chunks are reused
        const uint32_t n2 = q.chunks();
        for (uint32_t i = 0; i < 8; ++i) {
            CHECK(q.scratch(Queue::kChunkBytes / 2 + 1, 64, va, cpu));
            q.cmd().reg(0x8e05, i);
            CHECK(q.flush());
        }
        CHECK_EQ(q.chunks(), n2);
        CHECK_EQ(m.gpu[0x8e05], 7u);
        // Scratch larger than a chunk gets its own
        CHECK(q.scratch(3 * Queue::kChunkBytes, 4096, va, cpu));
        CHECK_EQ(va % 4096, 0u);
        CHECK(!q.scratch(16, 3, va, cpu));
        CHECK(q.wait_idle(10));
        q.release();
        g.destroy_context(other);
        g.destroy_context(ctx);
    }
    CHECK_EQ(m.phys.live, 0u);
}

static void test_hooks() {
    using P = abi::PipeFmt;
    GpuRig rig;
    Model& m = rig.m;
    const ChipInfo& chip = *find_chip(0x43050a01);
    DmaBuf vram{};
    CHECK(m.phys.alloc(4u << 20, vram));
    {
        Gpu g(chip, m.p);
        CHECK(g.init() && g.start());
        Driver drv;
        CHECK(drv.init(g, chip, m.p, vram.pa, 4u << 20, 64u << 20));
        fb::FbDev d;
        d.pixels = reinterpret_cast<volatile uint32_t*>(vram.cpu);
        d.vram_bytes = 4u << 20;
        d.sys_limit = 16u << 20;
        drv.hook(d);
        CHECK(d.hw_fence && d.hw_wait_idle && d.pipe_tex_write && d.pipe_clear && d.hw_sys_map);
        CHECK_EQ(d.sys_reach, 64ull << 20);

        // Every submission starts with the static registers of the chip family (a740 list, gen2 adjustments)
        const uint32_t word = 0x12345678;
        CHECK(d.pipe_write(&d, 0x1000, &word, 4));
        d.hw_wait_idle(&d);
        CHECK(!m.cp_bad);
        if (m.cp_bad) std::printf("cp: %s\n", m.cp_error.c_str());
        CHECK_EQ(m.gpu[reg::kSpChickenBits], 0x10001400u); // without EOLM_ENABLE
        CHECK_EQ(m.gpu[reg::kTpl1DbgEcoCntl], 0x13100000u); // linear threshold in blocks
        CHECK_EQ(m.gpu[reg::kTpl1DbgEcoCntl1], 0x00000724u); // no UBWC flag hint on gen2
        CHECK_EQ(m.gpu[reg::kPcUnknown9e24], 0x21585600u);
        CHECK_EQ(m.gpu[reg::kUcheUnknown0e11], 0u);
        for (uint32_t id : {0x07030001u, 0x43050a01u, 0x43050c01u, 0x43051401u}) {
            uint32_t n = 0;
            CHECK(static_regs::list(*find_chip(id), n) && n >= 38);
        }
        ChipInfo unknown = chip;
        unknown.chip_id = 0x43050b00;
        uint32_t un = 1;
        CHECK(!static_regs::list(unknown, un) && un == 0);

        // System memory past the display memory
        uint64_t off = 0;
        uint8_t* cpu = nullptr;
        CHECK(d.hw_sys_take(&d, 10000, off, cpu));
        CHECK(off > (4u << 20) && d.sys_used == 12288);
        CHECK(d.hw_sys_cpu(&d, off + 8, 16) == cpu + 8);
        CHECK(d.hw_sys_cpu(&d, 100, 16) == vram.cpu + 100);
        CHECK(!d.hw_sys_cpu(&d, (4u << 20) - 8, 16));
        d.hw_sys_give(&d, off);
        CHECK_EQ(d.sys_used, 0u);
        // Shader memory: executable, the gpu-srv window is not
        uint64_t co = 0, cs = 0;
        uint8_t* cc = nullptr;
        CHECK(drv.space().take(100, co, cc, cs, true) && cs == 4096);
        CHECK(drv.space().cpu(co, 100) == cc);
        uint64_t desc = 0;
        const uint64_t root = drv.context().pt.root_pa();
        CHECK(walk(m.phys, root, 48, mem::Space::iova(co), &desc) != ~0ull && !(desc & mmu::kDescXn));
        uint64_t so = 0, ss = 0;
        uint8_t* sc = nullptr;
        CHECK(drv.space().take(100, so, sc, ss));
        CHECK(walk(m.phys, root, 48, mem::Space::iova(so), &desc) != ~0ull && (desc & mmu::kDescXn));
        CHECK_EQ(drv.space().give(so), 4096u);
        CHECK_EQ(drv.space().give(co), 4096u);
        CHECK(!d.hw_sys_take(&d, 17u << 20, off, cpu));

        // Writes go through staging memory and the 2D engine, ordered by fences
        const uint8_t data[100] = {1, 2, 3, 4, 5};
        const uint32_t blits0 = m.blits;
        CHECK(d.pipe_write(&d, 0x1003, data, sizeof data));
        const uint64_t t = d.hw_fence(&d);
        CHECK_EQ(m.blits, blits0 + 1);
        CHECK(t != 0);
        CHECK(d.hw_fence_passed(&d, t));
        CHECK(!m.cp_bad);
        CHECK(d.pipe_copy(&d, 0x2000, 0x1000, 0x4000));
        d.hw_wait_idle(&d);
        CHECK(!m.cp_bad);

        // Driver layouts: tiled colour and depth; compressed formats stay linear for now
        gpu::pipe::Texture tx;
        tx.fmt = P::kR8G8B8A8Unorm, tx.width = tx.height = 64, tx.mem = {0x100000, 0};
        surf::Planes pl;
        CHECK(surf::planes(surf::shape(tx), pl));
        CHECK_EQ(d.pipe_tex_size(&d, tx), pl.size);
        tx.mem.size = pl.size;
        gpu::pipe::Texture bc = tx;
        bc.fmt = P::kBc1Unorm;
        CHECK(d.pipe_tex_size(&d, bc) > 0);
        bc.fmt = P::kZ24UnormS8Uint;
        CHECK(d.pipe_tex_size(&d, bc) > 0);
        // Compressed formats tiled, copied as whole blocks; partial blocks only at the level edge
        bc.fmt = P::kBc1Unorm, bc.width = 126, bc.height = 90, bc.levels = 3, bc.mem = {0x380000, 0};
        CHECK(surf::planes(surf::shape(bc), pl));
        CHECK(pl.main.levels[0].tile == layout::Tile::kTiled && !pl.main.levels[0].ubwc);
        bc.mem.size = d.pipe_tex_size(&d, bc);
        CHECK_EQ(bc.mem.size, pl.size);
        std::vector<uint8_t> blocks(8 * 8 * 6, 0xa5);
        d.hw_flush(&d);
        const uint32_t bb0 = m.blits;
        CHECK(d.pipe_tex_write(&d, bc, 0, 0, 120, 84, 6, 6, blocks.data()));
        CHECK(d.pipe_tex_write(&d, bc, 1, 0, 60, 40, 3, 5, blocks.data())); // level 1 is 63x45: edge blocks
        CHECK(d.pipe_tex_read(&d, bc, 0, 0, 4, 4, 8, 8, blocks.data()));
        CHECK_EQ(m.blits, bb0 + 3);
        CHECK(!d.pipe_tex_write(&d, bc, 0, 0, 2, 0, 4, 4, blocks.data()));
        CHECK(!d.pipe_tex_write(&d, bc, 1, 0, 60, 40, 8, 4, blocks.data())); // past the level
        bc.fmt = P::kBc7Unorm, bc.mem.size = d.pipe_tex_size(&d, bc);
        CHECK(d.pipe_tex_write(&d, bc, 2, 0, 28, 20, 3, 2, blocks.data())); // level 2 is 31x22
        CHECK(!m.cp_bad);
        std::vector<uint32_t> px(16 * 8, 0x11223344u);
        CHECK(d.pipe_tex_write(&d, tx, 0, 0, 8, 8, 16, 8, px.data()));
        std::vector<uint32_t> back(16 * 8, 0xffffffffu);
        CHECK(d.pipe_tex_read(&d, tx, 0, 0, 8, 8, 16, 8, back.data()));
        CHECK(!m.cp_bad);
        CHECK(!d.pipe_tex_write(&d, tx, 0, 0, 60, 60, 8, 8, px.data())); // outside the level
        // Z32F_S8 uploads into both planes
        gpu::pipe::Texture zt;
        zt.fmt = P::kZ32FloatS8X24Uint, zt.width = 32, zt.height = 16, zt.mem = {0x200000, 0};
        CHECK(d.pipe_tex_size(&d, zt) > 0);
        std::vector<uint8_t> zd(8 * 4 * 4, 0x5a);
        const uint32_t b0 = m.blits;
        CHECK(d.pipe_tex_write(&d, zt, 0, 0, 0, 0, 4, 4, zd.data()));
        d.hw_flush(&d);
        CHECK_EQ(m.blits, b0 + 2);

        // Clears of the bound targets; masked ones are refused with a reason
        gpu::pipe::State st;
        st.ncolor = 1;
        st.color[0].fmt = P::kR8G8B8A8Unorm, st.color[0].mem = tx.mem, st.color[0].tex_width = 64;
        st.color[0].tex_height = 64, st.color[0].width = 64, st.color[0].height = 64;
        st.zs.fmt = P::kZ32FloatS8X24Uint, st.zs.mem = zt.mem, st.zs.tex_width = 32, st.zs.tex_height = 16;
        st.ds.depth_write = true;
        gpu::pipe::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil;
        c.color[0] = 1.0f, c.depth = 0.5f, c.stencil = 3;
        const uint32_t b1 = m.blits;
        CHECK(d.pipe_clear(&d, st, c));
        d.hw_flush(&d);
        CHECK_EQ(m.blits, b1 + 3); // colour, depth plane, stencil plane
        st.blend[0].color_mask = 0x7; // keeps alpha through blending
        CHECK(d.pipe_clear(&d, st, c));
        st.blend[0].color_mask = 0x5;
        CHECK(!d.pipe_clear(&d, st, c));
        CHECK(d.pipe_reason && std::strstr(d.pipe_reason, "mask"));
        // A refusal after the colour clear was recorded leaves nothing behind
        st.blend[0].color_mask = 0xf, st.ds.front.writemask = 0x0f;
        d.hw_flush(&d);
        const size_t mk = drv.queue().mark();
        CHECK(!d.pipe_clear(&d, st, c));
        CHECK_EQ(drv.queue().mark(), mk);
        CHECK(drv.queue().empty());
        st.blend[0].color_mask = 0x7;
        c.mask |= abi::kPipeClearNoMasks;
        CHECK(d.pipe_clear(&d, st, c));
        st.scissor_en = true, st.scissor = {100, 100, 4, 4}; // outside: nothing to do
        CHECK(d.pipe_clear(&d, st, c));

        // GPU copies between images and rows in memory; false (and no recorded work) where the 2D engine cannot
        {
            d.hw_flush(&d);
            const uint32_t c0 = m.blits;
            CHECK(d.pipe_tex_copy(&d, tx, 0, 0, {4, 4, 16, 8}, 0, 0x10000, 128, true));
            CHECK(d.pipe_tex_copy(&d, tx, 0, 0, {4, 4, 16, 8}, 0, 0x10000, 128, false));
            const size_t mk0 = drv.queue().mark();
            CHECK(!d.pipe_tex_copy(&d, tx, 0, 0, {4, 4, 16, 8}, 0, 0x10000, 64, false)); // source pitch
            CHECK(!d.pipe_tex_copy(&d, tx, 0, 0, {4, 4, 16, 8}, 0, 0x10010, 128, true)); // base
            CHECK(!d.pipe_tex_copy(&d, tx, 0, 0, {60, 4, 16, 8}, 0, 0x10000, 128, true)); // outside
            CHECK(!d.pipe_tex_copy(&d, zt, 0, 0, {0, 0, 8, 8}, 0, 0x10000, 256, true)); // both planes of Z32F_S8
            CHECK_EQ(drv.queue().mark(), mk0);
            CHECK(d.pipe_tex_copy(&d, zt, 0, 0, {0, 0, 8, 8}, abi::kPipeCopyDepth, 0x10000, 128, true));
            CHECK(d.pipe_tex_copy(&d, zt, 0, 0, {0, 0, 8, 8}, abi::kPipeCopyStencil, 0x10000, 128, false));
            d.hw_flush(&d);
            CHECK_EQ(m.blits, c0 + 4);
        }

        // Blits: colour; Z32F_S8 plane by plane, Z24S8 in one pass
        gpu::pipe::Blit b;
        b.dst[2] = 16, b.dst[3] = 8, b.src[2] = 32, b.src[3] = 16, b.clip = {0, 0, 16, 8};
        d.hw_flush(&d);
        uint32_t b2 = m.blits;
        CHECK(d.pipe_blit_region(&d, st.color[0], st.color[0], b));
        b.mask = abi::kPipeBlitStencil;
        CHECK(d.pipe_blit_region(&d, st.zs, st.zs, b));
        b.mask = abi::kPipeBlitDepth | abi::kPipeBlitStencil;
        CHECK(d.pipe_blit_region(&d, st.zs, st.zs, b));
        d.hw_flush(&d);
        CHECK_EQ(m.blits, b2 + 4);
        gpu::pipe::Texture z24;
        z24.fmt = P::kZ24UnormS8Uint, z24.width = z24.height = 32, z24.mem = {0x300000, 0};
        z24.mem.size = d.pipe_tex_size(&d, z24);
        std::vector<uint32_t> zz(8 * 8, 0x7f800000u);
        CHECK(d.pipe_tex_write(&d, z24, 0, 0, 0, 0, 8, 8, zz.data()));
        gpu::pipe::Surface zs = st.zs;
        zs.fmt = z24.fmt, zs.mem = z24.mem;
        b2 = m.blits;
        CHECK(d.pipe_blit_region(&d, zs, zs, b));
        d.hw_flush(&d);
        CHECK_EQ(m.blits, b2 + 2); // upload and blit
        // Z24S8 rows per aspect: depth into zeroed 32 bit rows, stencil bytes
        b2 = m.blits;
        CHECK(d.pipe_tex_copy(&d, z24, 0, 0, {0, 0, 8, 8}, abi::kPipeCopyDepth, 0x10000, 128, true));
        CHECK(d.pipe_tex_copy(&d, z24, 0, 0, {0, 0, 8, 8}, abi::kPipeCopyDepth, 0x10000, 128, false));
        CHECK(d.pipe_tex_copy(&d, z24, 0, 0, {0, 0, 8, 8}, abi::kPipeCopyStencil, 0x10000, 128, true));
        CHECK(d.pipe_tex_copy(&d, z24, 0, 0, {0, 0, 8, 8}, abi::kPipeCopyStencil, 0x10000, 128, false));
        CHECK(d.pipe_tex_copy(&d, z24, 0, 0, {0, 0, 8, 8}, 0, 0x10000, 128, true));
        d.hw_flush(&d);
        CHECK_EQ(m.blits, b2 + 6); // the depth readback clears first
        b.filter = abi::PipeFilter::kLinear;
        CHECK(!d.pipe_blit_region(&d, zs, zs, b));
        b.filter = abi::PipeFilter::kNearest, b.mask |= abi::kPipeBlitColor;
        CHECK(!d.pipe_blit_region(&d, zs, zs, b));
        b.mask = abi::kPipeBlitStencil;
        CHECK(!d.pipe_blit_region(&d, zs, st.zs, b));
        d.hw_wait_idle(&d);
        CHECK(!m.cp_bad);
        if (m.cp_bad) std::printf("cp: %s\n", m.cp_error.c_str());
        drv.release();
    }
    m.phys.free(vram);
    CHECK_EQ(m.phys.live, 0u);
}

static void test_draw() {
    using P = abi::PipeFmt;
    const ChipInfo* a740 = find_chip(0x43050a01);
    CHECK(a740);
    if (!a740) return;
    static gpu::pipe::State st;
    st = gpu::pipe::State{};
    st.attrib[0] = {0, 0, P::kR32G32B32A32Float, 0};
    st.nattrib = 1;
    st.vb[0] = {{0x1000, 256}, 16, 0, 0};
    st.vp = {0, 0, 64, 64, 0, 1};
    prog::Vs vs;
    vs.prog.iova = 0x10000, vs.prog.instrlen = 1, vs.prog.full_regs = 2, vs.prog.constlen = 4;
    vs.position = 0;
    prog::Fs fs;
    fs.prog.iova = 0x20000, fs.prog.instrlen = 1, fs.prog.full_regs = 1, fs.prog.constlen = 4;
    fs.color[0] = 0;
    const vfd::Input attr[] = {{0, 0, 0xf}};
    uint32_t vc[8] = {1, 2, 3, 4, 5, 6, 7, 8}, fc[4] = {9, 10, 11, 12};
    draw::Inputs in;
    in.vs = &vs, in.fs = &fs, in.opt.targets = 1;
    in.attribs = attr, in.nattribs = 1, in.mem = {0x100000000ull, 0x200000000ull};
    in.vs_stage.consts = vc, in.vs_stage.const_vec4 = 2;
    in.fs_stage.consts = fc, in.fs_stage.const_vec4 = 1;
    in.targets.width = in.targets.height = 64, in.targets.color[0] = P::kR8G8B8A8Unorm;
    in.draw.type = prim::hw_type(abi::PipePrim::kTriangles, 0), in.draw.count = 3;
    usr::Vec<uint32_t> ib;
    CHECK(draw::emit(ib, *a740, st, in));
    Regs r;
    CHECK(r.parse(ib));
    CHECK(!r.ops.empty() && r.ops.back() == pm4::kDrawIndxOffset);
    // Constants of both stages, direct, at c0
    uint32_t geom = 0, frag = 0;
    for (size_t i = 0; i < ib.size();) {
        const pm4::Header h = pm4::decode(ib[i]);
        if (h.type == 7 && (h.op == pm4::kLoadState6Geom || h.op == pm4::kLoadState6Frag) &&
            (ib[i + 1] >> 14 & 3) == pm4::kStConstants) {
            const uint32_t blk = ib[i + 1] >> 18 & 0xf, units = ib[i + 1] >> 22;
            if (h.op == pm4::kLoadState6Geom && blk == pm4::kSbVsShader && units == 2 && ib[i + 4] == 1 && ib[i + 11] == 8) ++geom;
            if (h.op == pm4::kLoadState6Frag && blk == pm4::kSbFsShader && units == 1 && ib[i + 4] == 9) ++frag;
        }
        i += 1 + h.count;
    }
    CHECK(geom == 1 && frag == 1);
    // Nothing appended for a draw that cannot run
    const size_t n = ib.size();
    in.vs_stage.const_vec4 = 8; // beyond constlen
    CHECK(!draw::emit(ib, *a740, st, in));
    CHECK_EQ(ib.size(), n);
    in.vs_stage.const_vec4 = 2, in.draw.count = 0;
    in.draw.index_iova = 0x5000, in.draw.index_bytes = 3;
    CHECK(!draw::emit(ib, *a740, st, in));
    CHECK_EQ(ib.size(), n);
}

// Compute through the gpu-srv hooks: a module of the shared IR compiled into executable memory and dispatched
static void test_compute() {
    namespace S = gpu::shader;
    GpuRig rig;
    Model& m = rig.m;
    const ChipInfo& chip = *find_chip(0x43051401);
    DmaBuf vram{};
    CHECK(m.phys.alloc(1u << 20, vram));
    {
        Gpu g(chip, m.p);
        CHECK(g.init() && g.start());
        Driver drv;
        CHECK(drv.init(g, chip, m.p, vram.pa, 1u << 20, 16u << 20));
        fb::FbDev d;
        d.pixels = reinterpret_cast<volatile uint32_t*>(vram.cpu);
        d.vram_bytes = 1u << 20;
        drv.hook(d);
        CHECK(d.pipe_shader_create && d.pipe_dispatch && d.pipe_dispatch_supported);

        // out[global index] = cb0.x + global index
        S::Module mod;
        mod.stage = S::Stage::kCompute;
        mod.local_size[0] = 8;
        mod.sbuf(0, true), mod.cbuf(0, 1);
        const uint32_t li = mod.input(S::Sem::kLocalIndex), gi = mod.input(S::Sem::kGroupId);
        const uint32_t t = mod.temp(2), k = mod.imm_u(8, 4, 0, 0);
        mod.emit(S::Op::kIMul, S::rdst(t, 1), S::isrc(gi, S::swz_rep(0)), S::msrc(k, S::swz_rep(0)));
        mod.emit(S::Op::kIAdd, S::rdst(t, 1), S::rsrc(t, S::swz_rep(0)), S::isrc(li, S::swz_rep(0)));
        mod.emit(S::Op::kIAdd, S::rdst(t + 1, 1), S::rsrc(t, S::swz_rep(0)), S::csrc(0, 0, S::swz_rep(0)));
        mod.emit(S::Op::kIMul, S::rdst(t, 2), S::rsrc(t, S::swz_rep(0)), S::msrc(k, S::swz_rep(1)));
        mod.emit(S::Op::kStG, S::Dst{S::File::kNone, 0x1, false, 0, 0, S::kNoRel}, S::rsrc(t, S::swz_rep(1)),
                 S::rsrc(t + 1)).unit = 0;
        const uint32_t maps = drv.space().mappings();
        gpu::pipe::Shader* sh = d.pipe_shader_create(&d, mod);
        CHECK(sh);
        if (!sh && d.pipe_reason) std::printf("compute: %s\n", d.pipe_reason);
        CHECK_EQ(drv.space().mappings(), maps + 1);

        static gpu::pipe::State st;
        st = gpu::pipe::State{};
        st.cs = sh;
        const uint32_t cb[4] = {0x1000, 0, 0, 0};
        st.cb[2][0].cpu = reinterpret_cast<const uint8_t*>(cb), st.cb[2][0].bytes = 16;
        st.sbuf[0] = {0x8000, 256};
        gpu::pipe::Dispatch dp;
        dp.groups[0] = 8;
        CHECK(d.pipe_dispatch_supported(&d, st, dp));
        CHECK(d.pipe_dispatch(&d, st, dp));
        d.hw_wait_idle(&d);
        CHECK(!m.cp_bad);
        CHECK(m.execs.size() == 1 && m.execs[0].groups[0] == 8 && m.execs[0].groups[1] == 1);
        CHECK(m.execs.size() == 1 && m.execs[0].base > mem::kBase + (1u << 20) && m.execs[0].consts_vec4 > 0);
        if (m.cp_bad) std::printf("cp: %s\n", m.cp_error.c_str());

        // Refused before anything is recorded: indirect dispatches, stages without a code generator
        dp.indirect = {0x100, 12};
        CHECK(!d.pipe_dispatch_supported(&d, st, dp));
        CHECK(d.pipe_reason && std::strstr(d.pipe_reason, "indirect"));
        S::Module gsm;
        gsm.stage = S::Stage::kGeometry;
        CHECK(!d.pipe_shader_create(&d, gsm));
        CHECK(d.pipe_reason != nullptr);
        d.pipe_shader_destroy(&d, sh);
        CHECK_EQ(drv.space().mappings(), maps);
        drv.release();
    }
    m.phys.free(vram);
    CHECK_EQ(m.phys.live, 0u);
}

// Render passes across draws and the texture state of a stage
static void test_render() {
    using P = abi::PipeFmt;
    GpuRig rig;
    Model& m = rig.m;
    const ChipInfo& chip = *find_chip(0x43050a01);
    DmaBuf vram{};
    CHECK(m.phys.alloc(8u << 20, vram));
    {
        Gpu g(chip, m.p);
        CHECK(g.init() && g.start());
        Driver drv;
        CHECK(drv.init(g, chip, m.p, vram.pa, 8u << 20, 16u << 20));
        fb::FbDev d;
        d.pixels = reinterpret_cast<volatile uint32_t*>(vram.cpu);
        d.vram_bytes = 8u << 20;
        drv.hook(d);
        auto surface = [&](P f, uint64_t off, uint32_t w, uint32_t h) {
            gpu::pipe::Texture t;
            t.fmt = f, t.width = w, t.height = h, t.mem = {off, 0};
            t.mem.size = d.pipe_tex_size(&d, t);
            gpu::pipe::Surface s;
            s.fmt = f, s.mem = t.mem, s.tex_width = w, s.tex_height = h, s.width = w, s.height = h;
            return s;
        };
        static gpu::pipe::State st;
        st = gpu::pipe::State{};
        st.ncolor = 1;
        st.color[0] = surface(P::kR8G8B8A8Unorm, 0x100000, 64, 48);
        st.zs = surface(P::kZ32FloatS8X24Uint, 0x200000, 64, 64);
        gfx::Targets t;
        CHECK(drv.begin_pass(st, t) && drv.pass_open());
        CHECK(t.width == 64 && t.height == 48 && t.depth && t.stencil && t.color[0] == P::kR8G8B8A8Unorm);
        const size_t n = drv.queue().words().size();
        CHECK(drv.begin_pass(st, t)); // same targets: the pass goes on
        CHECK_EQ(drv.queue().words().size(), n);
        st.color[0] = surface(P::kR8G8B8A8Unorm, 0x300000, 64, 48);
        CHECK(drv.begin_pass(st, t) && drv.queue().words().size() > n);
        // Other operations and fences end the pass first
        const uint32_t data[4] = {1, 2, 3, 4};
        CHECK(d.pipe_write(&d, 0x10000, data, sizeof data));
        CHECK(!drv.pass_open());
        CHECK(drv.begin_pass(st, t));
        CHECK(d.hw_fence(&d) != 0 && !drv.pass_open());
        d.hw_wait_idle(&d);
        CHECK(!m.cp_bad);
        if (m.cp_bad) std::printf("cp: %s\n", m.cp_error.c_str());
        // Without targets there is no render area
        static gpu::pipe::State none;
        none = gpu::pipe::State{};
        CHECK(!drv.begin_pass(none, t));

        // Textures: descriptors of the declared units, border colours, unbound units null
        gpu::pipe::Texture tx;
        tx.fmt = P::kR8G8B8A8Unorm, tx.width = tx.height = 32, tx.mem = {0x400000, 0}, tx.driver_layout = true;
        tx.mem.size = d.pipe_tex_size(&d, tx);
        st.tex[1][0].tex = tx;
        st.tex[1][0].samp.border[0] = 1.0f;
        st.tex[1][2].tex = tx;
        draw::Stage fs;
        usr::Vec<uint8_t> border;
        CHECK(drv.stage_textures(st, 1, 3, fs, border));
        CHECK(fs.ntex == 3 && fs.nsamp == 3 && fs.textures % 64 == 0 && fs.samplers % 16 == 0);
        CHECK_EQ(border.size(), 2u * border::kEntryBytes);
        st.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClamp;
        CHECK(!drv.stage_textures(st, 1, 3, fs, border));
        CHECK(drv.reason && std::strstr(drv.reason, "GL_CLAMP"));

        // Geometry: direct primitives, index buffers, converted quads and line loops
        draw::Inputs in;
        gpu::pipe::Draw dr;
        dr.prim = abi::PipePrim::kTriangles, dr.first = 5, dr.count = 6, dr.instances = 2, dr.base_instance = 1;
        CHECK(drv.geometry(st, dr, in));
        CHECK(in.draw.type == prim::hw_type(abi::PipePrim::kTriangles, 0) && in.draw.count == 6 && !in.draw.index_iova);
        CHECK(in.index_offset == 5 && in.first_instance == 1 && in.draw.instances == 2 && in.polygons);
        CHECK(in.mem.values_iova % 16 == 0 && in.mem.vram_iova == mem::kBase);
        const uint16_t qi[8] = {10, 11, 12, 13, 20, 21, 22, 23};
        std::memcpy(vram.cpu + 0x50000, qi, sizeof qi);
        st.ib.mem = {0x50000, sizeof qi}, st.ib.index_bytes = 2;
        dr.indexed = true, dr.first = 0, dr.count = 8, dr.base_vertex = -3, dr.prim = abi::PipePrim::kLines;
        CHECK(drv.geometry(st, dr, in));
        CHECK(in.draw.index_iova == mem::kBase + 0x50000 && in.draw.index_bytes == 2 && in.index_offset == uint32_t(-3));
        CHECK(!in.polygons);
        dr.prim = abi::PipePrim::kQuads;
        CHECK(drv.geometry(st, dr, in));
        CHECK(in.draw.type == prim::hw_type(abi::PipePrim::kTriangles, 0) && in.draw.count == 12 && in.draw.index_bytes == 4);
        const uint64_t ipa = walk(m.phys, g.global().root_pa(), 48, in.draw.index_iova & mmu::kVaMask);
        const uint8_t* ic = ipa != ~0ull ? m.phys.cpu(ipa) : nullptr;
        CHECK(ic != nullptr);
        if (ic) {
            uint32_t v[12];
            std::memcpy(v, ic, sizeof v);
            bool from_quads = true; // two triangles per quad, from its own indices
            for (uint32_t i = 0; i < 12; ++i) from_quads &= i < 6 ? v[i] >= 10 && v[i] <= 13 : v[i] >= 20 && v[i] <= 23;
            CHECK(from_quads);
        }
        dr.indexed = false, dr.prim = abi::PipePrim::kLineLoop, dr.count = 4;
        CHECK(drv.geometry(st, dr, in));
        CHECK(in.draw.type == prim::hw_type(abi::PipePrim::kLineStrip, 0) && in.restart && in.restart_index == ~0u);
        // 16-bit vertex 0xffff restarts only with restart index 0xffff, not 0xffffffff (GL 4.6 section 10.3.6)
        const uint16_t ri[6] = {1, 2, 0xffff, 3, 4, 5};
        std::memcpy(vram.cpu + 0x50000, ri, sizeof ri);
        st.ib.mem = {0x50000, sizeof ri}, st.ib.restart = true, st.ib.restart_index = 0xffffffffu;
        dr.indexed = true, dr.first = 0, dr.count = 6, dr.base_vertex = 0, dr.prim = abi::PipePrim::kLineStrip;
        CHECK(drv.geometry(st, dr, in) && !in.restart);
        st.ib.restart_index = 0xffff;
        CHECK(drv.geometry(st, dr, in) && in.restart && in.restart_index == 0xffffu);
        st.ib.mem = {0x50000, sizeof qi}, st.ib.restart = false;
        dr.indexed = true, dr.prim = abi::PipePrim::kQuads, dr.count = 12; // past the index buffer
        CHECK(!drv.geometry(st, dr, in));

        // Draws through the hooks: attribute 0 is the position, the colour comes from a constant buffer
        namespace S = gpu::shader;
        S::Module vsm, fsm;
        vsm.stage = S::Stage::kVertex;
        const uint32_t vpos = vsm.input(S::Sem::kGeneric, 0), opos = vsm.output(S::Sem::kPosition);
        vsm.emit(S::Op::kMov, S::odst(opos), S::isrc(vpos));
        fsm.stage = S::Stage::kFragment;
        fsm.cbuf(0, 1);
        fsm.emit(S::Op::kMov, S::odst(fsm.output(S::Sem::kColor, 0)), S::csrc(0, 0));
        gpu::pipe::Shader* vsh = d.pipe_shader_create(&d, vsm);
        gpu::pipe::Shader* fsh = d.pipe_shader_create(&d, fsm);
        CHECK(vsh && fsh);
        if (!vsh || !fsh) std::printf("shader: %s\n", d.pipe_reason ? d.pipe_reason : "?");
        abi::PipeCaps caps{};
        d.pipe_caps(&d, caps);
        CHECK(caps.level == uint32_t(abi::PipeLevel::kSm4) && caps.max_targets == rt::kMaxColor);
        st.vs = vsh, st.fs = fsh;
        st.attrib[0] = {0, 0, P::kR32G32B32A32Float, 0};
        st.nattrib = 1;
        st.vb[0] = {{0x60000, 256}, 16, 0, 0};
        st.vp = {0, 0, 64, 48, 0, 1};
        const float color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
        st.cb[1][0].cpu = reinterpret_cast<const uint8_t*>(color), st.cb[1][0].bytes = sizeof color;
        st.tex[1][0] = st.tex[1][2] = {};
        st.ib = {};
        dr = gpu::pipe::Draw{};
        dr.prim = abi::PipePrim::kTriangles, dr.count = 3, dr.instances = 1;
        m.draws.clear();
        CHECK(d.pipe_draw_supported(&d, st, dr));
        CHECK(d.pipe_draw(&d, st, dr));
        dr.prim = abi::PipePrim::kQuads, dr.count = 4; // converted, same pass
        CHECK(d.pipe_draw(&d, st, dr));
        d.hw_wait_idle(&d);
        CHECK(!m.cp_bad);
        if (m.cp_bad) std::printf("cp: %s\n", m.cp_error.c_str());
        CHECK_EQ(m.draws.size(), 2u);
        if (m.draws.size() == 2) {
            CHECK(m.draws[0].count == 3 && m.draws[0].instances == 1 && !m.draws[0].index_iova);
            CHECK(m.draws[1].count == 6 && m.draws[1].index_iova != 0);
            CHECK(m.draws[0].vs_base != m.draws[0].fs_base && m.draws[0].vs_base > mem::kBase + (8u << 20));
        }
        // FragCoord rows from the lower left: the scale and offset constant of the fragment stage
        S::Module fcm;
        fcm.stage = S::Stage::kFragment;
        fcm.emit(S::Op::kMov, S::odst(fcm.output(S::Sem::kColor, 0)), S::isrc(fcm.input(S::Sem::kFragCoord)));
        gpu::pipe::Shader* fch = d.pipe_shader_create(&d, fcm);
        CHECK(fch && hw(fch)->code.coord_slot != ir3::kNoSlot);
        st.fs = fch, st.rs.flags |= abi::kPipeRsFragCoordLowerLeft;
        dr.prim = abi::PipePrim::kTriangles, dr.count = 3;
        CHECK(d.pipe_draw(&d, st, dr));
        d.hw_wait_idle(&d);
        CHECK(!m.cp_bad && m.draws.size() == 3);
        st.rs.flags &= ~abi::kPipeRsFragCoordLowerLeft;
        d.pipe_shader_destroy(&d, fch);
        st.fs = fsh;

        // Two-sided colour without back colour outputs draws the front colour
        st.rs.flags |= abi::kPipeRsTwoSide;
        CHECK(d.pipe_draw_supported(&d, st, dr));
        st.rs.flags &= ~abi::kPipeRsTwoSide;

        // Refused before recording: missing fragment shader, geometry shaders
        st.fs = nullptr;
        CHECK(!d.pipe_draw_supported(&d, st, dr));
        st.fs = fsh;
        st.gs = vsh;
        CHECK(!d.pipe_draw_supported(&d, st, dr));
        st.gs = nullptr;
        d.pipe_shader_destroy(&d, vsh);
        d.pipe_shader_destroy(&d, fsh);
        drv.release();
    }
    m.phys.free(vram);
    CHECK_EQ(m.phys.live, 0u);
}

// Array layers and views: linear and native layouts, several levels; sampled, rendered and copied at layer N
static void test_layers() {
    using P = abi::PipeFmt;
    using namespace reg;
    GpuRig rig;
    Model& m = rig.m;
    const ChipInfo& chip = *find_chip(0x43050a01);
    DmaBuf vram{};
    CHECK(m.phys.alloc(8u << 20, vram));
    {
        Gpu g(chip, m.p);
        CHECK(g.init() && g.start());
        Driver drv;
        CHECK(drv.init(g, chip, m.p, vram.pa, 8u << 20, 16u << 20));
        fb::FbDev d;
        d.pixels = reinterpret_cast<volatile uint32_t*>(vram.cpu);
        d.vram_bytes = 8u << 20;
        drv.hook(d);
        CHECK(d.pipe_tex_views);
        static gpu::pipe::State st;
        st = gpu::pipe::State{};
        // The descriptor of t bound to fragment unit 0
        auto desc_of = [&](const gpu::pipe::Texture& t, uint32_t* out) {
            st.tex[1][0] = {};
            st.tex[1][0].tex = t;
            draw::Stage fs;
            usr::Vec<uint8_t> border;
            if (!drv.stage_textures(st, 1, 1, fs, border)) return false;
            const uint64_t pa = walk(m.phys, g.global().root_pa(), 48, fs.textures & mmu::kVaMask);
            if (pa == ~0ull) return false;
            std::memcpy(out, m.phys.cpu(pa), desc::kDwords * 4);
            return true;
        };
        auto base = [](const uint32_t* w) { return uint64_t(w[4]) | uint64_t(w[5] & 0x1ffffu) << 32; };
        auto depth = [](const uint32_t* w) { return w[5] >> 17; };
        auto type = [](const uint32_t* w) { return desc::Type(w[2] >> 29); };
        uint32_t w[desc::kDwords];

        // gpu-srv's linear layout: layers of a level at its linear layer stride
        gpu::pipe::Texture lt;
        lt.fmt = P::kR8G8B8A8Unorm, lt.target = abi::PipeTexTarget::k2D, lt.width = 48, lt.height = 20, lt.depth = 4;
        lt.mem = {0x100000, gpu::pipe::linear_size(lt.fmt, abi::PipeTexTarget::k2DArray, 48, 20, 4, 1)};
        lt.first_layer = 2, lt.layers = 1;
        CHECK(desc_of(lt, w));
        CHECK_EQ(base(w), mem::Space::iova(0x100000) + gpu::pipe::linear_offset(lt, 0, 2));
        CHECK(type(w) == desc::Type::k2d && depth(w) == 1);
        lt.target = abi::PipeTexTarget::k2DArray, lt.first_layer = 0, lt.layers = 2; // 3840 byte layers
        CHECK(!desc_of(lt, w));
        lt.width = 64, lt.height = 16, lt.first_layer = 1; // 4 KiB layers
        lt.mem.size = gpu::pipe::linear_size(lt.fmt, lt.target, 64, 16, 4, 1);
        CHECK(desc_of(lt, w));
        CHECK_EQ(base(w), mem::Space::iova(0x100000) + 4096);
        CHECK(type(w) == desc::Type::k2d && depth(w) == 2 && (w[3] & 0x7fffffu) == 1);
        // One level of a mipmapped linear array
        lt.target = abi::PipeTexTarget::k2D, lt.width = 64, lt.height = 32, lt.levels = 3, lt.first_layer = 3, lt.layers = 1;
        lt.mem.size = gpu::pipe::linear_size(lt.fmt, abi::PipeTexTarget::k2DArray, 64, 32, 4, 3);
        lt.base_level = lt.max_level = 1;
        CHECK(desc_of(lt, w));
        CHECK_EQ(base(w), mem::Space::iova(0x100000) + gpu::pipe::linear_offset(lt, 1, 3));
        CHECK_EQ(w[1], 32u | 16u << 15);
        CHECK_EQ((w[2] >> 7) & 0x3fffffu, gpu::pipe::linear_pitch(lt, 1));
        lt.max_level = 2; // the linear layout has no chain of levels per layer
        CHECK(!desc_of(lt, w));

        // Native layouts: UBWC tiled and linear levels
        for (uint32_t size : {64u, 8u}) {
            gpu::pipe::Texture t;
            t.fmt = P::kR8G8B8A8Unorm, t.target = abi::PipeTexTarget::k2DArray, t.width = t.height = size;
            t.depth = 12, t.levels = 3, t.driver_layout = true, t.mem = {0x200000, 0};
            t.mem.size = d.pipe_tex_size(&d, t);
            surf::Planes p;
            CHECK(surf::planes(surf::shape(t), p));
            const layout::Layout& l = p.main;
            CHECK_EQ(l.ubwc, size == 64);
            const uint64_t iova = mem::Space::iova(0x200000);
            gpu::pipe::Texture v = t;
            v.target = abi::PipeTexTarget::k2D, v.first_layer = 5, v.layers = 1, v.base_level = v.max_level = 1;
            CHECK(desc_of(v, w));
            CHECK_EQ(base(w), iova + l.surface_offset(1, 5));
            CHECK(type(w) == desc::Type::k2d && depth(w) == 1 && w[1] == ((size / 2) | (size / 2) << 15));
            if (l.levels[1].ubwc) CHECK_EQ(uint64_t(w[7]) | uint64_t(w[8]) << 32, iova + l.meta_offset(1, 5));
            v = t;
            v.first_layer = 3, v.layers = 4; // a subrange of the layers
            CHECK(desc_of(v, w));
            CHECK_EQ(base(w), iova + l.surface_offset(0, 3));
            CHECK(type(w) == desc::Type::k2d && depth(w) == 4 && (w[0] >> 16 & 0xfu) == 2);
            v.target = abi::PipeTexTarget::kCube, v.first_layer = 6, v.layers = 6; // a cube of the array
            CHECK(desc_of(v, w));
            CHECK_EQ(base(w), iova + l.surface_offset(0, 6));
            CHECK(type(w) == desc::Type::kCube && depth(w) == 1);
            v.target = abi::PipeTexTarget::kCubeArray, v.first_layer = 0, v.layers = 12;
            CHECK(desc_of(v, w));
            CHECK(type(w) == desc::Type::kCube && depth(w) == 2 && base(w) == iova + l.surface_offset(0, 0));
            // Format views keep the storage layout: other UBWC modes are refused
            v = t;
            v.storage_fmt = t.fmt, v.fmt = P::kR8G8B8A8Srgb;
            CHECK(desc_of(v, w));
            CHECK_EQ(base(w), iova + l.surface_offset(0, 0));
            v.fmt = P::kR32Uint;
            CHECK_EQ(desc_of(v, w), size != 64);
            if (size != 64) CHECK_EQ(base(w), iova + l.surface_offset(0, 0));
        }

        // Rendered and copied at layer 3 of level 1
        gpu::pipe::Texture t;
        t.fmt = P::kR8G8B8A8Unorm, t.target = abi::PipeTexTarget::k2DArray, t.width = t.height = 64;
        t.depth = 12, t.levels = 3, t.driver_layout = true, t.mem = {0x200000, 0};
        t.mem.size = d.pipe_tex_size(&d, t);
        surf::Planes p;
        CHECK(surf::planes(surf::shape(t), p));
        const uint64_t iova = mem::Space::iova(0x200000);
        gpu::pipe::Surface s;
        s.fmt = t.fmt, s.mem = t.mem, s.target = t.target, s.tex_width = s.tex_height = 64, s.depth = 12, s.levels = 3;
        s.level = 1, s.layer = 3, s.layers = 1, s.width = s.height = 32;
        st.tex[1][0] = {};
        st.ncolor = 1, st.color[0] = s;
        gfx::Targets tg;
        drv.queue().words().clear();
        CHECK(drv.begin_pass(st, tg));
        Regs r;
        CHECK(r.parse(drv.queue().words()));
        CHECK_EQ(r.at(kRbMrt + kRbMrtBase), uint32_t(iova + p.main.surface_offset(1, 3)));
        CHECK_EQ(r.at(kRbMrt + kRbMrtArrayPitch), uint32_t(p.main.layer_stride >> 6));
        d.hw_wait_idle(&d);
        static uint32_t texels[32 * 32];
        drv.queue().words().clear();
        CHECK(d.pipe_tex_write(&d, t, 1, 3, 0, 0, 32, 32, texels));
        Regs r2;
        CHECK(r2.parse(drv.queue().words()));
        CHECK_EQ(r2.at(kRbA2dDestBufferInfo + 1), uint32_t(iova + p.main.surface_offset(1, 3)));
        d.hw_wait_idle(&d);
        // Layer 3 to layer 7 of another array
        gpu::pipe::Surface s2 = s;
        s2.mem = {0x600000, t.mem.size}, s2.layer = 7;
        gpu::pipe::Blit b;
        b.mask = abi::kPipeBlitColor;
        b.dst[2] = b.src[2] = 32, b.dst[3] = b.src[3] = 32;
        b.clip = {0, 0, 32, 32};
        drv.queue().words().clear();
        CHECK(d.pipe_blit_region(&d, s2, s, b));
        Regs r3;
        CHECK(r3.parse(drv.queue().words()));
        CHECK_EQ(r3.at(kTpl1A2dSrcTextureBase), uint32_t(iova + p.main.surface_offset(1, 3)));
        CHECK_EQ(r3.at(kRbA2dDestBufferInfo + 1), uint32_t(mem::Space::iova(0x600000) + p.main.surface_offset(1, 7)));
        d.hw_wait_idle(&d);
        CHECK(!m.cp_bad);
        if (m.cp_bad) std::printf("cp: %s\n", m.cp_error.c_str());
        drv.release();
    }
    m.phys.free(vram);
    CHECK_EQ(m.phys.live, 0u);
}

int main() {
    test_chip();
    test_pm4();
    test_rpmh();
    test_mmu();
    test_hfi_queues();
    for (uint32_t id : {0x07030001u, 0x43050a01u, 0x43050c01u, 0x43051401u}) test_gmu_boot(id);
    test_gmu_failures();
    for (uint32_t id : {0x07030001u, 0x43050a01u, 0x43050c01u, 0x43051401u}) test_gpu(id, id == 0x43050c01u ? 1 : 0);
    test_gpu_failures();
    test_layout();
    test_cs();
    test_desc();
    test_border();
    test_rt();
    test_gfx();
    test_prim();
    test_vfd();
    test_blit();
    test_tex();
    test_mem();
    test_prog();
    test_surf();
    test_queue();
    test_hooks();
    test_draw();
    test_compute();
    test_render();
    test_layers();
    std::printf("adreno: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
