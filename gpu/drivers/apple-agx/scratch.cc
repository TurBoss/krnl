// Apple AGX spill stacks: per-core scratch buffers and the helper program that hands their blocks out
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/scratch.h"

#include "abi/endian.h"
#include "drivers/apple-agx/isa.h"

namespace fb::apple_agx::scratch {

uint32_t Cores::index(uint32_t k, uint32_t c) const {
    uint32_t p = 1;
    while (p < per_cluster) p <<= 1;
    return k * p + c;
}

uint32_t Cores::count() const {
    uint32_t n = 0;
    for (uint32_t k = 0; k < clusters; ++k)
        for (uint32_t c = 0; c < per_cluster; ++c) n += present(k, c);
    return n;
}

bool unpack_masks(const uint32_t* packed, uint32_t words, uint32_t clusters, uint32_t per_cluster, gpu::Vec<uint32_t>& out) {
    if (!per_cluster || per_cluster > 32 || uint64_t{clusters} * per_cluster > uint64_t{words} * 32) return false;
    out.clear();
    for (uint32_t k = 0; k < clusters; ++k) {
        uint32_t m = 0;
        for (uint32_t c = 0; c < per_cluster; ++c) {
            const uint32_t bit = k * per_cluster + c;
            m |= (packed[bit / 32] >> (bit % 32) & 1u) << c;
        }
        if (!out.push(m)) return false;
    }
    return true;
}

uint32_t bucket(uint32_t dwords) {
    if (!dwords) return 0;
    const uint32_t units = (dwords + kUnitDwords - 1) / kUnitDwords;
    uint32_t log = 0;
    while ((1u << log) < units) ++log;
    return 1 + log < kBuckets - 1 ? 1 + log : kBuckets - 1;
}

bool layout(uint32_t dwords, const Cores& c, Layout& l, uint32_t subgroups) {
    l = {};
    if (!dwords || dwords > kMaxDwords || !c.masks || !subgroups) return false;
    l.subgroups = subgroups;
    const uint32_t units = (dwords + kUnitDwords - 1) / kUnitDwords;
    uint32_t log2 = 0;
    while ((2u << log2) <= units) ++log2;
    uint32_t log4 = log2 / 2;
    uint32_t blocks = (dwords + (kUnitDwords << 2 * log4) - 1) / (kUnitDwords << 2 * log4);
    if (log4 > kMaxLog4) log4 = kMaxLog4, blocks = kMaxBlocks; // the largest stacks use four of the largest blocks
    else if (blocks == kMaxBlocks) ++log4, blocks = 1;
    l.log4 = log4, l.blocks = blocks;
    l.dwords = (kUnitDwords << 2 * log4) * blocks;
    l.block_bytes = kThreads * 4 * (kUnitDwords << 2 * log4);
    for (uint32_t k = 0; k < c.clusters; ++k)
        for (uint32_t i = 0; i < c.per_cluster; ++i)
            if (c.present(k, i)) ++l.cores, l.entries = c.index(k, i) + 1;
    if (!l.cores) return false;
    l.list_off = (kHdrBytes + uint64_t{l.entries} * kCoreBytes + kListEntryBytes - 1) & ~uint64_t{kListEntryBytes - 1};
    const uint64_t lists = l.list_off + uint64_t{l.cores} * subgroups * kListEntryBytes;
    l.blocks_off = (lists + l.block_bytes - 1) / l.block_bytes * l.block_bytes;
    l.bytes = l.blocks_off + uint64_t{l.block_bytes} * blocks * subgroups * l.cores;
    return true;
}

uint32_t block_word(const Layout& l, uint64_t va, uint32_t block) {
    if (block >= l.blocks) return 0;
    const uint32_t base = static_cast<uint32_t>((va + uint64_t{block} * l.block_bytes) >> kAddrShift);
    return block ? base | 1u : base | ((2u << l.log4) - 1u); // size in the low bits of the first (agx_scratch.c:157-168)
}

void fill(const Layout& l, const Cores& c, uint8_t* cpu, uint64_t va) {
    abi::wr_le32(cpu, l.subgroups);
    uint64_t list = l.list_off, blocks = l.blocks_off;
    for (uint32_t k = 0; k < c.clusters; ++k)
        for (uint32_t i = 0; i < c.per_cluster; ++i) {
            if (!c.present(k, i)) continue;
            abi::wr_le64(cpu + kHdrBytes + uint64_t{c.index(k, i)} * kCoreBytes + kCoreList, va + list);
            for (uint32_t sg = 0; sg < l.subgroups; ++sg, list += kListEntryBytes, blocks += uint64_t{l.block_bytes} * l.blocks)
                for (uint32_t b = 0; b < kMaxBlocks; ++b) abi::wr_le32(cpu + list + b * 4, block_word(l, va + blocks, b));
        }
}

namespace {

using namespace isa;

// Registers of the helper program (one thread): r2:r3 the buffer, r8:r9 the core's block list
constexpr uint32_t kHdr = 2, kCore = 4, kEntry = 5, kSubs = 6, kList = 8, kOp = 10, kArg = 11, kCur = 12,
                   kMax = 13, kFailed = 14, kCurAt = 15, kNew = 16, kNewMax = 17, kCnt = 18, kCntAt = 19, kIdx = 20,
                   kFailAt = 21, kBlk = 24, kAddr = 28, kZero = 30, kTmp = 31;

// Writes back before the helper exits (agx_compile.c:1591-1599, barriers of agx_opcodes.py:412-425)
void fence_exit(Emitter& e) {
    e.memory_barrier(1, 2, 9);
    e.memory_barrier(0, 3, 3);
    e.memory_barrier(2, 2, 9);
    e.memory_barrier(0, 3, 0);
    e.memory_barrier(2, 1, 9);
}

// Lanes where reg == v stay active; returns the jump over the body for none
size_t when_eq(Emitter& e, uint32_t reg, uint32_t v) {
    e.if_icmp(ICond::kUeq, r32(reg), imm8(v), 1);
    return e.jmp_exec_none();
}

} // namespace

bool helper_program(gpu::Vec<uint8_t>& code) {
    code.clear();
    Emitter e(code);
    const Src hdr = r64(kHdr);
    e.get_sr(d32(kHdr), Sr::kHelperArgLo);
    e.get_sr(d32(kHdr + 1), Sr::kHelperArgHi);
    e.get_sr(d32(kCore), Sr::kCoreIndex);
    e.mov_imm(d32(kTmp), kCoreBytes / 4);
    e.imadd(d32(kEntry), r32(kCore), r32(kTmp), imm8(kHdrBytes / 4)); // dword index of the core's entry
    e.device_load(MemFmt::kI32, 1, r32(kSubs), hdr, imm16(0), true, 0, 0);
    e.device_load(MemFmt::kI32, 3, r32(kList), hdr, r32(kEntry), true, 0, 0);
    e.iadd(d32(kCurAt), r32(kEntry), imm8(kCoreCur / 4));
    e.iadd(d32(kFailAt), r32(kEntry), imm8(kCoreFailed / 4));
    e.iadd(d32(kCntAt), r32(kEntry), imm8(kCoreCounts / 4));
    e.mov_imm(d32(kZero), 0);
    e.wait(0);

    const size_t loop = e.pos();
    e.doorbell(kDbNext);
    e.get_sr(d32(kOp), Sr::kHelperOp);
    e.get_sr(d32(kArg), Sr::kHelperArgLo);

    // kStackAlloc: the next free entry of the core's list into the stack slots, statistics by size class
    size_t skip = when_eq(e, kOp, kStackAlloc);
    e.device_load(MemFmt::kI32, 7, r32(kCur), hdr, r32(kCurAt), true, 0, 0); // cur, max, failed
    e.wait(0);
    e.if_icmp(ICond::kUlt, r32(kCur), r32(kSubs), 1);
    e.iadd(d32(kNew), r32(kCur), imm8(1));
    e.icmpsel(ICond::kUgt, d32(kNewMax), r32(kNew), r32(kMax), r32(kNew), r32(kMax));
    e.device_store(MemFmt::kI32, 3, r32(kNew), hdr, r32(kCurAt), true, 0, 0);
    e.icmpsel(ICond::kUlt, d32(kTmp), r32(kArg), imm8(kBuckets), r32(kArg), imm8(kBuckets - 1));
    e.iadd(d32(kTmp), r32(kCntAt), r32(kTmp));
    e.device_load(MemFmt::kI32, 1, r32(kCnt), hdr, r32(kTmp), true, 0, 0);
    e.iadd(d32(kIdx), r32(kZero), r32(kCur), false, 2); // 4 dwords per list entry
    e.device_load(MemFmt::kI32, 15, r32(kBlk), r64(kList), r32(kIdx), true, 0, 1);
    e.wait(0);
    e.iadd(d32(kCnt), r32(kCnt), imm8(1));
    e.device_store(MemFmt::kI32, 1, r32(kCnt), hdr, r32(kTmp), true, 0, 0);
    e.wait(1);
    for (uint32_t b = 0; b < kMaxBlocks; ++b) e.stack_map(b, r32(kBlk + b));
    e.wait(0);
    e.doorbell(kDbAck);
    e.else_icmp(ICond::kUeq, imm8(0), imm8(0), 1);
    e.iadd(d32(kFailed), r32(kFailed), imm8(1));
    e.device_store(MemFmt::kI32, 1, r32(kFailed), hdr, r32(kFailAt), true, 0, 0);
    e.wait(0);
    e.doorbell(kDbNack);
    e.pop_exec(1);
    e.patch_branch(skip, e.pos());
    e.pop_exec(1);

    // kStackFree: the slots go back to the last taken entry
    skip = when_eq(e, kOp, kStackFree);
    e.device_load(MemFmt::kI32, 1, r32(kCur), hdr, r32(kCurAt), true, 0, 0);
    e.wait(0);
    e.if_icmp(ICond::kUeq, r32(kCur), imm8(0), 1);
    e.doorbell(kDbNack);
    e.else_icmp(ICond::kUeq, imm8(0), imm8(0), 1);
    e.iadd(d32(kCur), r32(kCur), imm8(1), true);
    e.device_store(MemFmt::kI32, 1, r32(kCur), hdr, r32(kCurAt), true, 0, 0);
    for (uint32_t b = 0; b < kMaxBlocks; ++b) e.stack_unmap(d32(kBlk + b), b);
    e.iadd(d32(kIdx), r32(kZero), r32(kCur), false, 2);
    e.device_store(MemFmt::kI32, 15, r32(kBlk), r64(kList), r32(kIdx), true, 0, 0);
    e.wait(0);
    e.doorbell(kDbAck);
    e.pop_exec(1);
    e.patch_branch(skip, e.pos());
    e.pop_exec(1);

    // Threadgroup memory for preemption is not offered (helper.cl:72-81)
    e.icmpsel(ICond::kUeq, d32(kTmp), r32(kOp), imm8(kTgFree), imm8(kTgAlloc), r32(kOp));
    skip = when_eq(e, kTmp, kTgAlloc);
    e.doorbell(kDbNack);
    e.patch_branch(skip, e.pos());
    e.pop_exec(1);

    skip = when_eq(e, kOp, kEnd);
    fence_exit(e);
    e.stop();
    e.patch_branch(skip, e.pos());
    e.pop_exec(1);

    // Any other request: a write to 0xdead0000 | op << 8 faults visibly, then exit (helper.cl:88-92)
    e.if_icmp(ICond::kUgt, r32(kOp), imm8(kStackFree), 1);
    e.if_icmp(inv(ICond::kUeq), r32(kTmp), imm8(kTgAlloc), 1);
    e.if_icmp(inv(ICond::kUeq), r32(kOp), imm8(kEnd), 1);
    skip = e.jmp_exec_none();
    e.mov_imm(d32(kAddr), 0xdead0000u);
    e.mov_imm(d32(kTmp), 256);
    e.imadd(d32(kAddr), r32(kOp), r32(kTmp), r32(kAddr));
    e.mov_imm(d32(kAddr + 1), 0);
    e.device_store(MemFmt::kI32, 1, r32(kZero), r64(kAddr), imm16(0), true, 0, 0);
    e.wait(0);
    fence_exit(e);
    e.stop();
    e.patch_branch(skip, e.pos());
    e.pop_exec(3);
    e.patch_branch(e.jmp_exec_any(), loop);
    return !code.empty();
}

} // namespace fb::apple_agx::scratch
