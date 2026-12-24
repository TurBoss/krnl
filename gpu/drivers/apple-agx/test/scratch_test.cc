// Host test of the AGX spill stacks: buffer layout, block words, the helper program on the interpreter, spilling
// programs running on blocks it handed out
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "abi/endian.h"
#include "drivers/apple-agx/isa.h"
#include "scratch_rig.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx;
namespace sc = fb::apple_agx::scratch;

static int g_fail = 0, g_pass = 0;

static void check(const char* name, bool ok) {
    if (ok) ++g_pass;
    else ++g_fail, std::printf("FAIL %s\n", name);
}

static void expect_bytes(const char* name, void (*fn)(isa::Emitter&), std::vector<uint8_t> want) {
    gpu::Vec<uint8_t> out;
    isa::Emitter e(out);
    fn(e);
    bool ok = out.size() == want.size();
    for (size_t i = 0; ok && i < want.size(); ++i) ok = out[i] == want[i];
    check(name, ok);
}

// Mesa's packing: doorbell 0x60020 | 0x28 << 32 | imm << 40 (agx_opcodes.py:431), stack_map / stack_unmap as
// agx_pack.c:1106-1113
static void test_encodings() {
    expect_bytes("doorbell", [](isa::Emitter& e) { e.doorbell(32); }, {0x20, 0x00, 0x06, 0x00, 0x28, 0x20});
    expect_bytes("stack_map r24", [](isa::Emitter& e) { e.stack_map(0, isa::r32(24)); },
                 {0x75, 0xc0, 0x01, 0x05, 0x00, 0xc0, 0x10, 0x00});
    expect_bytes("stack_unmap r30", [](isa::Emitter& e) { e.stack_unmap(isa::d32(30), 3); },
                 {0x75, 0xf0, 0x30, 0x05, 0x00, 0xc0, 0x10, 0x00});
    expect_bytes("stack_map r100", [](isa::Emitter& e) { e.stack_map(2, isa::r32(100)); },
                 {0x75, 0x20, 0x21, 0x05, 0x00, 0xc3, 0x10, 0x00});
}

static void test_sizes() {
    check("bucket 0", sc::bucket(0) == 0);
    check("bucket 1", sc::bucket(1) == 1 && sc::bucket(8) == 1);
    check("bucket 9", sc::bucket(9) == 2 && sc::bucket(16) == 2 && sc::bucket(17) == 3);
    check("bucket max", sc::bucket(sc::kMaxDwords) == 15);
    const uint32_t m1 = 1;
    const sc::Cores one{1, 1, &m1};
    struct C { uint32_t dwords, log4, blocks; };
    // agx_scratch.c:31-50: log4 of the 8-dword units, the 4-block case one size up, the largest four blocks of log4 6
    const C cs[] = {{1, 0, 1}, {8, 0, 1}, {24, 0, 3}, {32, 1, 1}, {40, 1, 2}, {100, 2, 1}, {128, 2, 1},
                    {129, 2, 2}, {sc::kMaxDwords, 6, 4}, {sc::kMaxDwords / 4 + 1, 6, 2}};
    for (const C& c : cs) {
        sc::Layout l;
        const bool ok = sc::layout(c.dwords, one, l);
        check("layout size class", ok && l.log4 == c.log4 && l.blocks == c.blocks && l.dwords >= c.dwords);
        check("block bytes", l.block_bytes == 32 * 4 * (8u << 2 * l.log4));
    }
    sc::Layout l;
    check("too large", !sc::layout(sc::kMaxDwords + 1, one, l));
    check("no stack", !sc::layout(0, one, l));
    const uint32_t none = 0;
    check("no cores", !sc::layout(8, sc::Cores{1, 4, &none}, l));
}

