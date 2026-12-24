// Host model of the AGX firmware command interface: boots fw.cc against a fake firmware that reads every structure
// through m1n1's definitions (fw_model) and the UAT tables, then checks commands, mappings, stamps and events
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "drivers/apple-agx/fw.h"
#include "drivers/apple-agx/test/fake_platform.h"
#include "drivers/apple-agx/test/fw_model.h"
#include "drivers/apple-agx/test/scratch_rig.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx;
using agx_fake::kPg;
namespace am = agx_model;

namespace {

int g_checks = 0, g_failed = 0;
std::string g_ctx;
void check(bool ok, const char* what, unsigned long long a = 0, unsigned long long b = 0) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL [%s] %s (%#llx %#llx)\n", g_ctx.c_str(), what, a, b);
    }
}
#define EQ(a, b, what) check((uint64_t)(a) == (uint64_t)(b), what, (uint64_t)(a), (uint64_t)(b))

// Supported combinations (drm/asahi driver.rs:181-196) and a chip of each
struct Combo {
    const char* name;
    am::V mv;
    am::G mg;
    const char* compat;
    uint32_t fwc[3];
};
const Combo kCombos[] = {
    {"12.3 G13", am::V::k12_3, am::G::k13, "apple,agx-t8103", {12, 3, 0}},
    {"12.4 G14", am::V::k12_4, am::G::k14, "apple,agx-t8112", {12, 4, 0}},
    {"13.5 G13", am::V::k13_5, am::G::k13, "apple,agx-t8103", {13, 5, 0}},
    {"13.5 G14", am::V::k13_5, am::G::k14, "apple,agx-t8112", {13, 5, 0}},
    {"13.5 G14X", am::V::k13_5, am::G::k14x, "apple,agx-t6020", {13, 5, 0}},
};

constexpr uint64_t kVramPa = 0x9'0000'1000ull; // not 16 KiB aligned: the display's carveout
constexpr uint64_t kVramBytes = 8ull << 20;
constexpr uint64_t kTtbMask = 0x0000FFFFFFFFC000ull;

struct Env;

// The firmware side, written from m1n1's structures and drm/asahi's protocol description
struct FakeFw {
    Env* e = nullptr;
    am::V v{};
    am::G g{};
    bool run = true, take_dc = true, booted = false;
    uint64_t initdata = 0, region_b = 0, region_c = 0, fw_status = 0;
    struct Chan {
        uint64_t state = 0, ring = 0;
        uint32_t size = 0, count = 0, rptr = 0;
    };
    std::map<std::string, Chan> ch;
    std::vector<std::pair<uint8_t, uint64_t>> sent;
    std::vector<std::vector<uint8_t>> dc;   // device control messages taken
    struct Run {
        uint32_t queue_type, head, event, is_new;
        uint64_t cq;
    };
    std::vector<Run> runs;
    struct Cmd {
        std::string cls;
        uint64_t va = 0;
        uint32_t pipe = 0;
        am::Layout l;
        std::vector<uint8_t> b;
        std::vector<am::Op> ms;
        std::vector<uint8_t> msb;
        uint64_t get(const std::string& p) const { return am::get(l, b.data(), p); }
        bool has(const std::string& p) const { return l.find(p) != nullptr; }
    };
    std::vector<Cmd> cmds;
    uint64_t clock = 0; // stamps the Timestamp operations write
    std::map<uint64_t, uint32_t> wq_rptr; // QueueInfo -> next entry
    std::vector<uint64_t> pending_wq;     // queues with entries to run
    uint32_t ev_wptr = 0;
    bool rung[16] = {}; // pipe doorbells: type | priority << 2 (gpu.rs:1133-1136)

    am::Layout lay(const char* cls) {
        am::Layout l;
        if (!am::layout(cls, v, g, l)) std::printf("no m1n1 layout %s\n", cls);
        return l;
    }
};

struct Env {
    agx_fake::Phys ph;
    uint64_t clock = 0;
    FakeFw fw;
    uint64_t handoff_pa = 0, ttbs_pa = 0, pt_pa = 0;
    uint8_t *handoff = nullptr, *ttbs = nullptr;
    std::vector<uint8_t> hwa, hwb, glob;
    uint64_t fault_info = 0, fault_addr = 0;
    bool crashed = false;
    // ASC mailbox to the AP: its "recv-not-empty" interrupt is raised while it holds messages
    std::vector<std::pair<uint8_t, uint64_t>> mbox;
    size_t mbox_head = 0;
    bool line() const { return mbox_head < mbox.size(); }

    // Pages of the fake physical arena outside any DmaBuf
    uint64_t region(uint8_t*& cpu) {
        const uint64_t pa = ph.take();
        cpu = ph.at(pa);
        std::memset(cpu, 0, kPg);
        return pa;
    }
    uint64_t ttb(uint32_t slot, uint32_t half) const {
        uint64_t t;
        std::memcpy(&t, ttbs + slot * 16 + half * 8, 8);
        return t;
    }
    // Translation the firmware does: the upper half through TTB1, the lower through the slot's TTB0
    bool xlate(uint32_t slot, uint64_t va, uint64_t& pa) {
        const uint64_t t = va >> 63 ? ttb(0, 1) : ttb(slot, 0);
        if (!(t & 1)) return false;
        const auto w = agx_fake::walk(ph, t & kTtbMask, va, 42);
        pa = w.pa;
        return w.ok;
    }
    bool rd(uint32_t slot, uint64_t va, void* out, size_t n) {
        auto* o = static_cast<uint8_t*>(out);
        while (n) {
            uint64_t pa;
            if (!xlate(slot, va, pa)) return false;
            const size_t c = std::min<size_t>(n, kPg - (va & (kPg - 1)));
            uint8_t* src = ph.at(pa);
            if (!src) return false;
            std::memcpy(o, src, c);
            o += c, va += c, n -= c;
        }
        return true;
    }
    bool wr(uint32_t slot, uint64_t va, const void* in, size_t n) {
        auto* s = static_cast<const uint8_t*>(in);
        while (n) {
            uint64_t pa;
            if (!xlate(slot, va, pa)) return false;
            const size_t c = std::min<size_t>(n, kPg - (va & (kPg - 1)));
            uint8_t* dst = ph.at(pa);
            if (!dst) return false;
            std::memcpy(dst, s, c);
            s += c, va += c, n -= c;
        }
        return true;
    }
    uint32_t r32(uint64_t va, uint32_t slot = 0) {
        uint32_t x = 0;
        rd(slot, va, &x, 4);
        return x;
    }
    uint64_t r64(uint64_t va, uint32_t slot = 0) {
        uint64_t x = 0;
        rd(slot, va, &x, 8);
        return x;
    }
    void w32(uint64_t va, uint32_t x, uint32_t slot = 0) { wr(slot, va, &x, 4); }
    void w64(uint64_t va, uint64_t x, uint32_t slot = 0) { wr(slot, va, &x, 8); }
};

Env* g_env = nullptr;

uint64_t sext44(uint64_t a) { return a & (1ull << 43) ? a | 0xFFFFF00000000000ull : a; }

// ---------------------------------------------------------------------------------------------------------------
// Fake firmware behaviour

void fw_boot(Env& e) {
    FakeFw& f = e.fw;
    am::Layout id = f.lay("InitData"), rb = f.lay("InitData_RegionB");
    std::vector<uint8_t> b(id.size), r(rb.size);
    if (!e.rd(0, f.initdata, b.data(), b.size()) || !e.rd(0, am::get(id, b.data(), "regionB_addr"), r.data(), r.size()))
        return;
    f.region_b = am::get(id, b.data(), "regionB_addr");
    f.region_c = am::get(id, b.data(), "regionC_addr");
    f.fw_status = am::get(id, b.data(), "fw_status_addr");
    for (const am::Ring& ring : am::channel_rings(f.v, f.g)) {
        const std::string p = "channels." + ring.channel;
        if (!rb.find(p + ".state_addr")) continue;
        FakeFw::Chan c;
        c.state = am::get(rb, r.data(), p + ".state_addr");
        c.ring = am::get(rb, r.data(), p + ".ringbuffer_addr");
        c.size = ring.size, c.count = ring.count;
        f.ch[ring.channel] = c;
    }
    f.booted = true;
}

void fw_devctrl(Env& e) {
    FakeFw& f = e.fw;
    if (!f.booted || !f.take_dc) return;
    FakeFw::Chan& c = f.ch["DevCtrl"];
    const uint32_t w = e.r32(c.state + 0x20);
    while (c.rptr != w && w < c.count) {
        std::vector<uint8_t> m(c.size);
        e.rd(0, c.ring + uint64_t{c.rptr} * c.size, m.data(), m.size());
        f.dc.push_back(m);
        c.rptr = (c.rptr + 1) % c.count;
        e.w32(c.state, c.rptr);
    }
}

void post_event(Env& e, const std::vector<uint8_t>& m) {
    FakeFw& f = e.fw;
    FakeFw::Chan& c = f.ch["Event"];
    std::vector<uint8_t> x(c.size, 0);
    std::memcpy(x.data(), m.data(), std::min(m.size(), x.size()));
    e.wr(0, c.ring + uint64_t{f.ev_wptr} * c.size, x.data(), x.size());
    f.ev_wptr = (f.ev_wptr + 1) % c.count;
    e.w32(c.state + 0x20, f.ev_wptr);
    e.mbox.push_back({kEpFirmware, 0}); // rings have news (gpu.rs:363-378)
}

void post_flag(Env& e) {
    std::vector<uint8_t> m(0x38, 0);
    m[0] = 1;
    post_event(e, m);
}

bool decode_cmd(Env& e, uint64_t va, uint32_t slot, FakeFw::Cmd& c) {
    uint32_t magic = 0;
    if (!e.rd(slot, va, &magic, 4)) return false;
    const char* cls = am::cmdbuf_class(magic);
    if (!cls) return false;
    c.cls = cls, c.va = va;
    if (!am::layout(cls, e.fw.v, e.fw.g, c.l)) return false;
    c.b.resize(c.l.size);
    return e.rd(slot, va, c.b.data(), c.b.size());
}

// Signed stamp order in units of 0x100 (event.rs)
bool reached(uint32_t have, uint32_t want) { return static_cast<int32_t>(have - want) >= 0; }

