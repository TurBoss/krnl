// Cross-check of the driver's firmware structure layouts (fwstructs.h, from Asahi Linux) against the independent
// model of m1n1's definitions (fw_model.cc) on every supported firmware version and GPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "drivers/apple-agx/fwstructs.h"
#include "drivers/apple-agx/test/fw_cross.h"
#include "drivers/apple-agx/test/fw_model.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx::fw;

namespace {

int g_checks = 0, g_failed = 0;
bool g_verbose = false;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAIL: %s\n", what.c_str());
}

std::string hex(uint64_t v) {
    char b[24];
    std::snprintf(b, sizeof(b), "%#llx", static_cast<unsigned long long>(v));
    return b;
}

// Size rule of a pair: kEqual; kAtLeast: the driver allocates more (Asahi's extra debug or G14X words);
// kPrefix: the driver describes the leading part only (the rest comes from m1n1's blob or is payload padding)
enum class SizeRule { kEqual, kAtLeast, kPrefix };

struct Pair {
    const Schema* s;
    const char* model;
    SizeRule rule;
    const char* why; // for every rule but kEqual
};

#define P(a, b, r, w) {&a::kSchema, b, SizeRule::r, w}
const Pair kPairs[] = {
    P(JobMeta, "JobMeta", kEqual, nullptr),
    P(EncoderParams, "EncoderParams", kEqual, nullptr),
    P(TimestampPointers, "TimeStampPointers", kEqual, nullptr),
    P(LinkedListHead, "LinkedListHead", kEqual, nullptr),
    P(Notifier, "EventControl", kEqual, nullptr),
    P(Barrier, "WorkCommandBarrier", kAtLeast, "workqueue.rs:41 G14X barrier type and padding on all GPUs"),
    P(GpuContextData, "GPUContextData", kEqual, nullptr),
    P(RingState, "CommandQueuePointers", kAtLeast, "workqueue.rs:96 cpu_freeptr, a driver-side debugging word"),
    P(QueueInfo, "CommandQueueInfo", kEqual, nullptr),
    P(RunWorkQueueMsg, "RunCmdQueueMsg", kEqual, nullptr),
    P(DeviceControlMsg, "DC_Any", kEqual, nullptr),
    P(DcGrowTvbAck, "DC_GrowTVBAck", kPrefix, "payload view inside DeviceControlMsg"),
    P(DcDestroyContext, "DC_DestroyContext", kPrefix, "payload view inside DeviceControlMsg"),
    P(FwCtlMsg, "FWCtlMsg", kEqual, nullptr),
    P(EventMsg, "FaultMsg", kEqual, nullptr),
    P(FwLogPayloadMsg, "FWLogMsg", kEqual, nullptr),
    P(KTraceMsg, "KTraceMsg", kEqual, nullptr),
    P(StatsMsg, "StatsMsg_Power", kEqual, nullptr),
    P(FwStatus, "InitData_FWStatus", kEqual, nullptr),
    P(HwDataShared1, "AGXHWDataShared1", kEqual, nullptr),
    P(HwDataShared2, "AGXHWDataShared2", kEqual, nullptr),
    P(HwDataShared3, "AGXHWDataShared3", kEqual, nullptr),
    P(HwDataShared2Curve, "AGXHWDataShared2Curve", kEqual, nullptr),
    P(HwDataShared2G14, "AGXHWDataShared2T8112", kEqual, nullptr),
    P(IOMapping, "IOMapping", kEqual, nullptr),
    P(HwDataB, "AGXHWDataB", kPrefix, "up to io_mappings; m1n1's hw-cal-b blob holds the rest"),
    P(RuntimePointers, "InitData_RegionB", kEqual, nullptr),
    P(PendingStamp, "InitData_PendingStamp", kEqual, nullptr),
    P(FwFaultInfo, "InitData_FaultInfo", kEqual, nullptr),
    P(Globals, "InitData_RegionC", kEqual, nullptr),
    P(UatLevelInfo, "UatLevelInfo", kEqual, nullptr),
    P(InitData, "InitData", kEqual, nullptr),
    P(BlockControl, "BufferManagerBlockControl", kEqual, nullptr),
    P(BmCounter, "BufferManagerCounter", kEqual, nullptr),
    P(BmStats, "BufferManagerMisc", kEqual, nullptr),
    P(BmInfo, "BufferManagerInfo", kEqual, nullptr),
    P(Scene, "BufferThing", kEqual, nullptr),
    P(InitBuffer, "WorkCommandInitBM", kEqual, nullptr),
    P(Attachment, "Attachment", kEqual, nullptr),
    P(Timestamp, "TimestampCmd", kEqual, nullptr),
    P(StartVertex, "StartTACmd", kEqual, nullptr),
    P(FinalizeVertex, "FinalizeTACmd", kEqual, nullptr),
    P(StartFragment, "Start3DCmd", kEqual, nullptr),
    P(FinalizeFragment, "Finalize3DCmd", kEqual, nullptr),
    P(StartCompute, "StartComputeCmd", kEqual, nullptr),
    P(FinalizeCompute, "FinalizeComputeCmd", kEqual, nullptr),
    P(BackgroundProgram, "Start3DClearPipelineBinding", kEqual, nullptr),
    P(EotProgram, "Start3DStorePipelineBinding", kEqual, nullptr),
    P(ArrayAddr, "Start3DArrayAddr", kEqual, nullptr),
    P(AuxFBInfo, "AuxFBInfo", kEqual, nullptr),
    P(CompJobParameters2, "ComputeInfo2", kEqual, nullptr),
    P(RunVertex, "WorkCommandTA", kAtLeast, "vertex.rs:117 ends 4 bytes into m1n1's trailing padding at 12.x"),
    P(RunFragment, "WorkCommand3D", kAtLeast, "fragment.rs:210 ends 8 bytes into m1n1's trailing padding at 12.x"),
    P(RunCompute, "WorkCommandCP", kAtLeast, "compute.rs:61 ends 4 bytes into m1n1's trailing padding at 12.x"),
};
#undef P