// Clusters at powers of two, absent cores without an entry pointer, blocks inside and disjoint
static void test_fill() {
    const uint32_t masks[3] = {0x3f, 0x3b, 0x01};
    const sc::Cores c{3, 6, masks};
    check("core index", c.index(0, 5) == 5 && c.index(1, 0) == 8 && c.index(2, 0) == 16);
    check("core count", c.count() == 6 + 5 + 1);
    sc::Layout l;
    check("layout", sc::layout(40, c, l, 3) && l.cores == 12 && l.entries == 17);
    std::vector<uint8_t> buf(l.bytes);
    const uint64_t va = 0x1500000000ull;
    sc::fill(l, c, buf.data(), va);
    check("subgroups", abi::rd_le32(buf.data()) == 3);
    std::vector<uint64_t> seen;
    bool ok = true;
    for (uint32_t k = 0; k < 3; ++k)
        for (uint32_t i = 0; i < 8; ++i) {
            const uint32_t idx = k * 8 + i;
            if (idx >= l.entries) continue;
            const uint64_t list = abi::rd_le64(buf.data() + sc::kHdrBytes + idx * sc::kCoreBytes);
            if (!c.present(k, i)) { ok &= list == 0; continue; }
            ok &= list >= va + l.list_off && list + 3 * 16 <= va + l.blocks_off;
            for (uint32_t sg = 0; sg < 3; ++sg) {
                const uint8_t* e = buf.data() + (list - va) + sg * 16;
                const uint32_t b0 = abi::rd_le32(e), b1 = abi::rd_le32(e + 4);
                const uint32_t low = (l.block_bytes >> 8) - 1;
                ok &= (b0 & low) == ((2u << l.log4) - 1) && (b1 & low) == 1 && !abi::rd_le32(e + 8) && !abi::rd_le32(e + 12);
                for (uint32_t b = 0; b < 2; ++b) {
                    const uint64_t a = static_cast<uint64_t>(abi::rd_le32(e + 4 * b) & ~low) << 8;
                    ok &= a >= va + l.blocks_off && a + l.block_bytes <= va + l.bytes && a % l.block_bytes == 0;
                    seen.push_back(a);
                }
            }
        }
    check("lists", ok);
    std::sort(seen.begin(), seen.end());
    bool disjoint = seen.size() == 12 * 3 * 2;
    for (size_t i = 1; i < seen.size(); ++i) disjoint &= seen[i] - seen[i - 1] >= l.block_bytes;
    check("blocks disjoint", disjoint);
}

struct Proto {
    sc::Layout l;
    agxsim::Machine m;
    uint32_t list_entry(uint32_t core, uint32_t sg, uint32_t b) const {
        const auto& buf = m.stack_hw->buf;
        if (buf.size() < sc::kHdrBytes + (core + 1) * sc::kCoreBytes) return 0xbad;
        const uint64_t at = abi::rd_le64(buf.data() + sc::kHdrBytes + core * sc::kCoreBytes) - m.stack_hw->va + sg * 16 + 4 * b;
        return at + 4 <= buf.size() ? abi::rd_le32(buf.data() + at) : 0xbad;
    }
    uint32_t core_word(uint32_t core, uint32_t off) const {
        const auto& buf = m.stack_hw->buf;
        const size_t at = sc::kHdrBytes + core * sc::kCoreBytes + off;
        return at + 4 <= buf.size() ? abi::rd_le32(buf.data() + at) : 0xbad;
    }
};