// Runs the entries of a work queue up to the head the last RunCmdQueueMsg named; false when blocked
bool fw_run_queue(Env& e, uint64_t cq) {
    FakeFw& f = e.fw;
    am::Layout qi = f.lay("CommandQueueInfo"), qp = f.lay("CommandQueuePointers");
    std::vector<uint8_t> q(qi.size);
    e.rd(0, cq, q.data(), q.size());
    const uint64_t ptrs = am::get(qi, q.data(), "pointers_addr"), rb = am::get(qi, q.data(), "rb_addr");
    const uint32_t wptr = e.r32(ptrs + qp.find("cpu_wptr")->offset), size = e.r32(ptrs + qp.find("rb_size")->offset);
    uint32_t& rp = f.wq_rptr[cq];
    while (rp != wptr && size) {
        const uint64_t cva = e.r64(rb + uint64_t{rp} * 8);
        FakeFw::Cmd c;
        if (!decode_cmd(e, cva, 0, c)) {
            check(false, "work command decodes", cva);
            return true;
        }
        if (c.cls == "WorkCommandBarrier") {
            if (!reached(e.r32(c.get("stamp_addr")), static_cast<uint32_t>(c.get("wait_value")))) return false;
        } else if (c.cls == "WorkCommandTA" || c.cls == "WorkCommand3D" || c.cls == "WorkCommandCP") {
            const uint64_t ms = c.get("microsequence_ptr");
            c.msb.resize(c.get("microsequence_size"));
            e.rd(0, ms, c.msb.data(), c.msb.size());
            am::decode_microseq(c.msb.data(), static_cast<uint32_t>(c.msb.size()), f.v, f.g, c.ms);
            // Timestamp writes the time to the command's user pointer, Finalize the firmware stamp, the end of the
            // sequence the shared one
            for (const am::Op& op : c.ms) {
                if (op.cls == "TimestampCmd") {
                    const uint8_t* ob = c.msb.data() + op.offset;
                    const uint64_t up = am::get(op.layout, ob, "user_ts_pointers_addr");
                    const bool start = am::get(op.layout, ob, "unk_3") & 0x80;
                    if (const uint64_t at = e.r64(up + (start ? 0 : 8))) e.w64(at, ++f.clock);
                }
                if (op.cls.rfind("Finalize", 0) == 0) {
                    const am::Field* sa = op.layout.find("stamp_addr");
                    if (!sa) sa = op.layout.find("stamp");
                    const uint64_t at = am::get(op.layout, c.msb.data() + op.offset, sa->path);
                    e.w32(at, static_cast<uint32_t>(am::get(op.layout, c.msb.data() + op.offset, "stamp_value")));
                }
            }
            const char* pre = c.cls == "WorkCommandTA" ? "struct_3." : c.cls == "WorkCommand3D" ? "struct_7." : "job_meta.";
            const std::string p = pre;
            const uint64_t shared = c.get(p + (c.cls == "WorkCommandCP" ? "stamp_addr" : "stamp1_addr"));
            e.w32(shared, static_cast<uint32_t>(c.get(p + "stamp_value")));
        }
        f.cmds.push_back(c);
        rp = (rp + 1) % size;
        e.w32(ptrs + qp.find("gpu_doneptr")->offset, rp);
        if (c.cls != "WorkCommandBarrier" && c.cls != "WorkCommandInitBM") post_flag(e);
    }
    return true;
}

void fw_pipes(Env& e) {
    FakeFw& f = e.fw;
    if (!f.booted) return;
    static const char* kTypes[3] = {"TA_", "3D_", "CL_"};
    am::Layout rl = f.lay("RunCmdQueueMsg");
    for (uint32_t prio = 0; prio < 4; ++prio)
        for (uint32_t t = 0; t < 3; ++t) {
            FakeFw::Chan& c = f.ch[std::string(kTypes[t]) + char('0' + prio)];
            if (!f.rung[t | prio << 2]) continue;
            f.rung[t | prio << 2] = false;
            const uint32_t w = e.r32(c.state + 0x20);
            while (c.rptr != w && w < c.count) {
                std::vector<uint8_t> m(c.size);
                e.rd(0, c.ring + uint64_t{c.rptr} * c.size, m.data(), m.size());
                FakeFw::Run r{static_cast<uint32_t>(am::get(rl, m.data(), "queue_type")),
                              static_cast<uint32_t>(am::get(rl, m.data(), "head")),
                              static_cast<uint32_t>(am::get(rl, m.data(), "event_number")),
                              static_cast<uint32_t>(am::get(rl, m.data(), "new_queue")) & 0xff,
                              am::get(rl, m.data(), "cmdqueue_addr")};
                EQ(prio, kQueuePriority, "pipe channel of the queue priority");
                EQ(r.queue_type, t, "queue_type of its pipe channel");
                f.runs.push_back(r);
                if (std::find(f.pending_wq.begin(), f.pending_wq.end(), r.cq) == f.pending_wq.end())
                    f.pending_wq.push_back(r.cq);
                c.rptr = (c.rptr + 1) % c.count;
                e.w32(c.state, c.rptr);
            }
        }
    if (!f.run) return;
    for (bool progress = true; progress;) {
        progress = false;
        for (uint64_t cq : f.pending_wq) {
            const size_t before = f.cmds.size();
            fw_run_queue(e, cq);
            progress |= f.cmds.size() != before;
        }
    }
}

void fw_tick(Env& e) {
    // The firmware answers the handoff once the ASC runs (mmu.rs:950-985)
    uint64_t magic;
    std::memcpy(&magic, e.handoff + uat::handoff::kMagicAp, 8);
    if (magic == uat::kPplMagic) std::memcpy(e.handoff + uat::handoff::kMagicFw, &magic, 8);
    fw_devctrl(e);
    fw_pipes(e);
}

// ---------------------------------------------------------------------------------------------------------------
// Platform and link

void f_delay(void* ctx, uint32_t us) {
    auto* e = static_cast<Env*>(ctx);
    e->clock += us;
    fw_tick(*e);
}
uint64_t f_now(void* ctx) { return static_cast<Env*>(ctx)->clock; }
bool l_send(void* ctx, uint8_t ep, uint64_t msg) {
    auto* e = static_cast<Env*>(ctx);
    e->fw.sent.push_back({ep, msg});
    if (ep == kEpDoorbell && msg >> 48 == 0x83 && (msg & 0xffff) < 16) e->fw.rung[msg & 0xffff] = true;
    if (ep == kEpFirmware && msg >> 48 == 0x81) {
        e->fw.initdata = sext44(msg & ((1ull << 44) - 1));
        fw_boot(*e);
    }
    fw_tick(*e);
    return true;
}
bool l_recv(void* ctx, uint8_t& ep, uint64_t& msg) {
    auto* e = static_cast<Env*>(ctx);
    if (!e->line()) return false;
    ep = e->mbox[e->mbox_head].first, msg = e->mbox[e->mbox_head].second;
    ++e->mbox_head;
    return true;
}
uint64_t l_sgx(void* ctx, uint32_t off) {
    auto* e = static_cast<Env*>(ctx);
    if (off == kFaultInfo || off == kFaultInfoG14x) return e->fault_info;
    return off == kFaultAddrG14x ? e->fault_addr : 0;
}
bool l_crashed(void* ctx) { return static_cast<Env*>(ctx)->crashed; }

// m1n1's blobs: sizes of its layouts, the values the firmware VM layout fixes
bool make_blobs(Env& e, const ChipInfo& chip) {
    am::Layout hb = e.fw.lay("AGXHWDataB"), rc = e.fw.lay("InitData_RegionC");
    e.hwa.assign(0x4000, 0x11);
    e.hwb.assign(hb.size, 0);
    e.glob.assign(rc.size, 0);
    auto put = [&](std::vector<uint8_t>& b, const am::Layout& l, const char* p, uint64_t x) {
        const am::Field* f = l.find(p);
        if (!f) return false;
        std::memcpy(b.data() + f->offset, &x, f->size);
        return true;
    };
    return put(e.hwb, hb, "unk_30", 0x7fffff8000ull) && put(e.hwb, hb, "timestamp_region_base", 0xffffffae10000000ull) &&
           put(e.hwb, hb, "chip_id", chip.chip_id) && put(e.hwb, hb, "gpu_region_base", e.ttbs_pa);
}

struct Rig {
    Env e;
    Firmware fw;
    const Combo* c = nullptr;
    const ChipInfo* chip = nullptr;
    fw::Ver ver{};
    bool ok = false;

    bool boot(const Combo& cb) {
        c = &cb;
        e.fw.e = &e, e.fw.v = cb.mv, e.fw.g = cb.mg;
        chip = lookup_chip(cb.compat);
        if (!chip || !fw::select_ver(*chip, cb.fwc, ver)) return false;
        BootInfo b;
        b.chip = chip, b.ver = ver;
        e.handoff_pa = e.region(e.handoff);
        e.ttbs_pa = e.region(e.ttbs);
        uint8_t* pt = nullptr;
        e.pt_pa = e.region(pt);
        b.handoff = {e.handoff, e.handoff_pa, kPg};
        b.ttbs = {e.ttbs, e.ttbs_pa, kPg};
        b.pagetables = {pt, e.pt_pa, kPg};
        if (!make_blobs(e, *chip)) return false;
        b.hwdata_a = {e.hwa.data(), 0, e.hwa.size()};
        b.hwdata_b = {e.hwb.data(), 0, e.hwb.size()};
        b.globals = {e.glob.data(), 0, e.glob.size()};
        b.num_clusters = cb.mg == am::G::k14x ? 4 : 1;
        b.core_masks[0] = 0xff, b.core_masks[1] = cb.mg == am::G::k14x ? 0xffff : 0;
        b.cores_per_cluster = cb.mg == am::G::k14x ? 12 : 8; // G14X: clusters of 8, 0, 4 and 12 cores
        b.vram_pa = kVramPa, b.vram_bytes = kVramBytes;
        Platform p = agx_fake::platform(e.ph);
        p.ctx = &e, p.delay_us = f_delay, p.now_us = f_now;
        Link l;
        l.ctx = &e, l.send = l_send, l.recv = l_recv, l.sgx_read64 = l_sgx, l.crashed = l_crashed;
        const char* why = nullptr;
        ok = fw.init(p, l, b, &why);
        if (!ok) std::printf("init: %s\n", why ? why : "?");
        // RTKit buffers come between init and start
        uint64_t iova = 0;
        uint8_t* cpu = nullptr;
        check(ok && fw.rtkit_buf(0x8000, iova, cpu) && cpu, "RTKit buffer");
        if (ok) check(iova >= 0xffffffae00000000ull && iova < 0xffffffae10000000ull, "RTKit buffer range", iova);
        ok = ok && fw.start(&why);
        if (!ok) std::printf("start: %s\n", why ? why : "?");
        return ok;
    }
};