// Where m1n1 and Asahi disagree inside a structure: Asahi runs on that firmware, so the driver follows it
struct Divergence {
    const char* s;
    V v; // V::kCount: every version
    uint32_t from, to; // byte range of the structure
    const char* why;
};
// v == V::kCount: on every version; ranges cover both sides' fields of the region
const Divergence kDivergences[] = {
    {"DcDestroyContext", V::k13_5, 0x08, 0x30,
     "channels.rs:203-218: from 13.3 unk_c/unk_10 are unaligned and unk_18 is gone; m1n1 channels.py keeps 12.x"},
    {"FwStatus", V::kCount, 0x10, 0x20, "initdata.rs:40 halt_count is 64-bit over m1n1's 32-bit one and its padding"},
    {"Notifier", V::k12_4, 0x94, 0xac, "event.rs:45-47 the G14 words precede in_list, m1n1 has them after it"},
    {"StartVertex", V::kCount, 0x70, 0x164, "microseq.rs:47 the attachment list m1n1 leaves unnamed"},
    {"RunFragment", V::kCount, 0x6e0, 0x9d8, "fragment.rs:190 tile_config is 64-bit over m1n1's 32-bit s2_unk_f8"},
};

struct Leaf {
    uint32_t off, size;
    std::string name;
    bool blob = false; // opaque bytes to the driver (padding, unknown words)
};

void flatten(const Layout* l, uint32_t base, const std::string& pre, std::vector<Leaf>& out) {
    for (uint32_t i = 0; i < l->schema->count; ++i) {
        if (l->off[i] == kAbsent) continue;
        const FieldDef& f = l->schema->fields[i];
        for (uint32_t e = 0; e < f.count; ++e) {
            const uint32_t at = base + l->off[i] + e * l->elem[i];
            const std::string n = pre + f.name + (f.count > 1 ? "[" + std::to_string(e) + "]" : "");
            if (l->sub[i]) flatten(l->sub[i], at, n + ".", out);
            else if (f.kind.k == Kind::kU8) {
                out.push_back({at, l->elem[i] * f.count, pre + f.name, true}); // byte arrays are one blob
                break;
            } else out.push_back({at, l->elem[i], n});
        }
    }
}

bool diverges(const char* s, V v, uint32_t a, uint32_t b) {
    for (const Divergence& d : kDivergences)
        if (!std::strcmp(d.s, s) && (d.v == v || d.v == V::kCount) && a >= d.from && b <= d.to) return true;
    return false;
}