// The request script of the protocol test; false on the first answer that differs from the model
static bool protocol(const std::vector<uint8_t>& code, bool report, std::map<size_t, std::array<uint8_t, 16>>* fields) {
    const uint32_t masks[2] = {0x3, 0x1};
    const sc::Cores c{2, 2, masks};
    Proto p;
    if (!scratch_rig::attach(p.m, 40, 0x2000000000ull, c, 2, 3, &p.l, &code)) return false;
    auto& hw = *p.m.stack_hw;
    hw.fields = fields;
    bool all = true;
    auto want = [&](const char* name, bool ok) {
        if (report) check(name, ok);
        if (report && !ok) std::printf("  helper: %s\n", hw.err.c_str());
        all &= ok;
    };
    uint32_t got[3][4], blocks[4] = {};
    // core 2 (cluster 1): three stacks, then refused
    for (uint32_t sg = 0; sg < 3; ++sg) {
        want("alloc", agxsim::Machine::helper_request(hw, 0, 3 + sg, got[sg]));
        for (uint32_t b = 0; b < 4; ++b) want("alloc blocks", got[sg][b] == p.list_entry(2, sg, b));
    }
    want("alloc full", !agxsim::Machine::helper_request(hw, 0, 3, blocks) && hw.err == "nack");
    want("alloc state", p.core_word(2, sc::kCoreCur) == 3 && p.core_word(2, sc::kCoreMax) == 3 && p.core_word(2, sc::kCoreFailed) == 1);
    want("alloc counts", p.core_word(2, sc::kCoreCounts + 12) == 1 && p.core_word(2, sc::kCoreCounts + 16) == 1 &&
                             p.core_word(2, sc::kCoreCounts + 20) == 1 && p.core_word(2, sc::kCoreCounts) == 0);
    // frees store the slots back into the last taken entry
    uint32_t back[4] = {got[2][0], got[2][1], 0x12345601u, 0};
    want("free", agxsim::Machine::helper_request(hw, 1, 0, back));
    want("free stores", p.list_entry(2, 2, 2) == 0x12345601u && p.core_word(2, sc::kCoreCur) == 2);
    want("realloc", agxsim::Machine::helper_request(hw, 0, 1, blocks) && blocks[2] == 0x12345601u);
    want("realloc max", p.core_word(2, sc::kCoreMax) == 3 && p.core_word(2, sc::kCoreCounts + 4) == 1);
    for (uint32_t k = 0; k < 3; ++k) {
        uint32_t b[4] = {got[2 - k][0], got[2 - k][1], got[2 - k][2], got[2 - k][3]};
        want("free all", agxsim::Machine::helper_request(hw, 1, 0, b));
    }
    want("free empty", !agxsim::Machine::helper_request(hw, 1, 0, blocks) && hw.err == "nack");
    want("lists back", p.list_entry(2, 0, 0) == got[0][0] && p.list_entry(2, 2, 1) == got[2][1] && p.list_entry(2, 2, 2) == got[2][2]);
    // another core uses its own entry, the size class saturates
    hw.core = 1;
    want("core 1", agxsim::Machine::helper_request(hw, 0, 40, blocks) && blocks[0] == p.list_entry(1, 0, 0));
    want("core 1 state", p.core_word(1, sc::kCoreCur) == 1 && p.core_word(1, sc::kCoreCounts + 60) == 1 && p.core_word(2, sc::kCoreCur) == 0);
    want("tg alloc", !agxsim::Machine::helper_request(hw, 4, 0, blocks) && hw.err == "nack");
    want("tg free", !agxsim::Machine::helper_request(hw, 5, 0, blocks) && hw.err == "nack");
    want("end", !agxsim::Machine::helper_request(hw, 15, 0, blocks) && hw.err == "helper exited");
    want("unknown op faults", !agxsim::Machine::helper_request(hw, 7, 0, blocks) && hw.err == "device access outside buffers");
    want("nacks", hw.nacks == 4);
    return all;
}

static void test_helper() {
    std::map<size_t, std::array<uint8_t, 16>> fields;
    const std::vector<uint8_t>& code = scratch_rig::helper_code();
    check("helper protocol", protocol(code, true, &fields));
    // Mutation check: every decoded bit of the executed instructions, a flip has to change an answer or fault
    uint32_t tried = 0, detected = 0;
    for (auto& [pc, f] : fields)
        for (uint32_t b = 0; b < 128; ++b) {
            if (!(f[b / 8] >> (b % 8) & 1) || pc + b / 8 >= code.size()) continue;
            std::vector<uint8_t> mut = code;
            mut[pc + b / 8] ^= static_cast<uint8_t>(1u << (b % 8));
            ++tried;
            if (!protocol(mut, false, nullptr)) ++detected;
            else if (std::getenv("SCRATCH_SURVIVORS")) std::printf("survivor pc %zu bit %u\n", pc, b);
        }
    std::printf("helper mutations: %u of %u detected (%u%%)\n", detected, tried, tried ? 100 * detected / tried : 0);
    check("helper mutations", tried > 500 && detected * 100 >= tried * 80);
}