// ---------------------------------------------------------------------------------------------------------------
// Checks

void test_boot(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    const bool g14x = r.c->mg == am::G::k14x;
    // Messages: initdata on 0x20, then device control and firmware kick doorbells (gpu.rs:1233-1253)
    check(f.sent.size() >= 3, "boot messages", f.sent.size());
    if (f.sent.size() >= 3) {
        EQ(f.sent[0].first, 0x20, "MSG_INIT endpoint");
        EQ(f.sent[0].second >> 48, 0x81, "MSG_INIT type");
        EQ(f.sent[1].first, 0x21, "doorbell endpoint");
        EQ(f.sent[1].second, (0x83ull << 48) | 0x11, "device control doorbell");
        EQ(f.sent[2].second, (0x83ull << 48) | 0x10, "firmware kick doorbell");
    }
    check(f.booted, "fake firmware found its channels");
    // Initialize is the first device control message (channels.rs:162: 0x19, from 13.3 on 0x1a)
    check(!f.dc.empty(), "device control message taken");
    if (!f.dc.empty()) EQ(f.dc[0][0], r.c->mv == am::V::k13_5 ? 0x1a : 0x19, "Initialize tag");
    // TTB slots: firmware VM in 0, gpu-srv in 1 with its ASID; the firmware half in slot 1 only on G14X
    EQ(e.ttb(0, 1), e.pt_pa | 1, "slot 0 TTB1 is the bootloader's root");
    check(e.ttb(0, 0) & 1, "slot 0 TTB0 valid");
    EQ(e.ttb(1, 0) >> 48, kUserSlot, "slot 1 ASID");
    check(e.ttb(1, 0) & 1, "slot 1 TTB0 valid");
    EQ(e.ttb(1, 1), g14x ? (e.pt_pa | 1 | uint64_t{kUserSlot} << 48) : 0, "slot 1 TTB1");
    for (uint32_t s = 2; s < 64; ++s) check(!e.ttb(s, 0) && !e.ttb(s, 1), "unused slots clear", s);
    // InitData through m1n1's layout
    am::Layout id = f.lay("InitData");
    std::vector<uint8_t> b(id.size);
    check(e.rd(0, f.initdata, b.data(), b.size()), "InitData mapped in the firmware VM", f.initdata);
    EQ(am::get(id, b.data(), "uat_page_size"), 0x4000, "uat_page_size");
    EQ(am::get(id, b.data(), "uat_page_bits"), 14, "uat_page_bits");
    EQ(am::get(id, b.data(), "uat_num_levels"), 3, "uat_num_levels");
    const uint32_t shift[3] = {36, 25, 14}, n[3] = {8, 2048, 2048};
    for (int i = 0; i < 3; ++i) {
        const std::string p = "uat_level_info[" + std::to_string(i) + "].";
        EQ(am::get(id, b.data(), p + "index_shift"), shift[i], "level index_shift");
        EQ(am::get(id, b.data(), p + "num_entries"), n[i], "level num_entries");
        EQ(am::get(id, b.data(), p + "index_mask"), uint64_t{n[i] - 1} << shift[i], "level index_mask");
        EQ(am::get(id, b.data(), p + "phys_mask"), ((1ull << r.chip->uat_oas) - 1) & ~0x3fffull, "level phys_mask");
    }
    EQ(am::get(id, b.data(), "host_mapped_fw_allocations"), 1, "host_mapped_fw_allocations");
    if (r.c->mv == am::V::k13_5) EQ(am::get(id, b.data(), "ver_info[0]"), g14x ? 0xb390 : 0x6ba0, "ver_info");
    // Globals and HwDataB are copies of the blobs, the latter with the MMIO windows
    std::vector<uint8_t> gl(e.glob.size());
    check(e.rd(0, f.region_c, gl.data(), gl.size()), "globals mapped");
    am::Layout rbl = f.lay("InitData_RegionB");
    std::vector<uint8_t> rb(rbl.size);
    e.rd(0, f.region_b, rb.data(), rb.size());
    const uint64_t hwb = am::get(rbl, rb.data(), "hwdata_b_addr");
    EQ(am::get(rbl, rb.data(), "hwdata_b_addr2"), hwb, "hwdata_b twice");
    am::Layout hl = f.lay("AGXHWDataB");
    std::vector<uint8_t> h(hl.size);
    check(e.rd(0, hwb, h.data(), h.size()), "HwDataB mapped");
    EQ(am::get(hl, h.data(), "chip_id"), r.chip->chip_id, "HwDataB chip_id kept");
    uint32_t maps = 0;
    for (int i = 0; i < 0x20; ++i) {
        const std::string p = "io_mappings[" + std::to_string(i) + "].";
        if (!hl.find(p + "phys_addr") || !am::get(hl, h.data(), p + "phys_addr")) continue;
        ++maps;
        uint64_t pa = 0;
        const uint64_t va = am::get(hl, h.data(), p + "virt_addr"), phys = am::get(hl, h.data(), p + "phys_addr");
        check(e.xlate(0, va, pa) && pa == phys, "io_mapping resolves to its registers", va, pa);
    }
    check(maps >= 8, "io_mappings filled", maps);
    if (g14x) {
        uint64_t pa = 0;
        const uint64_t sram = am::get(hl, h.data(), "sgx_sram_ptr");
        check(e.xlate(0, sram, pa) && pa == 0x404d60000ull, "G14X SRAM window", sram, pa);
    }
    // Buffer manager control: one page at both addresses (gpu.rs:487-500)
    uint64_t lo = 0, hi = 0;
    EQ(am::get(rbl, rb.data(), "buffer_mgr_ctl_gpu_addr"), 0x2000000000ull, "buffer_mgr_ctl_gpu_addr");
    EQ(am::get(rbl, rb.data(), "buffer_mgr_ctl_addr"), 0xffffffaeffff0000ull, "buffer_mgr_ctl_addr");
    check(e.xlate(0, 0x2000000000ull, lo) && e.xlate(0, 0xffffffaeffff0000ull, hi) && lo == hi, "buffer manager control",
          lo, hi);
    // Firmware status points at the FwCtl channel
    am::Layout fs = f.lay("InitData_FWStatus");
    std::vector<uint8_t> st(fs.size);
    check(e.rd(0, f.fw_status, st.data(), st.size()), "fw_status mapped");
    check(am::get(fs, st.data(), "fwctl_channel.state_addr") != 0, "fwctl channel");
    // Stamps start at slot << 24 (event.rs:150-165)
    uint64_t pa;
    check(e.xlate(1, 0x7fffff8000ull, pa), "dummy page of HwDataB.unk_30 in the gpu-srv VM");
}

struct Inputs {
    enc::Pass p;
    enc::PassWords w;
    uint64_t color_off = 0x4000, zs_off = 0x200000;
};

void make_inputs(Inputs& in, uint32_t ncolor, bool zs, uint32_t oq) {
    in.p.width = 1000, in.p.height = 600, in.p.samples = 1, in.p.ncolor = ncolor;
    for (uint32_t i = 0; i < ncolor; ++i) {
        in.p.color[i].fmt = gpu::pipe::PipeFmt::kR8G8B8A8Unorm;
        in.p.color[i].mem = {in.color_off + i * 0x280000, 1000ull * 600 * 4};
    }
    if (zs) {
        in.p.zs.fmt = gpu::pipe::PipeFmt::kZ32Float;
        in.p.zs.mem = {in.zs_off, 1000ull * 600 * 4};
    }
    in.p.tib.tile_px = 32 * 32;
    enc::PassWords& w = in.w;
    w.vdm = 0x2'0000'4000ull, w.scissors = 0x2'0000'8000ull, w.depth_bias = 0x2'0000'c000ull;
    w.eot_usc = 0x8'1000, w.eot_counts = 0x1234, w.bg_usc = 0x8'2000, w.bg_counts = 0x2345;
    w.partial_bg_usc = 0x8'3000, w.partial_bg_counts = 0x3456;
    w.zls.control = 0x1d00ull, w.zls.z_base = zs ? 0x4'0020'0000ull : 0, w.zls.s_base = zs ? 0x4'0030'0000ull : 0;
    w.zls.z_stride = 0x4001, w.zls.s_stride = 0x8001, w.zls.pixels = 0x257'3e7, w.zls.bg_depth = 0x3f800000;
    w.zls.bg_vals = 0x342;
    w.oq_slots = oq, w.samples = 1, w.sample_bytes = 8, w.sample_ctl = 0x88;
}

const FakeFw::Cmd* find_cmd(const FakeFw& f, const char* cls, size_t from = 0) {
    for (size_t i = from; i < f.cmds.size(); ++i)
        if (f.cmds[i].cls == cls) return &f.cmds[i];
    return nullptr;
}

std::map<uint32_t, uint64_t> regs(const FakeFw::Cmd& c, const char* count_path) {
    std::map<uint32_t, uint64_t> m;
    const uint32_t n = static_cast<uint32_t>(c.get(count_path));
    check(n > 0 && n <= 128, "register count", n);
    for (uint32_t i = 0; i < n && i < 128; ++i) {
        const std::string p = "registers[" + std::to_string(i) + "].";
        m[static_cast<uint32_t>(c.get(p + "number"))] = c.get(p + "data");
    }
    return m;
}

uint32_t fbits(float x) {
    uint32_t b;
    std::memcpy(&b, &x, 4);
    return b;
}

