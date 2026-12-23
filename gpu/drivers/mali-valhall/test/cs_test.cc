// Host test of the Valhall CS instruction encoder against genxml/v10.xml (read at run time) and panthor's ring words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "fake-kernel.h"
#include "drivers/mali-valhall/cs.h"

#include <fstream>
#include <map>
#include <sstream>

namespace cs = fb::valhall::cs;

namespace {

struct Field {
    uint32_t start, size;
};
using Fields = std::map<std::string, Field>;

std::string attr(const std::string& tag, const char* name) {
    const std::string key = std::string(name) + "=\"";
    const size_t a = tag.find(key);
    if (a == std::string::npos) return {};
    const size_t b = tag.find('"', a + key.size());
    return tag.substr(a + key.size(), b - a - key.size());
}

std::map<std::string, Fields> load(const std::string& path) {
    std::map<std::string, Fields> out;
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string x = ss.str();
    for (size_t p = x.find("<struct name=\"CS "); p != std::string::npos; p = x.find("<struct name=\"CS ", p + 1)) {
        const size_t end = x.find("</struct>", p);
        const std::string name = attr(x.substr(p, x.find('>', p) - p), "name");
        for (size_t q = x.find("<field ", p); q < end; q = x.find("<field ", q + 1)) {
            const std::string tag = x.substr(q, x.find('>', q) - q);
            out[name][attr(tag, "name")] = {uint32_t(std::stoul(attr(tag, "start"))), uint32_t(std::stoul(attr(tag, "size")))};
        }
    }
    return out;
}

// Encoders with one field set to all ones, the others 0; "Opcode" is checked separately
struct Case {
    const char* name;
    cs::Op op;
    std::map<std::string, uint64_t (*)()> fields;
};

const Case kCases[] = {
    {"CS MOVE48", cs::Op::kMove48, {{"Immediate", [] { return cs::move48(0, ~0ull); }}, {"Destination", [] { return cs::move48(~0u, 0); }}}},
    {"CS MOVE32", cs::Op::kMove32, {{"Immediate", [] { return cs::move32(0, ~0u); }}, {"Destination", [] { return cs::move32(~0u, 0); }}}},
    {"CS WAIT", cs::Op::kWait, {{"Wait Mask", [] { return cs::wait(~0u); }}, {"Progress Increment", [] { return cs::wait(0, true); }}}},
    {"CS RUN_COMPUTE", cs::Op::kRunCompute, {
        {"Task Increment", [] { return cs::run_compute(~0u, 0, 0, 0, 0, 0); }},
        {"Task Axis", [] { return cs::run_compute(0, ~0u, 0, 0, 0, 0); }},
        {"SRT Select", [] { return cs::run_compute(0, 0, ~0u, 0, 0, 0); }},
        {"SPD Select", [] { return cs::run_compute(0, 0, 0, ~0u, 0, 0); }},
        {"TSD Select", [] { return cs::run_compute(0, 0, 0, 0, ~0u, 0); }},
        {"FAU Select", [] { return cs::run_compute(0, 0, 0, 0, 0, ~0u); }},
        {"Progress Increment", [] { return cs::run_compute(0, 0, 0, 0, 0, 0, true); }}}},
    {"CS RUN_COMPUTE_INDIRECT", cs::Op::kRunComputeIndirect, {
        {"Workgroups Per Task", [] { return cs::run_compute_indirect(~0u, 0, 0, 0, 0); }},
        {"SRT Select", [] { return cs::run_compute_indirect(0, ~0u, 0, 0, 0); }},
        {"SPD Select", [] { return cs::run_compute_indirect(0, 0, ~0u, 0, 0); }},
        {"TSD Select", [] { return cs::run_compute_indirect(0, 0, 0, ~0u, 0); }},
        {"FAU Select", [] { return cs::run_compute_indirect(0, 0, 0, 0, ~0u); }},
        {"Progress Increment", [] { return cs::run_compute_indirect(0, 0, 0, 0, 0, true); }}}},
    {"CS RUN_IDVS", cs::Op::kRunIdvs, {
        {"Flags Override", [] { return cs::run_idvs(~0u, {}, 0); }},
        {"Progress Increment", [] { return cs::run_idvs(0, {}, 0, true); }},
        {"Malloc enable", [] { cs::IdvsSel s; s.malloc = true; return cs::run_idvs(0, s, 0); }},
        {"Draw ID register enable", [] { cs::IdvsSel s; s.draw_id = true; return cs::run_idvs(0, s, 0); }},
        {"Varying SRT select", [] { cs::IdvsSel s; s.varying_srt = true; return cs::run_idvs(0, s, 0); }},
        {"Varying FAU select", [] { cs::IdvsSel s; s.varying_fau = true; return cs::run_idvs(0, s, 0); }},
        {"Varying TSD select", [] { cs::IdvsSel s; s.varying_tsd = true; return cs::run_idvs(0, s, 0); }},
        {"Fragment SRT select", [] { cs::IdvsSel s; s.fragment_srt = true; return cs::run_idvs(0, s, 0); }},
        {"Fragment TSD select", [] { cs::IdvsSel s; s.fragment_tsd = true; return cs::run_idvs(0, s, 0); }},
        {"Draw ID", [] { return cs::run_idvs(0, {}, ~0u); }}}},
    {"CS RUN_FRAGMENT", cs::Op::kRunFragment, {
        {"Enable TEM", [] { return cs::run_fragment(true, 0); }},
        {"Tile Order", [] { return cs::run_fragment(false, ~0u); }},
        {"Progress Increment", [] { return cs::run_fragment(false, 0, true); }}}},
    {"CS RUN_FULLSCREEN", cs::Op::kRunFullscreen, {
        {"Flags Override", [] { return cs::run_fullscreen(~0u, 0); }},
        {"DCD", [] { return cs::run_fullscreen(0, ~0u); }},
        {"Progress Increment", [] { return cs::run_fullscreen(0, 0, true); }}}},
    {"CS FINISH_TILING", cs::Op::kFinishTiling, {{"Progress Increment", [] { return cs::finish_tiling(true); }}}},
    {"CS FINISH_FRAGMENT", cs::Op::kFinishFragment, {
        {"Increment Fragment Completed", [] { return cs::finish_fragment(true, 0, 0, 0, 0); }},
        {"Wait Mask", [] { return cs::finish_fragment(false, ~0u, 0, 0, 0); }},
        {"First Heap Chunk", [] { return cs::finish_fragment(false, 0, ~0u, 0, 0); }},
        {"Last Heap Chunk", [] { return cs::finish_fragment(false, 0, 0, ~0u, 0); }},
        {"Signal slot", [] { return cs::finish_fragment(false, 0, 0, 0, ~0u); }}}},
    {"CS ADD_IMM32", cs::Op::kAddImm32, {
        {"Immediate", [] { return cs::add_imm32(0, 0, -1); }},
        {"Source", [] { return cs::add_imm32(0, ~0u, 0); }},
        {"Destination", [] { return cs::add_imm32(~0u, 0, 0); }}}},
    {"CS ADD_IMM64", cs::Op::kAddImm64, {
        {"Immediate", [] { return cs::add_imm64(0, 0, -1); }},
        {"Source", [] { return cs::add_imm64(0, ~0u, 0); }},
        {"Destination", [] { return cs::add_imm64(~0u, 0, 0); }}}},
    {"CS UMIN32", cs::Op::kUmin32, {
        {"Source 1", [] { return cs::umin32(0, 0, ~0u); }},
        {"Source 0", [] { return cs::umin32(0, ~0u, 0); }},
        {"Destination", [] { return cs::umin32(~0u, 0, 0); }}}},
    {"CS LOAD_MULTIPLE", cs::Op::kLoadMultiple, {
        {"Offset", [] { return cs::load_multiple(0, 0, 0, -1); }},
        {"Mask", [] { return cs::load_multiple(0, 0, ~0u, 0); }},
        {"Address", [] { return cs::load_multiple(0, ~0u, 0, 0); }},
        {"Base Register", [] { return cs::load_multiple(~0u, 0, 0, 0); }}}},
    {"CS STORE_MULTIPLE", cs::Op::kStoreMultiple, {
        {"Offset", [] { return cs::store_multiple(0, 0, 0, -1); }},
        {"Mask", [] { return cs::store_multiple(0, 0, ~0u, 0); }},
        {"Address", [] { return cs::store_multiple(0, ~0u, 0, 0); }},
        {"Base Register", [] { return cs::store_multiple(~0u, 0, 0, 0); }}}},
    {"CS BRANCH", cs::Op::kBranch, {
        {"Offset", [] { return cs::branch(cs::Cond::kLequal, 0, -1); }},
        {"Condition", [] { return cs::branch(cs::Cond(15), 0, 0); }},
        {"Value", [] { return cs::branch(cs::Cond::kLequal, ~0u, 0); }}}},
    {"CS SET_SB_ENTRY", cs::Op::kSetSbEntry, {
        {"Endpoint entry", [] { return cs::set_sb_entry(~0u, 0); }},
        {"Other Entry", [] { return cs::set_sb_entry(0, ~0u); }}}},
    {"CS PROGRESS_WAIT", cs::Op::kProgressWait, {
        {"Queue", [] { return cs::progress_wait(0, ~0u); }},
        {"Source", [] { return cs::progress_wait(~0u, 0); }}}},
    {"CS SET_EXCEPTION_HANDLER", cs::Op::kSetExceptionHandler, {
        {"Exception Type", [] { return cs::set_exception_handler(0, 0, ~0u); }},
        {"Length", [] { return cs::set_exception_handler(0, ~0u, 0); }},
        {"Address", [] { return cs::set_exception_handler(~0u, 0, 0); }}}},
    {"CS CALL", cs::Op::kCall, {{"Length", [] { return cs::call(0, ~0u); }}, {"Address", [] { return cs::call(~0u, 0); }}}},
    {"CS JUMP", cs::Op::kJump, {{"Length", [] { return cs::jump(0, ~0u); }}, {"Address", [] { return cs::jump(~0u, 0); }}}},
    {"CS REQ_RESOURCE", cs::Op::kReqResource, {
        {"Compute", [] { return cs::req_resource(true, false, false, false); }},
        {"Fragment", [] { return cs::req_resource(false, true, false, false); }},
        {"Tiler", [] { return cs::req_resource(false, false, true, false); }},
        {"IDVS", [] { return cs::req_resource(false, false, false, true); }}}},
    {"CS FLUSH_CACHE2", cs::Op::kFlushCache2, {
        {"L2 Flush Mode", [] { return cs::flush_cache2(~0u, 0, 0, 0, 0, 0); }},
        {"LSC Flush Mode", [] { return cs::flush_cache2(0, ~0u, 0, 0, 0, 0); }},
        {"Other Flush Mode", [] { return cs::flush_cache2(0, 0, ~0u, 0, 0, 0); }},
        {"Wait Mask", [] { return cs::flush_cache2(0, 0, 0, ~0u, 0, 0); }},
        {"Latest Flush ID", [] { return cs::flush_cache2(0, 0, 0, 0, ~0u, 0); }},
        {"Signal slot", [] { return cs::flush_cache2(0, 0, 0, 0, 0, ~0u); }}}},
#define SYNC(NAME, FN)                                                                         \
    {NAME, cs::Op::k##FN, {                                                                     \
        {"Error Propagate", [] { return cs::detail::sync(cs::Op::k##FN, 0, 0, 0, 0, 0, true); }}, \
        {"Scope", [] { return cs::detail::sync(cs::Op::k##FN, 0, 0, ~0u, 0, 0, false); }},       \
        {"Wait Mask", [] { return cs::detail::sync(cs::Op::k##FN, 0, 0, 0, ~0u, 0, false); }},   \
        {"Data", [] { return cs::detail::sync(cs::Op::k##FN, 0, ~0u, 0, 0, 0, false); }},        \
        {"Address", [] { return cs::detail::sync(cs::Op::k##FN, ~0u, 0, 0, 0, 0, false); }},     \
        {"Signal slot", [] { return cs::detail::sync(cs::Op::k##FN, 0, 0, 0, 0, ~0u, false); }}}}
    SYNC("CS SYNC_ADD32", SyncAdd32), SYNC("CS SYNC_SET32", SyncSet32),
    SYNC("CS SYNC_ADD64", SyncAdd64), SYNC("CS SYNC_SET64", SyncSet64),
#undef SYNC
    {"CS SYNC_WAIT32", cs::Op::kSyncWait32, {
        {"Error Reject", [] { return cs::sync_wait32(0, 0, cs::Cond::kLequal, true); }},
        {"Condition", [] { return cs::sync_wait32(0, 0, cs::Cond(15)); }},
        {"Data", [] { return cs::sync_wait32(0, ~0u, cs::Cond::kLequal); }},
        {"Address", [] { return cs::sync_wait32(~0u, 0, cs::Cond::kLequal); }}}},
    {"CS SYNC_WAIT64", cs::Op::kSyncWait64, {
        {"Error Reject", [] { return cs::sync_wait64(0, 0, cs::Cond::kLequal, true); }},
        {"Condition", [] { return cs::sync_wait64(0, 0, cs::Cond(15)); }},
        {"Data", [] { return cs::sync_wait64(0, ~0u, cs::Cond::kLequal); }},
        {"Address", [] { return cs::sync_wait64(~0u, 0, cs::Cond::kLequal); }}}},
    {"CS STORE_STATE", cs::Op::kStoreState, {
        {"Offset", [] { return cs::store_state(0, -1, cs::State(0), 0); }},
        {"Wait Mask", [] { return cs::store_state(0, 0, cs::State(0), ~0u); }},
        {"State", [] { return cs::store_state(0, 0, cs::State(255), 0); }},
        {"Address", [] { return cs::store_state(~0u, 0, cs::State(0), 0); }},
        {"Signal slot", [] { return cs::store_state(0, 0, cs::State(0), 0, ~0u); }}}},
    {"CS PROGRESS_STORE", cs::Op::kProgressStore, {{"Source", [] { return cs::progress_store(~0u); }}}},
    {"CS PROGRESS_LOAD", cs::Op::kProgressLoad, {{"Destination", [] { return cs::progress_load(~0u); }}}},
    {"CS HEAP_SET", cs::Op::kHeapSet, {{"Address", [] { return cs::heap_set(~0u); }}}},
    {"CS HEAP_OPERATION", cs::Op::kHeapOperation, {
        {"Wait Mask", [] { return cs::heap_operation(cs::HeapOp(0), ~0u, 0); }},
        {"Operation", [] { return cs::heap_operation(cs::HeapOp(7), 0, 0); }},
        {"Signal slot", [] { return cs::heap_operation(cs::HeapOp(0), 0, ~0u); }}}},
    {"CS ERROR_BARRIER", cs::Op::kErrorBarrier, {}},
};

void genxml(const std::string& path) {
    const auto xml = load(path);
    if (xml.empty()) {
        printf("cs_test: SKIP genxml field checks of %zu structs: %s not readable\n", sizeof(kCases) / sizeof(kCases[0]),
               path.c_str());
        return;
    }
    for (const auto& c : kCases) {
        auto it = xml.find(c.name);
        CHECK(it != xml.end());
        if (it == xml.end()) continue;
        const Fields& f = it->second;
        // every field of the struct has an encoder here, except the opcode
        size_t covered = 0;
        for (const auto& [name, pos] : f) {
            if (name == "Opcode") {
                CHECK(pos.start == 56 && pos.size == 8);
                continue;
            }
            auto enc = c.fields.find(name);
            if (enc == c.fields.end()) {
                fprintf(stderr, "%s: no encoder for '%s'\n", c.name, name.c_str());
                CHECK(false);
                continue;
            }
            ++covered;
            const uint64_t w = enc->second();
            const uint64_t want = ((pos.size >= 64 ? ~0ull : (1ull << pos.size) - 1) << pos.start) | cs::op(c.op);
            if (w != want) fprintf(stderr, "%s.%s: got %016llx want %016llx\n", c.name, name.c_str(),
                                   (unsigned long long)w, (unsigned long long)want);
            CHECK(w == want);
        }
        CHECK(covered == c.fields.size());
    }
}

// The kernel ring sequence of panthor_sched.c prepare_job_instrs(), with its register numbers
void panthor_words() {
    const uint32_t addr = 92, val = 94;
    CHECK(cs::move32(val, 0x1234) == ((2ull << 56) | (uint64_t(val) << 48) | 0x1234));
    CHECK(cs::flush_cache2(cs::kFlushCleanInvalidate, cs::kFlushCleanInvalidate, cs::kOtherInvalidate, 0, val, 0) ==
          ((36ull << 56) | (uint64_t(val) << 40) | 0x233));
    CHECK(cs::move48(addr, 0x123456789ABCull) == ((1ull << 56) | (uint64_t(addr) << 48) | 0x123456789ABCull));
    CHECK(cs::wait(1u << 0) == ((3ull << 56) | (1u << 16)));
    CHECK(cs::wait(0xFFu) == ((3ull << 56) | (0xFFull << 16)));
    CHECK(cs::move48(val, 1) == ((1ull << 56) | (uint64_t(val) << 48) | 1));
    CHECK(cs::call(addr, val) == ((32ull << 56) | (uint64_t(addr) << 40) | (uint64_t(val) << 32)));
    CHECK(cs::sync_add64(addr, val, cs::kScopeSystem, 0, 0, true) ==
          ((51ull << 56) | (uint64_t(addr) << 40) | (uint64_t(val) << 32) | 1));
    CHECK(cs::error_barrier() == (47ull << 56));
    CHECK(cs::store_state(addr, 0, cs::State::kCycleCount, 0) == ((40ull << 56) | (uint64_t(addr) << 40) | (1ull << 32)));
    CHECK(cs::opcode(cs::sync_wait64(1, 2, cs::Cond::kGreater)) == cs::Op::kSyncWait64);
    CHECK(cs::get(cs::branch(cs::Cond::kNequal, 7, -3), 0, 16) == 0xFFFDu);
}

} // namespace

int main(int argc, char** argv) {
    const char* home = getenv("HOME");
    genxml(argc > 1 ? argv[1] : std::string(home ? home : "") + "/src/mesa/src/panfrost/genxml/v10.xml");
    panthor_words();
    return fake::result("mali-valhall cs");
}
