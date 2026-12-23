// Host test of the Qualcomm Adreno 7xx driver: chip table, PM4, RPMh votes, page tables, HFI and a GMU model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/gmu.h"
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
            if (ctx != SmmuContext::kGmu) return false;
            m->gmu_tables = t, m->gmu_attached = true, cb = 5;
            return true;
        };
        p.smmu_detach = [](void* c, SmmuContext) { static_cast<Model*>(c)->gmu_attached = false; };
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
            gpu[i] = v;
            if (i == reg::kGbifHalt) gpu[reg::kGbifHaltAck] = v;
            if (i == reg::kRbbmGbifHalt) gpu[reg::kRbbmGbifHaltAck] = v;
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

int main() {
    test_chip();
    test_pm4();
    test_rpmh();
    test_mmu();
    test_hfi_queues();
    for (uint32_t id : {0x07030001u, 0x43050a01u, 0x43050c01u, 0x43051401u}) test_gmu_boot(id);
    test_gmu_failures();
    std::printf("adreno: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