void test_render(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    const bool g14x = r.c->mg == am::G::k14x, g13 = r.c->mg == am::G::k13;
    Inputs in;
    make_inputs(in, 1, true, 3);
    // Pass memory of the encoder: mapped where it claims, zero copy
    uint64_t va = 0;
    uint8_t* cpu = nullptr;
    check(r.fw.pass_alloc(0x5000, 0x100, false, va, cpu), "pass memory");
    uint64_t pa = 0;
    check(e.xlate(1, va, pa) && e.ph.at(pa) == cpu, "pass memory resolves to its CPU page", va, pa);
    check(e.xlate(1, va + 0x4800, pa) && e.ph.at(pa) == cpu + 0x4800, "pass memory second page", va);
    check(r.fw.pass_alloc(0x100, 0x80, true, va, cpu) && va >= 0x100000000ull && va < 0x200000000ull,
          "USC pass memory in the 4 GiB window", va);
    const size_t c0 = f.cmds.size();
    uint64_t seq = 0;
    const char* why = nullptr;
    const bool ok = r.fw.submit_render(in.p, in.w, seq, &why);
    check(ok, why ? why : "submit_render");
    EQ(seq, 1, "first fence");
    check(r.fw.passed(seq), "render passed once the firmware ran it");
    const FakeFw::Cmd* ta = find_cmd(f, "WorkCommandTA", c0);
    const FakeFw::Cmd* d3 = find_cmd(f, "WorkCommand3D", c0);
    const FakeFw::Cmd* bar = find_cmd(f, "WorkCommandBarrier", c0);
    check(ta && d3 && bar, "TA, barrier and 3D commands ran");
    if (!ta || !d3 || !bar) return;
    check(find_cmd(f, "WorkCommandInitBM", c0) != nullptr, "buffer manager initialised on first use");
    // Fragment waits for the vertex stamp it is given (queue/render.rs barrier)
    EQ(bar->get("wait_value"), ta->get("struct_3.stamp_value"), "barrier waits for the TA stamp");
    EQ(bar->get("stamp_addr"), ta->get("struct_3.stamp2_addr"), "barrier on the TA firmware stamp");
    EQ(ta->get("ev_3d"), d3->get("struct_7.ev_3d"), "TA names the 3D stamp slot");
    EQ(ta->get("stamp_value"), d3->get("struct_7.stamp_value"), "TA names the 3D stamp value");
    EQ(ta->get("buffer_mgr_addr"), d3->get("buffer_mgr_addr"), "one buffer manager");
    EQ(ta->get("buf_thing_addr"), d3->get("buf_thing_addr"), "one scene");
    EQ(ta->get("context_id"), kUserSlot, "TA VM slot");
    EQ(d3->get("context_id"), kUserSlot, "3D VM slot");
    EQ(d3->get("tile_count"), 32 * 19, "tile count");
    EQ(d3->get("merge_upper_x"), fbits(1.732051f / 1000), "merge_upper_x");
    EQ(d3->get("merge_upper_y"), fbits(1.732051f / 600), "merge_upper_y");
    EQ(ta->get("client_sequence"), kQueueId, "client sequence");
    if (r.c->mv == am::V::k13_5) {
        EQ(d3->get("counter") + 1, ta->get("counter"), "TA counter follows the 3D counter");
    }
    const uint32_t te_screen = (18u << 12) | 31u;
    if (!g14x) {
        EQ(ta->get("struct_2.encoder_addr"), in.w.vdm, "VDM stream");
        EQ(ta->get("struct_2.pipeline_base"), uva::kUscBase, "TA USC base");
        EQ(ta->get("tiling_params.x_max"), 999, "x_max");
        EQ(ta->get("tiling_params.y_max"), 599, "y_max");
        EQ(ta->get("tiling_params.tile_count"), te_screen, "te_screen");
        EQ(ta->get("tiling_params.x_blocks"), 3 * 8 | (2 * 8) << 9 | 8 << 18, "te_mtile1");
        EQ(ta->get("tiling_params.y_blocks"), 3 * 8 | (2 * 8) << 9 | 8 << 18, "te_mtile2");
        if (g13) EQ(ta->get("struct_2.core_mask") & 0xffffffff, 0xff, "core mask");
        EQ(d3->get("struct_2.scissor_array"), in.w.scissors, "scissors");
        EQ(d3->get("struct_2.depth_bias_array"), in.w.depth_bias, "depth bias");
        EQ(d3->get("struct_2.depth_flags"), in.w.zls.control, "ZLS control");
        EQ(d3->get("struct_2.depth_buffer_ptr1"), in.w.zls.z_base, "Z load");
        EQ(d3->get("struct_2.depth_buffer_ptr2"), in.w.zls.z_base, "Z store");
        EQ(d3->get("struct_2.stencil_buffer_ptr1"), in.w.zls.s_base, "S load");
        EQ(d3->get("struct_2.stencil_buffer_ptr2"), in.w.zls.s_base, "S store");
        EQ(d3->get("struct_2.depth_dimensions"), in.w.zls.pixels, "ZLS pixels");
        EQ(d3->get("struct_2.clear_pipeline.address"), in.w.bg_usc | 4, "background program");
        EQ(d3->get("struct_2.clear_pipeline.pipeline_bind"), in.w.bg_counts, "background counts");
        EQ(d3->get("struct_1.store_pipeline_addr"), in.w.eot_usc | 4, "end of tile program");
        EQ(d3->get("struct_1.store_pipeline_bind"), in.w.eot_counts, "end of tile counts");
        EQ(d3->get("struct_1.depth_clear_val1"), in.w.zls.bg_depth, "clear depth");
        EQ(d3->get("struct_1.tile_counts"), te_screen, "3D tile counts");
        EQ(d3->get("struct_2.pipeline_base"), uva::kUscBase, "3D USC base");
        EQ(d3->get("struct_2.aux_fb.width"), 1000, "aux width");
        const uint64_t oq = d3->get("struct_2.visibility_result_buffer");
        EQ(d3->get("struct_3.visibility_result_buffer"), oq, "occlusion buffer twice");
        std::vector<uint8_t> z(3 * 8, 0xee);
        check(e.rd(1, oq, z.data(), z.size()) && std::all_of(z.begin(), z.end(), [](uint8_t x) { return !x; }),
              "occlusion slots zeroed and mapped", oq);
    } else {
        auto t = regs(*ta, "register_count");
        EQ(t[0x1c880], in.w.vdm, "VDM stream register");
        EQ(t[0x10061], uva::kUscBase, "TA USC base register");
        EQ(t[0x10129], 999 | 599 << 16, "TA extent register");
        EQ(t[0x101b9], te_screen, "te_screen register");
        EQ(t[0x10139], in.w.sample_ctl, "multisample register");
        auto d = regs(*d3, "struct_3.register_count");
        EQ(d[0x15109], in.w.scissors, "scissor register");
        EQ(d[0x15101], in.w.depth_bias, "depth bias register");
        EQ(d[0x15319], in.w.zls.control, "ZLS control register");
        EQ(d[0x15329], in.w.zls.z_base, "Z load register");
        EQ(d[0x15339], in.w.zls.s_base, "S load register");
        EQ(d[0x15401], in.w.zls.z_stride, "Z stride register");
        EQ(d[0x15321], in.w.zls.pixels, "ZLS pixels register");
        EQ(d[0x15381], in.w.eot_usc | 4, "end of tile register");
        EQ(d[0x15371], in.w.bg_usc | 4, "background register");
        EQ(d[0x15369], in.w.bg_counts, "background counts register");
        EQ(d[0x10069], uva::kUscBase, "3D USC base register");
        EQ(d[0x15211], 600ull << 32 | 1000, "3D extent register");
        std::vector<uint8_t> z(3 * 8, 0xee);
        check(e.rd(1, d[0x15311], z.data(), z.size()) && std::all_of(z.begin(), z.end(), [](uint8_t x) { return !x; }),
              "occlusion slots zeroed and mapped", d[0x15311]);
        EQ(d3->get("struct_3.registers_addr"), d3->va + d3->l.find("registers[0].number")->offset, "3D registers_addr");
    }
    // Partial renders reload everything and store as the end of tile does
    EQ(d3->get("struct_3.reload_pipeline.address"), in.w.partial_bg_usc | 4, "partial background");
    EQ(d3->get("struct_3.partial_store_pipeline.address"), in.w.eot_usc | 4, "partial end of tile");
    EQ(d3->get("struct_3.depth_flags"), in.w.zls.control, "partial ZLS control");
    EQ(d3->get("struct_3.depth_dimensions"), in.w.zls.pixels, "partial ZLS pixels");
    // Microsequences: start, wait for idle, finalize with the branch back to start, end (microsequence.py)
    for (const FakeFw::Cmd* c : {ta, d3}) {
        const bool is_ta = c == ta;
        check(c->ms.size() == 4, "microsequence of four operations", c->ms.size());
        if (c->ms.size() != 4) continue;
        EQ(c->ms[0].cls == (is_ta ? "StartTACmd" : "Start3DCmd"), 1, "starts the pipe");
        EQ(c->ms[1].cls == (g14x ? "Wait2Cmd" : "WaitForInterruptCmd"), 1, "waits for the pipe");
        EQ(c->ms[2].cls == (is_ta ? "FinalizeTACmd" : "Finalize3DCmd"), 1, "finalizes");
        EQ(c->ms[3].cls == "EndCmd", 1, "ends");
        const am::Op& fin = c->ms[2];
        const uint8_t* fb = c->msb.data() + fin.offset;
        EQ(static_cast<int32_t>(am::get(fin.layout, fb, "restart_branch_offset")), -static_cast<int32_t>(fin.offset),
           "branch back to start");
        EQ(am::get(fin.layout, fb, "stamp_value"), c->get(is_ta ? "struct_3.stamp_value" : "struct_7.stamp_value"),
           "finalize stamp value");
        EQ(am::get(fin.layout, fb, "stamp_addr"), c->get(is_ta ? "struct_3.stamp2_addr" : "struct_7.stamp2_addr"),
           "finalize stamp address");
        const am::Op& s = c->ms[0];
        const uint8_t* sb = c->msb.data() + s.offset;
        EQ(am::get(s.layout, sb, "context_id"), kUserSlot, "start VM slot");
        if (!is_ta) {
            EQ(am::get(s.layout, sb, "num_attachments"), 2, "attachments");
            const uint64_t a0 = am::get(s.layout, sb, "attachments[0].address");
            EQ(am::get(s.layout, sb, "attachments[0].size"), (1000ull * 600 * 4 + 127) / 128, "attachment size");
            uint64_t apa = 0;
            check(e.xlate(1, a0, apa) && apa == kVramPa + in.color_off, "colour target resolves to video memory", a0, apa);
            EQ(am::get(s.layout, sb, "workitem_ptr"), c->va, "start names its work item");
        } else {
            EQ(am::get(s.layout, sb, "buffer_mgr_addr"), c->get("buffer_mgr_addr"), "start TA buffer manager");
        }
    }
    // The run messages name the queues and the heads past the commands
    check(f.runs.size() >= 2, "run messages", f.runs.size());
}