// Both partitions of [0, limit) agree where one side refines the other: between consecutive common boundaries at
// least one side has a single field (a 64-bit word that is two 32-bit ones, a blob that the other side names)
// Scalar arrays are one blob on either side: "a[3]" of a leaf without a member after the index joins "a"
std::vector<Leaf> merge_arrays(const std::vector<Leaf>& in) {
    std::vector<Leaf> out;
    for (const Leaf& f : in) {
        std::string base = f.name;
        if (!base.empty() && base.back() == ']') base = base.substr(0, base.rfind('['));
        if (!out.empty() && base != f.name && out.back().name == base && out.back().off + out.back().size == f.off)
            out.back().size += f.size;
        else out.push_back({f.off, f.size, base, f.blob});
    }
    return out;
}

void check_partition(const Pair& p, Ver ver, const std::vector<Leaf>& dl, const agx_model::Layout& m,
                     uint32_t limit) {
    std::vector<Leaf> ml;
    for (const agx_model::Field& f : m.fields) ml.push_back({f.offset, f.size, f.path});
    const std::vector<Leaf> d = merge_arrays(dl), mm = merge_arrays(ml);
    std::set<uint32_t> bd, bm;
    for (const Leaf& f : d)
        if (f.off < limit) bd.insert(f.off), bd.insert(std::min(f.off + f.size, limit));
    for (const Leaf& f : mm)
        if (f.off < limit) bm.insert(f.off), bm.insert(std::min(f.off + f.size, limit));
    bd.insert(limit), bm.insert(limit);
    std::vector<uint32_t> common;
    for (uint32_t b : bd)
        if (bm.count(b)) common.push_back(b);
    for (size_t i = 0; i + 1 < common.size(); ++i) {
        const uint32_t a = common[i], b = common[i + 1];
        uint32_t nd = 0, nm = 0;
        bool opaque = true;
        for (uint32_t x : bd) nd += x > a && x < b;
        for (uint32_t x : bm) nm += x > a && x < b;
        for (const Leaf& f : d)
            if (f.off < b && f.off + f.size > a && !f.blob) opaque = false;
        if (nd && nm && !opaque && !diverges(p.s->name, ver.v, a, b)) {
            std::string what = std::string(p.s->name) + " vs " + p.model + " @" + ver_name(ver.v) + "/G" +
                               std::to_string(static_cast<int>(ver.g)) + ": fields split differently in [" + hex(a) +
                               ", " + hex(b) + "):";
            for (const Leaf& f : d)
                if (f.off >= a && f.off < b) what += " " + f.name + "@" + hex(f.off);
            what += " |";
            for (const Leaf& f : mm)
                if (f.off >= a && f.off < b) what += " " + f.name + "@" + hex(f.off);
            check(false, what);
        } else {
            check(true, "");
        }
    }
}

agx_model::V model_v(V v) {
    return v == V::k12_3 ? agx_model::V::k12_3 : v == V::k12_4 ? agx_model::V::k12_4 : agx_model::V::k13_5;
}

// The supported points (fwlayout.h select_ver)
const Ver kSupported[] = {{V::k12_3, G::k13}, {V::k12_4, G::k14}, {V::k13_5, G::k13}, {V::k13_5, G::k14},
                          {V::k13_5, G::k14x}};

void test_pairs() {
    for (const Ver ver : kSupported) {
        Layouts L(ver);
        for (const Pair& p : kPairs) {
            agx_model::Layout m;
            const bool known = agx_model::layout(p.model, model_v(ver.v), static_cast<agx_model::G>(ver.g), m);
            check(known, std::string("model knows ") + p.model);
            if (!known) continue;
            const Layout* l = L.get(*p.s);
            check(l != nullptr, std::string("layout of ") + p.s->name);
            if (!l) continue;
            const std::string at = std::string(p.s->name) + " @" + ver_name(ver.v) + "/G" +
                                   std::to_string(static_cast<int>(ver.g)) + ": driver " + hex(l->size) + ", m1n1 " +
                                   hex(m.size);
            if (p.rule == SizeRule::kEqual) check(l->size == m.size, "size " + at);
            else if (p.rule == SizeRule::kAtLeast) check(l->size >= m.size, "size " + at);
            else check(l->size <= m.size, "size " + at);
            std::vector<Leaf> d;
            flatten(l, 0, "", d);
            check_partition(p, ver, d, m, std::min(l->size, m.size));
            if (g_verbose) std::printf("%-20s %-28s %s\n", p.s->name, p.model, at.c_str());
        }
    }
}