// A spilling program: values per lane through a stack the helper handed out, landing at the modelled block offsets
static void test_spill() {
    gpu::Vec<uint8_t> code;
    isa::Emitter e(code);
    const uint32_t dwords = 72;
    e.stack_adjust(static_cast<int32_t>(dwords));
    e.get_sr(isa::d32(2), isa::Sr::kThreadPosInGridX);
    e.iadd(isa::d32(3), isa::r32(2), isa::imm8(100));
    e.stack_store(isa::MemFmt::kI32, 0x1, isa::r32(2), 4);
    e.stack_store(isa::MemFmt::kI32, 0x1, isa::r32(3), 4 * 70);
    e.mov_imm(isa::d32(2), 0), e.mov_imm(isa::d32(3), 0);
    e.stack_load(isa::MemFmt::kI32, 0x1, isa::d32(4), 4 * 70, 0);
    e.stack_load(isa::MemFmt::kI32, 0x1, isa::d32(5), 4, 1);
    e.wait(0), e.wait(1);
    e.stack_adjust(-static_cast<int32_t>(dwords));
    e.stop();
    const std::vector<uint8_t> prog(code.data(), code.data() + code.size());
    const uint32_t mask = 0xf;
    const sc::Cores c{1, 4, &mask};
    agxsim::Machine m;
    m.lanes = 32;
    for (uint32_t l = 0; l < 32; ++l) m.sr_pos[0][l] = 7 * l;
    sc::Layout l;
    check("spill attach", scratch_rig::attach(m, dwords, 0x3000000000ull, c, 3, 2, &l));
    check("spill layout", l.log4 == 1 && l.blocks == 3);
    const bool ran = m.run(prog);
    check("spill runs", ran);
    if (!ran) std::printf("  %s\n", m.err.c_str());
    bool ok = true;
    for (uint32_t i = 0; i < 32; ++i) ok &= m.g32(8, i) == 7 * i + 100 && m.g32(10, i) == 7 * i;
    check("spill round trip", ok);
    check("spill alloc free", m.stack_hw->allocs == 1 && m.stack_hw->frees == 1 && m.stack_hw->nacks == 0);
    // core 3 took its first list entry: dword 1 in block 0, dword 70 in block 2 at dword 70 - 64
    const auto& blk = m.mem.at(0x3000000000ull + l.blocks_off);
    const uint64_t core3 = (3ull * l.subgroups) * l.blocks * l.block_bytes;
    bool at = true;
    for (uint32_t i = 0; i < 32; ++i) {
        at &= abi::rd_le32(blk.data() + core3 + (1 * 32 + i) * 4) == 7 * i;
        at &= abi::rd_le32(blk.data() + core3 + 2 * l.block_bytes + (6 * 32 + i) * 4) == 7 * i + 100;
    }
    check("spill block offsets", at);
    const uint32_t cur = abi::rd_le32(m.stack_hw->buf.data() + sc::kHdrBytes + 3 * sc::kCoreBytes + sc::kCoreCur);
    check("spill freed", cur == 0);
    // without stack memory the group faults
    agxsim::Machine f;
    f.lanes = 32;
    scratch_rig::attach(f, dwords, 0x3000000000ull, c, 3, 1);
    f.stack_hw->buf[sc::kHdrBytes + 3 * sc::kCoreBytes + sc::kCoreCur] = 1;
    check("spill refused", !f.run(prog) && f.err.find("no stack memory") != std::string::npos);
}

int main() {
    test_encodings();
    test_sizes();
    test_fill();
    test_helper();
    test_spill();
    std::printf("scratch_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