void test_compute_order(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    const bool g14x = r.c->mg == am::G::k14x;
    enc::ComputePass cp;
    uint64_t va = 0;
    uint8_t* cpu = nullptr;
    check(r.fw.pass_alloc(0x200, 0x100, false, va, cpu), "CDM memory");
    cp.cdm = va, cp.tail = cpu + 0x40, cp.dispatches = 1;
    const size_t c0 = f.cmds.size();
    uint64_t seq = 0;
    const char* why = nullptr;
    check(r.fw.submit_compute(cp, seq, &why), why ? why : "submit_compute");
    check(r.fw.passed(seq), "compute passed");
    const FakeFw::Cmd* cc = find_cmd(f, "WorkCommandCP", c0);
    check(cc != nullptr, "compute command ran");
    if (!cc) return;
    // After the previous render: a barrier on the 3D stamp first
    const FakeFw::Cmd* b = find_cmd(f, "WorkCommandBarrier", c0);
    const FakeFw::Cmd* last3d = nullptr;
    for (const auto& c : f.cmds)
        if (c.cls == "WorkCommand3D") last3d = &c;
    check(b && last3d && b < cc, "compute waits for the render before it");
    if (b && last3d) EQ(b->get("wait_value"), last3d->get("struct_7.stamp_value"), "barrier on the last 3D stamp");
    if (!g14x) {
        EQ(cc->get("compute_info.encoder"), cp.cdm, "CDM stream");
        EQ(cc->get("compute_info.pipeline_base"), uva::kUscBase, "CP USC base");
    } else {
        auto m = regs(*cc, "register_count");
        EQ(m[0x1a420], cp.cdm, "CDM stream register");
        EQ(m[0x10071], uva::kUscBase, "CP USC base register");
    }
    EQ(cc->get("compute_info2.encoder_end"), va + 0x40, "CDM stream end");
    EQ(cc->get("job_meta.stamp_value") - last3d->get("struct_7.stamp_value") != 0, 1, "own stamp");
    check(cc->ms.size() == 4 && cc->ms[0].cls == "StartComputeCmd" && cc->ms[2].cls == "FinalizeComputeCmd",
          "compute microsequence");
    // A render after compute waits for it on the vertex queue
    const uint64_t cval = cc->get("job_meta.stamp_value");
    Inputs in;
    make_inputs(in, 1, false, 0);
    const size_t c1 = f.cmds.size();
    check(r.fw.submit_render(in.p, in.w, seq, &why), "render after compute");
    check(r.fw.passed(seq), "render after compute passed");
    bool waits = false;
    for (size_t i = c1; i < f.cmds.size(); ++i)
        if (f.cmds[i].cls == "WorkCommandBarrier" && f.cmds[i].get("wait_value") == cval)
            waits = true;
    check(waits, "vertex work waits for the compute stamp");
}

void test_memory(Rig& r) {
    Env& e = r.e;
    uint64_t pa = 0;
    // Video memory keeps the carveout's page phase
    for (uint64_t off : {uint64_t{0}, uint64_t{0x1234}, kVramBytes - 4}) {
        const uint64_t va = r.fw.vram_va(off);
        check(e.xlate(1, va, pa) && pa == kVramPa + off, "video memory offset resolves", va, pa);
    }
    // Shader code inside the USC window, 128-byte aligned
    uint64_t cva = 0;
    uint8_t* ccpu = nullptr;
    check(r.fw.code_alloc(300, cva, ccpu) && !(cva & 127) && cva >= uva::kUscBase && cva - uva::kUscBase < (1ull << 32),
          "code in the USC window", cva);
    check(e.xlate(1, cva, pa) && e.ph.at(pa) == ccpu, "code resolves to its CPU view");
    r.fw.code_free(cva);
    // System memory taken for gpu-srv
    uint64_t off = 0;
    uint8_t* scpu = nullptr;
    check(r.fw.sys_take(3 * kPg + 100, off, scpu), "sys_take");
    check(off >= r.fw.sys_off_base(), "sys offsets past video memory", off);
    for (uint64_t o : {uint64_t{0}, kPg + 8, 3 * kPg + 50}) {
        const uint64_t va = r.fw.vram_va(off + o);
        check(e.xlate(1, va, pa) && e.ph.at(pa) == scpu + o, "sys memory resolves", va, pa);
    }
    check(r.fw.cpu(off + 16) == scpu + 16, "CPU view of sys memory");
    const uint64_t sva = r.fw.vram_va(off);
    r.fw.sys_give(off);
    check(!e.xlate(1, sva, pa), "sys memory unmapped after give", sva);
    // Shared buffers: the caller's pages in contiguous 16 KiB groups
    std::vector<uint64_t> bus;
    for (uint64_t g = 0; g < 2; ++g)
        for (uint64_t i = 0; i < 4; ++i) bus.push_back(0x7'0000'0000ull + g * 0x100000 + i * 4096);
    uint8_t dummy[8];
    check(r.fw.sys_map(bus.data(), 8, 4096, dummy, off), "sys_map");
    for (uint32_t i = 0; i < 8; ++i) {
        const uint64_t va = r.fw.vram_va(off + i * 4096ull + 12);
        check(e.xlate(1, va, pa) && pa == bus[i] + 12, "shared buffer page resolves", va, pa);
    }
    r.fw.sys_unmap(off);
    bus[1] += 4096; // a broken group cannot be mapped
    check(!r.fw.sys_map(bus.data(), 8, 4096, dummy, off), "non-contiguous group refused");
}

void test_stamps(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    // Three renders: fences in order, stamps step by 0x100 per command
    Inputs in;
    make_inputs(in, 1, false, 0);
    uint64_t seq[3] = {};
    const char* why = nullptr;
    f.run = false;
    for (auto& s : seq) check(r.fw.submit_render(in.p, in.w, s, &why), "queued render");
    check(seq[1] == seq[0] + 1 && seq[2] == seq[1] + 1, "fences in order");
    check(!r.fw.passed(seq[0]), "not passed while the firmware holds it");
    EQ(r.fw.pending(), 3, "three outstanding");
    const size_t c0 = f.cmds.size();
    f.run = true;
    fw_tick(e);
    check(r.fw.wait(seq[2], 100), "wait for the last");
    check(r.fw.passed(seq[0]) && r.fw.passed(seq[1]), "earlier ones passed too");
    EQ(r.fw.pending(), 0, "nothing outstanding");
    std::vector<uint32_t> v3d;
    for (size_t i = c0; i < f.cmds.size(); ++i)
        if (f.cmds[i].cls == "WorkCommand3D") v3d.push_back(static_cast<uint32_t>(f.cmds[i].get("struct_7.stamp_value")));
    check(v3d.size() == 3, "three 3D commands", v3d.size());
    for (size_t i = 1; i < v3d.size(); ++i) EQ(v3d[i] - v3d[i - 1], 0x100, "3D stamp steps by 0x100");
    // The firmware is told about outstanding work and retired work (gpu.rs:1142-1155)
    am::Layout rc = f.lay("InitData_RegionC");
    EQ(e.r32(f.region_c + rc.find("unk_atomic")->offset), 0, "pending_submissions back to 0");
}

void test_grow_tvb(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    const FakeFw::Cmd* ta = nullptr;
    for (const auto& c : f.cmds)
        if (c.cls == "WorkCommandTA") ta = &c;
    if (!ta) return check(false, "a TA command for GrowTVB");
    am::Layout bm = f.lay("BufferManagerInfo"), bc = f.lay("BufferManagerBlockControl");
    std::vector<uint8_t> b(bm.size);
    e.rd(0, ta->get("buffer_mgr_addr"), b.data(), b.size());
    const uint64_t ctl = am::get(bm, b.data(), "block_ctl_addr");
    const uint32_t before = e.r32(ctl + bc.find("total")->offset);
    EQ(am::get(bm, b.data(), "block_size"), 0x20000, "TVB block size");
    // GrowTVB {vm_id, bm_id, counter} (channels.py GrowTVBMsg)
    std::vector<uint8_t> m(0x38, 0);
    m[0] = 7, m[4] = kUserSlot, m[8] = 0, m[12] = 42;
    const size_t d0 = f.dc.size();
    post_event(e, m);
    r.fw.poll();
    fw_tick(e);
    EQ(e.r32(ctl + bc.find("total")->offset), before + 10, "ten more blocks");
    EQ(e.r32(ctl + bc.find("wptr")->offset), before + 10, "block write pointer");
    check(f.dc.size() == d0 + 1, "GrowTVBAck sent", f.dc.size() - d0);
    if (f.dc.size() == d0 + 1) {
        am::Layout a = f.lay("DC_GrowTVBAck");
        const uint8_t* x = f.dc.back().data();
        EQ(am::get(a, x, "msg_type"), r.c->mv == am::V::k13_5 ? 0x0e : 0x0d, "GrowTVBAck tag");
        EQ(am::get(a, x, "unk_4"), 1, "GrowTVBAck unk_4");
        EQ(am::get(a, x, "vm_id"), kUserSlot, "GrowTVBAck vm");
        EQ(am::get(a, x, "counter"), 42, "GrowTVBAck counter");
    }
    // The new blocks are mapped in the gpu-srv VM at the pages the list names
    std::vector<uint8_t> bl(8);
    const uint32_t nb = before + 9;
    e.rd(kUserSlot, am::get(bm, b.data(), "block_list_addr") + nb * 8ull, bl.data(), 8);
    uint32_t page;
    std::memcpy(&page, bl.data(), 4);
    uint64_t pa = 0;
    check(page && e.xlate(kUserSlot, uint64_t{page} << 15, pa), "new TVB block mapped", page);
}

// A frame still running asks for more TVB and gpu-srv submits nothing more: service() answers it (gpu-srv calls it
// through hw_rest while idle), the frame finishes
void test_grow_held(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    Inputs in;
    make_inputs(in, 1, false, 0);
    uint64_t seq = 0;
    const char* why = nullptr;
    f.run = false;
    check(r.fw.submit_render(in.p, in.w, seq, &why), "held render");
    const FakeFw::Cmd* ta = nullptr;
    for (const auto& c : f.cmds)
        if (c.cls == "WorkCommandTA") ta = &c;
    if (!ta) return check(false, "a TA command");
    am::Layout bm = f.lay("BufferManagerInfo"), bc = f.lay("BufferManagerBlockControl");
    std::vector<uint8_t> b(bm.size);
    e.rd(0, ta->get("buffer_mgr_addr"), b.data(), b.size());
    const uint64_t ctl = am::get(bm, b.data(), "block_ctl_addr");
    const uint32_t before = e.r32(ctl + bc.find("total")->offset);
    std::vector<uint8_t> m(0x38, 0);
    m[0] = 7, m[4] = kUserSlot, m[12] = 43;
    const size_t d0 = f.dc.size();
    post_event(e, m);
    check(!r.fw.service(), "frame still running");
    fw_tick(e);
    EQ(e.r32(ctl + bc.find("total")->offset), before + 10, "blocks grown mid-frame");
    check(f.dc.size() == d0 + 1 && am::get(f.lay("DC_GrowTVBAck"), f.dc.back().data(), "counter") == 43,
          "GrowTVBAck without a submit or wait");
    check(!r.fw.passed(seq) || r.fw.lost(), "frame held until the firmware runs it");
    f.run = true;
    fw_tick(e);
    check(r.fw.service(), "idle once the frame finished");
    check(r.fw.passed(seq), "held render passed");
}