// Named fields the driver writes: same offset as the m1n1 field of that meaning
void test_named() {
    for (const Ver ver : kSupported) {
        Layouts L(ver);
        for (const agx_cross::Named& n : agx_cross::named_fields()) {
            if (!n.cond.test(ver)) continue;
            const Schema* s = nullptr;
            for (const Pair& p : kPairs)
                if (!std::strcmp(p.s->name, n.driver_struct)) s = p.s;
            agx_model::Layout m;
            if (!s || !agx_model::layout(n.model_struct, model_v(ver.v), static_cast<agx_model::G>(ver.g), m)) {
                check(false, std::string("named pair ") + n.driver_struct + "/" + n.model_struct);
                continue;
            }
            std::vector<Leaf> d;
            flatten(L.get(*s), 0, "", d);
            const Leaf* dl = nullptr;
            for (const Leaf& f : d)
                if (f.name == n.driver_path) dl = &f;
            const agx_model::Field* mf = m.find(n.model_path);
            const std::string at = std::string(n.driver_struct) + "." + n.driver_path + " = " + n.model_struct + "." +
                                   n.model_path + " @" + ver_name(ver.v) + "/G" +
                                   std::to_string(static_cast<int>(ver.g));
            check(dl && mf && dl->off == mf->offset, at + (dl && mf ? ": " + hex(dl->off) + " vs " + hex(mf->offset)
                                                                    : std::string(dl ? ": no model field"
                                                                                     : ": no driver field")));
        }
    }
}

// The TTB base behind io_mappings, which the driver locates from chip_id
void test_hwdatab_tail() {
    for (const Ver ver : kSupported) {
        agx_model::Layout m;
        const bool ok = agx_model::layout("AGXHWDataB", model_v(ver.v), static_cast<agx_model::G>(ver.g), m);
        const agx_model::Field *c = ok ? m.find("chip_id") : nullptr, *t = ok ? m.find("gpu_region_base") : nullptr;
        check(c && t && t->offset - c->offset == hwdatab_ttb_from_chip(ver.v),
              std::string("gpu_region_base from chip_id @") + ver_name(ver.v));
    }
}

// Firmware selection: only the five combinations with structures
void test_select() {
    const auto* m1 = fb::apple_agx::lookup_chip("apple,agx-t8103");
    const auto* m2 = fb::apple_agx::lookup_chip("apple,agx-t8112");
    const auto* m2max = fb::apple_agx::lookup_chip("apple,agx-t6021");
    const auto* m1max = fb::apple_agx::lookup_chip("apple,agx-t6001");
    check(m1 && m2 && m2max && m1max, "chips known");
    if (!m1 || !m2 || !m2max || !m1max) return;
    struct Case {
        const fb::apple_agx::ChipInfo* chip;
        uint32_t c[3];
        bool ok;
        V v;
        G g;
    } cases[] = {
        {m1, {12, 3, 0}, true, V::k12_3, G::k13},   {m1, {12, 4, 0}, false, {}, {}},
        {m2, {12, 4, 0}, true, V::k12_4, G::k14},   {m2, {12, 3, 0}, false, {}, {}},
        {m1, {13, 5, 0}, true, V::k13_5, G::k13},   {m2, {13, 5, 0}, true, V::k13_5, G::k14},
        {m2max, {13, 5, 0}, true, V::k13_5, G::k14x}, {m2max, {12, 4, 0}, false, {}, {}},
        {m1max, {13, 5, 0}, true, V::k13_5, G::k13}, {m1, {13, 5, 1}, false, {}, {}},
        {m1, {14, 0, 0}, false, {}, {}},            {m1, {13, 3, 0}, false, {}, {}},
    };
    for (const Case& c : cases) {
        Ver out{};
        const bool ok = select_ver(*c.chip, c.c, out);
        check(ok == c.ok && (!ok || (out.v == c.v && out.g == c.g)),
              std::string("select ") + c.chip->compat + " " + std::to_string(c.c[0]) + "." + std::to_string(c.c[1]));
    }
}

} // namespace

int main(int argc, char** argv) {
    g_verbose = argc > 1 && !std::strcmp(argv[1], "-v");
    test_select();
    test_pairs();
    test_named();
    test_hwdatab_tail();
    std::printf("fw_cross: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