// gpu-srv waits on the mailbox interrupt (FbDev::wake_irq) and services the firmware from it (hw_irq): a GrowTVB
// is answered at the first wake and lowers the line; a burst beyond one service keeps it raised for the next
void test_irq_wake(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    Inputs in;
    make_inputs(in, 1, false, 0);
    uint64_t seq = 0;
    const char* why = nullptr;
    f.run = false;
    check(r.fw.submit_render(in.p, in.w, seq, &why), "held render for the interrupt");
    r.fw.service();
    check(!e.line(), "line low before the event");
    std::vector<uint8_t> m(0x38, 0);
    m[0] = 7, m[4] = kUserSlot, m[12] = 44;
    const size_t d0 = f.dc.size();
    post_event(e, m);
    check(e.line(), "event raises the line");
    uint32_t wakes = 0;
    for (; e.line() && wakes < 8; ++wakes) r.fw.service();
    EQ(wakes, 1, "one wake answers GrowTVB");
    check(f.dc.size() == d0 + 1 && am::get(f.lay("DC_GrowTVBAck"), f.dc.back().data(), "counter") == 44,
          "GrowTVBAck from the interrupt");
    for (uint32_t i = 0; i < 100; ++i) e.mbox.push_back({kEpFirmware, 0});
    r.fw.service();
    check(e.line(), "a burst keeps the line raised");
    for (wakes = 0; e.line() && wakes < 8; ++wakes) r.fw.service();
    EQ(wakes, 1, "the next wake drains the burst");
    f.run = true;
    fw_tick(e);
    r.fw.service();
    check(r.fw.passed(seq), "held render passed after the interrupt");
}

void test_fault(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    const bool v135 = r.c->mv == am::V::k13_5;
    Inputs in;
    make_inputs(in, 1, false, 0);
    uint64_t seq = 0;
    const char* why = nullptr;
    f.run = false;
    check(r.fw.submit_render(in.p, in.w, seq, &why), "render to fault");
    // The firmware halts with the culprit in pending_stamps (gpu.rs:1005-1105): the 3D slot is 1
    const FakeFw::Cmd* last3d = nullptr;
    for (const auto& c : f.cmds)
        if (c.cls == "WorkCommand3D") last3d = &c;
    const uint32_t want = last3d ? static_cast<uint32_t>(last3d->get("struct_7.stamp_value")) + 0x100 : 0;
    am::Layout rc = f.lay("InitData_RegionC"), fs = f.lay("InitData_FWStatus");
    const uint32_t ps = rc.find("pending_stamps[0].info")->offset;
    e.w32(f.region_c + ps, 1u | (1u << (v135 ? 4 : 3)));
    e.w32(f.region_c + ps + 4, want);
    e.w32(f.fw_status + fs.find("halted")->offset, 1);
    e.fault_info = 1 | (0x1234ull << 30);
    e.fault_addr = 0x5678;
    const uint32_t failed = r.fw.stats().failed;
    std::vector<uint8_t> m(0x38, 0);
    post_event(e, m); // Fault
    check(r.fw.passed(seq), "faulted render retired");
    EQ(r.fw.stats().faults, 1, "fault counted");
    EQ(r.fw.stats().failed, failed + 1, "culprit failed");
    EQ(r.fw.stats().last_fault_addr, r.c->mg == am::G::k14x ? 0x5678ull << 6 : 0x1234ull << 6, "fault address");
    EQ(e.r32(f.fw_status + fs.find("halted")->offset), 0, "halted cleared");
    EQ(e.r32(f.fw_status + fs.find("resume")->offset), 1, "resume set");
    EQ(e.r32(f.region_c + ps), 0, "pending stamp consumed");
    check(!r.fw.lost(), "a recovered fault keeps the GPU");
    f.run = true;
    fw_tick(e);
}

void test_lost(Rig& r) {
    Env& e = r.e;
    e.fw.run = false;
    Inputs in;
    make_inputs(in, 1, false, 0);
    uint64_t seq = 0;
    const char* why = nullptr;
    check(r.fw.submit_render(in.p, in.w, seq, &why), "render that never completes");
    check(!r.fw.wait(seq, 50), "wait times out");
    check(r.fw.lost(), "device lost after the timeout");
    check(r.fw.passed(seq), "lost work counts as passed");
    check(r.fw.service(), "a lost device keeps nobody awake");
    check(!r.fw.submit_render(in.p, in.w, seq, &why), "no submits once lost");
}

// The hardware side of spilling: every present core asks the helper program for a stack of the size class, uses its
// blocks and gives them back; the buffer state lands in GPU memory
void serve_stacks(Rig& r, uint64_t arg, uint32_t dwords, const std::vector<uint8_t>& code, const char* what) {
    namespace sc = fb::apple_agx::scratch;
    Env& e = r.e;
    const bool g14x = r.c->mg == am::G::k14x;
    const uint32_t packed[3] = {0xff, g14x ? 0xffffu : 0u, 0};
    gpu::Vec<uint32_t> masks;
    check(sc::unpack_masks(packed, 3, g14x ? 4 : 1, g14x ? 12 : 8, masks), "core masks");
    const sc::Cores c{g14x ? 4u : 1u, g14x ? 12u : 8u, masks.data()};
    sc::Layout l;
    check(sc::layout(dwords, c, l), "stack layout");
    EQ(l.cores, g14x ? 24 : 8, "present cores");
    agxsim::Machine::StackHw hw;
    hw.code = &code, hw.va = arg;
    hw.buf.resize(l.blocks_off);
    check(e.rd(1, arg, hw.buf.data(), hw.buf.size()), "stack header mapped", arg);
    EQ(abi::rd_le32(hw.buf.data()), sc::kSubgroups, "SIMD groups per core");
    uint32_t served = 0;
    for (uint32_t k = 0; k < c.clusters; ++k)
        for (uint32_t i = 0; i < c.per_cluster; ++i) {
            if (!c.present(k, i)) continue;
            hw.core = c.index(k, i);
            uint32_t blocks[4] = {};
            const bool ok = agxsim::Machine::helper_request(hw, 0, sc::bucket(dwords), blocks);
            check(ok, (std::string(what) + ": stack for a core: " + hw.err).c_str(), hw.core);
            if (!ok) return;
            const uint32_t low = (l.block_bytes >> 8) - 1;
            for (uint32_t b = 0; b < 4; ++b) {
                if (b >= l.blocks) { EQ(blocks[b], 0, "unused block"); continue; }
                const uint64_t a = static_cast<uint64_t>(blocks[b] & ~low) << 8;
                uint64_t pa = 0;
                check(a >= arg + l.blocks_off && a + l.block_bytes <= arg + l.bytes && a % l.block_bytes == 0 &&
                          e.xlate(1, a, pa) && e.xlate(1, a + l.block_bytes - 1, pa), "stack block mapped in the buffer", a);
                EQ(blocks[b] & low, b ? 1u : (2u << l.log4) - 1, "block size bits");
            }
            check(agxsim::Machine::helper_request(hw, 1, 0, blocks), "stack given back", hw.core);
            ++served;
        }
    check(e.wr(1, arg, hw.buf.data(), hw.buf.size()), "stack state written back");
    const uint64_t last = arg + sc::kHdrBytes + uint64_t{hw.core} * sc::kCoreBytes;
    EQ(e.r32(last + sc::kCoreCounts + 4 * sc::bucket(dwords), 1), 1, "size class counted in GPU memory");
    EQ(e.r32(last + sc::kCoreMax, 1), 1, "most stacks in use");
    EQ(e.r32(last + sc::kCoreCur, 1), 0, "no stack left in use");
    EQ(served, l.cores, "every core served");
}

void test_scratch(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    const bool g14x = r.c->mg == am::G::k14x;
    Inputs in;
    make_inputs(in, 1, false, 0);
    in.w.scratch_vs = 40, in.w.scratch_fs = 300;
    size_t c0 = f.cmds.size();
    uint64_t seq = 0;
    const char* why = nullptr;
    check(r.fw.submit_render(in.p, in.w, seq, &why), why ? why : "spilling render");
    check(r.fw.passed(seq), "spilling render passed");
    const FakeFw::Cmd* ta = find_cmd(f, "WorkCommandTA", c0);
    const FakeFw::Cmd* d3 = find_cmd(f, "WorkCommand3D", c0);
    check(ta && d3, "spilling render ran");
    if (!ta || !d3) return;
    uint64_t vp, va, vc, fp, fa, fc;
    if (!g14x) {
        vp = ta->get("struct_2.helper_program"), va = ta->get("struct_2.helper_arg"), vc = ta->get("tiling_params.helper_cfg");
        fp = d3->get("struct_2.helper_program"), fa = d3->get("struct_2.helper_arg"), fc = d3->get("struct_1.helper_cfg");
    } else {
        auto mv = regs(*ta, "register_count"), mf = regs(*d3, "struct_3.register_count");
        vp = mv[0x11801], va = mv[0x11809], vc = mv[0x11f71], fp = mf[0x11821], fa = mf[0x11829], fc = mf[0x11f79];
    }
    // fw::RunVertex::uses_scratch through the driver's layout: m1n1 has it unnamed (render.rs:1329-1331)
    const fw::Layout* rvl = r.fw.layouts().get(fw::RunVertex::kSchema);
    check(rvl != nullptr, "RunVertex layout");
    if (rvl) EQ(fw::Obj(const_cast<uint8_t*>(ta->b.data()), ta->va, rvl).r32(fw::RunVertex::uses_scratch), 1, "vertex uses scratch");
    check((vp & 1) && vp == fp, "one helper program, low bit set", vp, fp);
    EQ(vc, 0, "vertex helper_cfg");
    EQ(fc, 0, "fragment helper_cfg");
    check(va && fa && va != fa, "stacks per stage", va, fa);
    const std::vector<uint8_t>& want = scratch_rig::helper_code();
    std::vector<uint8_t> code(want.size());
    check(e.rd(1, uva::kUscBase + (vp & ~1ull), code.data(), code.size()) && code == want, "helper program in the code heap", vp);
    serve_stacks(r, va, 40, code, "vertex");
    serve_stacks(r, fa, 300, code, "fragment");
    // Larger stacks replace the buffer, smaller ones reuse it
    in.w.scratch_vs = 0, in.w.scratch_fs = 2000;
    c0 = f.cmds.size();
    check(r.fw.submit_render(in.p, in.w, seq, &why) && r.fw.passed(seq), "larger stack");
    d3 = find_cmd(f, "WorkCommand3D", c0);
    ta = find_cmd(f, "WorkCommandTA", c0);
    uint64_t fa2 = 0;
    if (d3 && ta) {
        fa2 = g14x ? regs(*d3, "struct_3.register_count")[0x11829] : d3->get("struct_2.helper_arg");
        check(fa2 && fa2 != fa, "fragment stack replaced", fa2);
        EQ(g14x ? regs(*ta, "register_count")[0x11801] : ta->get("struct_2.helper_program"), 0, "no vertex helper");
        if (rvl) EQ(fw::Obj(const_cast<uint8_t*>(ta->b.data()), ta->va, rvl).r32(fw::RunVertex::uses_scratch), 0, "vertex without scratch");
        serve_stacks(r, fa2, 2000, code, "fragment grown");
    }
    in.w.scratch_fs = 100;
    c0 = f.cmds.size();
    check(r.fw.submit_render(in.p, in.w, seq, &why) && r.fw.passed(seq), "smaller stack");
    d3 = find_cmd(f, "WorkCommand3D", c0);
    if (d3) EQ(g14x ? regs(*d3, "struct_3.register_count")[0x11829] : d3->get("struct_2.helper_arg"), fa2, "fragment stack reused");
    // Compute
    enc::ComputePass cp;
    uint64_t cva = 0;
    uint8_t* cpu = nullptr;
    check(r.fw.pass_alloc(0x200, 0x100, false, cva, cpu), "CDM memory");
    cp.cdm = cva, cp.tail = cpu + 0x40, cp.dispatches = 1, cp.scratch = 600;
    c0 = f.cmds.size();
    check(r.fw.submit_compute(cp, seq, &why) && r.fw.passed(seq), why ? why : "spilling compute");
    const FakeFw::Cmd* cc = find_cmd(f, "WorkCommandCP", c0);
    if (!cc) return check(false, "spilling compute ran");
    uint64_t cpg, carg, ccfg;
    if (!g14x) {
        cpg = cc->get("compute_info.helper_program"), carg = cc->get("compute_info.helper_arg"), ccfg = cc->get("compute_info.helper_cfg");
    } else {
        auto m = regs(*cc, "register_count");
        cpg = m[0x11841], carg = m[0x11849], ccfg = m[0x11f81];
    }
    EQ(cpg, vp, "compute helper program");
    EQ(ccfg, 0, "compute helper_cfg");
    check(carg && carg != va && carg != fa2, "compute stack", carg);
    serve_stacks(r, carg, 600, code, "compute");
}

// Visibility slots the pipe hooks keep for query results: the command points at them, no per-pass copy
void test_query_slots(Rig& r) {
    FakeFw& f = r.e.fw;
    const bool g14x = r.c->mg == am::G::k14x;
    uint64_t off = 0;
    uint8_t* cpu = nullptr;
    check(r.fw.sys_take(0x4000, off, cpu), "query memory");
    const uint64_t va = r.fw.vram_va(off) + 0x100;
    Inputs in;
    make_inputs(in, 1, false, 5);
    in.w.oq_base = va;
    const size_t c0 = f.cmds.size();
    uint64_t seq = 0;
    const char* why = nullptr;
    check(r.fw.submit_render(in.p, in.w, seq, &why) && r.fw.passed(seq), why ? why : "render with query slots");
    const FakeFw::Cmd* d3 = find_cmd(f, "WorkCommand3D", c0);
    if (!d3) return check(false, "3D command");
    if (!g14x) {
        EQ(d3->get("struct_2.visibility_result_buffer"), va, "visibility buffer of the hooks");
        EQ(d3->get("struct_3.visibility_result_buffer"), va, "visibility buffer of the hooks, partial");
    } else {
        EQ(regs(*d3, "struct_3.register_count")[0x15311], va, "visibility register of the hooks");
    }
    r.fw.sys_give(off);
}

// Timer stamps: Timestamp operations after the start and after the wait (queue/render.rs:1025-1061, 514-551,
// queue/compute.rs:153-190), decoded with m1n1's TimestampCmd, into the stamps of the hooks
void check_ts_ops(const FakeFw::Cmd& c, uint64_t base, bool v13, const char* what) {
    check(c.ms.size() == 6 && c.ms[1].cls == "TimestampCmd" && c.ms[3].cls == "TimestampCmd", what, c.ms.size());
    if (c.ms.size() != 6) return;
    auto at = [&](const char* fld) { return c.va + c.l.find(fld)->offset; };
    for (const bool start : {true, false}) {
        const am::Op& op = c.ms[start ? 1 : 3];
        const uint8_t* ob = c.msb.data() + op.offset;
        auto get = [&](const char* fld) { return am::get(op.layout, ob, fld); };
        EQ(get("unk_3"), start ? 0x80u : 0u, "start flag");
        EQ(get("ts0_addr"), at("ts1"), "command time");
        EQ(get("ts_pointers_addr"), at("ts_pointers.start_addr"), "the command's stamp pointers");
        EQ(get("unk_addr"), at(start ? "ts_pointers.start_addr" : "ts_pointers.end_addr"), "its start or end pointer");
        EQ(get("user_ts_pointers_addr"), at("user_ts_pointers.start_addr"), "the user stamp pointers");
        EQ(get("cmdqueue_ptr"), am::get(c.ms[0].layout, c.msb.data() + c.ms[0].offset, "cmdqueue_ptr"), "work queue");
        if (v13) EQ(get("unk_ts_addr"), at("unk_ts"), "V13 stamp");
        EQ(get("uuid"), 0, "uuid");
    }
    EQ(c.get("user_ts_pointers.start_addr"), base, "start stamp of the hooks");
    EQ(c.get("user_ts_pointers.end_addr"), base + 8, "end stamp of the hooks");
    const am::Op& fin = c.ms[4];
    EQ(static_cast<int32_t>(am::get(fin.layout, c.msb.data() + fin.offset, "restart_branch_offset")),
       -static_cast<int32_t>(fin.offset), "branch back over the stamps");
}

void test_timestamps(Rig& r) {
    Env& e = r.e;
    FakeFw& f = e.fw;
    const bool v13 = r.c->mv == am::V::k13_5;
    uint64_t base = 0;
    uint8_t* cpu = nullptr;
    check(r.fw.stamp_take(0x400, base, cpu), "stamp memory");
    const uint64_t va = base + 0x200;
    uint64_t pa = 0;
    check(e.xlate(0, va, pa) && e.ph.at(pa) == cpu + 0x200, "stamps in the firmware VM", va);
    Inputs in;
    make_inputs(in, 1, false, 0);
    in.w.ts_base = va;
    size_t c0 = f.cmds.size();
    uint64_t seq = 0;
    const char* why = nullptr;
    check(r.fw.submit_render(in.p, in.w, seq, &why) && r.fw.passed(seq), why ? why : "render with stamps");
    const FakeFw::Cmd* ta = find_cmd(f, "WorkCommandTA", c0);
    const FakeFw::Cmd* d3 = find_cmd(f, "WorkCommand3D", c0);
    if (!ta || !d3) return check(false, "stamped commands");
    check_ts_ops(*ta, va, v13, "vertex microsequence with stamps");
    check_ts_ops(*d3, va + 16, v13, "fragment microsequence with stamps");
    uint64_t st[4];
    std::memcpy(st, cpu + 0x200, sizeof(st));
    check(st[0] && st[0] < st[1] && st[1] < st[2] && st[2] < st[3], "vertex then fragment stamps written", st[0], st[3]);
    // compute
    enc::ComputePass cp;
    uint64_t cva = 0;
    uint8_t* ccpu = nullptr;
    check(r.fw.pass_alloc(0x200, 0x100, false, cva, ccpu), "CDM memory");
    cp.cdm = cva, cp.tail = ccpu + 0x40, cp.dispatches = 1, cp.ts_base = va + 0x40;
    c0 = f.cmds.size();
    check(r.fw.submit_compute(cp, seq, &why) && r.fw.passed(seq), why ? why : "compute with stamps");
    const FakeFw::Cmd* cc = find_cmd(f, "WorkCommandCP", c0);
    if (!cc) return check(false, "stamped compute command");
    check_ts_ops(*cc, va + 0x40, v13, "compute microsequence with stamps");
    std::memcpy(st, cpu + 0x240, 16);
    check(st[0] && st[0] < st[1], "compute stamps written", st[0], st[1]);
    r.fw.stamp_give(base, 0x400);
}

// Multisampled renders: utile size and sample count, tile buffer blocks, sample size and PPP control in both
// commands (render.rs:384-403, 625-643, 728, 855, 1142, 1209), read through the driver's layouts
void test_msaa(Rig& r) {
    FakeFw& f = r.e.fw;
    const bool g14x = r.c->mg == am::G::k14x;
    struct C { uint32_t samples, tile_px, utile, blocks; };
    // 32x32 utiles for 32x32 tiles, 32x16 at 512 pixels; blocks of 2048 bytes for 8-byte samples
    const C cs[] = {{2, 32 * 32, 2u << 12 | 2u << 14 | 1u, 8}, {4, 32 * 16, 2u << 12 | 1u << 14 | 2u, 8}};
    const fw::Layouts& L = r.fw.layouts();
    for (const C& c : cs) {
        Inputs in;
        make_inputs(in, 1, true, 0);
        in.p.samples = c.samples, in.p.tib.tile_px = c.tile_px;
        in.w.samples = c.samples, in.w.sample_bytes = 8, in.w.sample_ctl = 0x8800 | c.samples;
        const size_t c0 = f.cmds.size();
        uint64_t seq = 0;
        const char* why = nullptr;
        check(r.fw.submit_render(in.p, in.w, seq, &why) && r.fw.passed(seq), why ? why : "multisampled render");
        const FakeFw::Cmd* ta = find_cmd(f, "WorkCommandTA", c0);
        const FakeFw::Cmd* d3 = find_cmd(f, "WorkCommand3D", c0);
        if (!ta || !d3) return check(false, "multisampled render ran");
        const fw::Obj rv{const_cast<uint8_t*>(ta->b.data()), ta->va, L.get(fw::RunVertex::kSchema)};
        const fw::Obj rf{const_cast<uint8_t*>(d3->b.data()), d3->va, L.get(fw::RunFragment::kSchema)};
        if (!rv.ok() || !rf.ok()) return check(false, "command layouts");
        EQ(rf.r32(fw::RunFragment::samples), c.samples, "3D samples");
        EQ(rf.r64(fw::RunFragment::ppp_multisamplectl), in.w.sample_ctl, "3D multisample control");
        EQ(rf.sub(fw::RunFragment::job_params3).r32(fw::FragJobParameters3::tib_blocks), c.blocks, "tile buffer blocks");
        if (!g14x) EQ(rf.sub(fw::RunFragment::job_params2).r32(fw::FragJobParameters2::tib_blocks), c.blocks, "job tile buffer blocks");
        else EQ(regs(*d3, "struct_3.register_count")[0x10051], c.blocks, "tile buffer blocks register");
        EQ(rf.sub(fw::RunFragment::job_params3).r32(fw::FragJobParameters3::sample_size), 8, "sample size");
        if (!g14x) {
            EQ(rv.sub(fw::RunVertex::job_params1).r64(fw::VtxJobParameters1::ppp_multisamplectl), in.w.sample_ctl,
               "TA multisample control");
            EQ(rv.sub(fw::RunVertex::job_params1).r32(fw::VtxJobParameters1::utile_config), c.utile, "TA utile config");
            EQ(rf.sub(fw::RunFragment::job_params1).r32(fw::FragJobParameters1::utile_config), c.utile, "3D utile config");
            EQ(rf.sub(fw::RunFragment::job_params1).r64(fw::FragJobParameters1::ppp_multisamplectl), in.w.sample_ctl,
               "3D job multisample control");
        } else {
            auto t = regs(*ta, "register_count"), d = regs(*d3, "struct_3.register_count");
            EQ(t[0x10139], in.w.sample_ctl, "TA multisample register");
            EQ(t[0x10149], c.utile, "TA utile register");
            EQ(d[0x10019], in.w.sample_ctl, "3D multisample register");
            EQ(d[0x10009], c.utile, "3D utile register");
        }
    }
    Inputs in;
    make_inputs(in, 1, false, 0);
    in.w.samples = 8;
    uint64_t seq = 0;
    const char* why = nullptr;
    check(!r.fw.submit_render(in.p, in.w, seq, &why) && why && std::strstr(why, "sample"), "8 samples refused");
}

// Layered renders: tilemap and TPC per layer, layer metadata, tile config bit 0 and the layer count in unk_28
// (queue/render.rs as submit.cc cites it)
void test_layers(Rig& r) {
    FakeFw& f = r.e.fw;
    const bool g14x = r.c->mg == am::G::k14x;
    const fw::Layouts& L = r.fw.layouts();
    for (uint32_t layers : {1u, 3u}) {
        Inputs in;
        make_inputs(in, 1, true, 0);
        in.p.layers = layers;
        const size_t c0 = f.cmds.size();
        uint64_t seq = 0;
        const char* why = nullptr;
        check(r.fw.submit_render(in.p, in.w, seq, &why) && r.fw.passed(seq), why ? why : "layered render");
        const FakeFw::Cmd* ta = find_cmd(f, "WorkCommandTA", c0);
        const FakeFw::Cmd* d3 = find_cmd(f, "WorkCommand3D", c0);
        if (!ta || !d3) return check(false, "layered render ran");
        const fw::Obj rv{const_cast<uint8_t*>(ta->b.data()), ta->va, L.get(fw::RunVertex::kSchema)};
        const fw::Obj rf{const_cast<uint8_t*>(d3->b.data()), d3->va, L.get(fw::RunFragment::kSchema)};
        if (!rv.ok() || !rf.ok()) return check(false, "command layouts");
        const uint32_t unk28 = layers > 1 ? 0xe000 | (layers - 1) : 0x8000;
        if (!g14x) {
            const fw::Obj j = rf.sub(fw::RunFragment::job_params1), vj = rv.sub(fw::RunVertex::job_params1);
            EQ(rv.sub(fw::RunVertex::tiling_params).r32(fw::TilingParameters::unk_28), unk28, "layer count");
            EQ(j.r64(fw::FragJobParameters1::tile_config) & 1, layers > 1 ? 1u : 0u, "layered tile config");
            EQ(rf.sub(fw::RunFragment::job_params3).r64(fw::FragJobParameters3::tile_config) & 1, layers > 1 ? 1u : 0u,
               "layered tile config 3");
            EQ(j.r64(fw::FragJobParameters1::tvb_layermeta), vj.r64(fw::VtxJobParameters1::tvb_layermeta), "layer metadata");
            EQ(j.r64(fw::FragJobParameters1::tvb_layermeta), (vj.r64(fw::VtxJobParameters1::tvb_heapmeta) & ~(1ull << 63)) + 0x200,
               "layer metadata after the heap metadata");
        } else {
            auto t = regs(*ta, "register_count"), d = regs(*d3, "struct_3.register_count");
            EQ(t[0x10169], unk28, "layer count register");
            EQ(t[0x1c9e8], unk28 & 0x4fff, "layer count register 2");
            EQ(d[0x10039] & 1, layers > 1 ? 1u : 0u, "layered tile config register");
            EQ((d[0x16068] >> 32) & 1, layers > 1 ? 1u : 0u, "layered fragment tile config");
        }
    }
    Inputs in;
    make_inputs(in, 1, false, 0);
    in.p.layers = 2049;
    uint64_t seq = 0;
    const char* why = nullptr;
    check(!r.fw.submit_render(in.p, in.w, seq, &why) && why && std::strstr(why, "layers"), "2049 layers refused");
}

void test_rejects(Rig& r) {
    Inputs in;
    make_inputs(in, 1, false, 0);
    uint64_t seq = 0;
    const char* why = nullptr;
    in.w.scratch_fs = 0x7fffffff;
    check(!r.fw.submit_render(in.p, in.w, seq, &why) && why && std::strstr(why, "spill"), "oversized stack refused");
    in.w.scratch_fs = 0;
    in.p.width = 0;
    check(!r.fw.submit_render(in.p, in.w, seq, &why), "empty render refused");
}

void run_combo(const Combo& c) {
    g_ctx = c.name;
    Rig r;
    g_env = &r.e;
    if (!r.boot(c)) return check(false, "boot");
    test_boot(r);
    test_memory(r);
    test_render(r);
    test_compute_order(r);
    test_scratch(r);
    test_query_slots(r);
    test_msaa(r);
    test_layers(r);
    test_timestamps(r);
    test_stamps(r);
    test_grow_tvb(r);
    test_grow_held(r);
    test_irq_wake(r);
    test_fault(r);
    test_rejects(r);
    test_lost(r);
    r.fw.release();
    EQ(r.e.ph.live_pages, 3, "all memory but the reserved regions returned");
}

// Boot refusals: blobs of another version or chip
void test_bad_blobs() {
    g_ctx = "blobs";
    Rig r;
    r.e.fw.e = &r.e, r.e.fw.v = am::V::k13_5, r.e.fw.g = am::G::k13;
    const ChipInfo* chip = lookup_chip("apple,agx-t8103");
    fw::Ver ver;
    const uint32_t fwc[3] = {13, 5, 0};
    fw::select_ver(*chip, fwc, ver);
    BootInfo b;
    b.chip = chip, b.ver = ver;
    uint8_t *pt = nullptr;
    r.e.handoff_pa = r.e.region(r.e.handoff), r.e.ttbs_pa = r.e.region(r.e.ttbs), r.e.pt_pa = r.e.region(pt);
    b.handoff = {r.e.handoff, r.e.handoff_pa, kPg}, b.ttbs = {r.e.ttbs, r.e.ttbs_pa, kPg}, b.pagetables = {pt, r.e.pt_pa, kPg};
    make_blobs(r.e, *chip);
    Platform p = agx_fake::platform(r.e.ph);
    p.ctx = &r.e, p.delay_us = f_delay, p.now_us = f_now;
    Link l;
    l.ctx = &r.e, l.send = l_send, l.recv = l_recv;
    const char* why = nullptr;
    auto boot = [&]() {
        b.hwdata_a = {r.e.hwa.data(), 0, r.e.hwa.size()}, b.hwdata_b = {r.e.hwb.data(), 0, r.e.hwb.size()};
        b.globals = {r.e.glob.data(), 0, r.e.glob.size()};
        std::memset(r.e.handoff, 0, kPg);
        std::memset(pt, 0, kPg);
        why = nullptr;
        const bool ok = r.fw.init(p, l, b, &why);
        r.fw.release();
        return ok;
    };
    check(boot(), "matching blobs boot");
    r.e.glob.push_back(0);
    check(!boot() && why && std::strstr(why, "globals"), "globals of another version refused");
    r.e.glob.pop_back();
    am::Layout hb = r.e.fw.lay("AGXHWDataB");
    const uint32_t cid = hb.find("chip_id")->offset;
    r.e.hwb[cid] ^= 1;
    check(!boot() && why && std::strstr(why, "chip"), "hw-cal-b of another chip refused");
    r.e.hwb[cid] ^= 1;
    const uint32_t ttb = hb.find("gpu_region_base")->offset;
    r.e.hwb[ttb + 1] ^= 0x40;
    check(!boot() && why && std::strstr(why, "TTB region"), "hw-cal-b of another TTB region refused");
    r.e.hwb[ttb + 1] ^= 0x40;
    r.e.hwb[hb.find("unk_30")->offset] ^= 0x80;
    check(!boot() && why && std::strstr(why, "VM layout"), "hw-cal-b of another VM layout refused");
}

// Teardown of a running firmware: DestroyContext of the queue's context (gpu.rs:1172-1230)
void test_teardown() {
    g_ctx = "teardown";
    Rig r;
    g_env = &r.e;
    if (!r.boot(kCombos[2])) return check(false, "boot");
    const size_t d0 = r.e.fw.dc.size();
    r.fw.release();
    check(r.e.fw.dc.size() == d0 + 1, "one device control message at teardown", r.e.fw.dc.size() - d0);
    if (r.e.fw.dc.size() == d0 + 1) EQ(r.e.fw.dc.back()[0], 0x18, "DestroyContext tag");
}

} // namespace

int main() {
    for (const Combo& c : kCombos) run_combo(c);
    test_bad_blobs();
    test_teardown();
    std::printf("fw_iface: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
