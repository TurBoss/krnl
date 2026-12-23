// Arm Mali Valhall (v10) command stream instructions: 64-bit words, opcode in bits 63:56
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::valhall::cs {

// Opcodes and field positions after Mesa's genxml/v10.xml ("CS ..." structs), checked by test/cs_test.cc
enum class Op : uint8_t {
    kNop = 0, kMove48 = 1, kMove32 = 2, kWait = 3, kRunCompute = 4, kRunTiling = 5, kRunIdvs = 6, kRunFragment = 7,
    kRunFullscreen = 8, kFinishTiling = 9, kFinishFragment = 11, kAddImm32 = 16, kAddImm64 = 17, kUmin32 = 18,
    kLoadMultiple = 20, kStoreMultiple = 21, kBranch = 22, kSetSbEntry = 23, kProgressWait = 24,
    kSetExceptionHandler = 25, kCall = 32, kJump = 33, kReqResource = 34, kFlushCache2 = 36, kSyncAdd32 = 37,
    kSyncSet32 = 38, kSyncWait32 = 39, kStoreState = 40, kProtRegion = 41, kProgressStore = 42, kProgressLoad = 43,
    kRunComputeIndirect = 44, kErrorBarrier = 47, kHeapSet = 48, kHeapOperation = 49, kTracePoint = 50,
    kSyncAdd64 = 51, kSyncSet64 = 52, kSyncWait64 = 53,
};

enum class Cond : uint8_t { kLequal = 0, kGreater = 1, kEqual = 2, kNequal = 3, kLess = 4, kGequal = 5, kAlways = 6 };
enum class State : uint8_t { kTimestamp = 0, kCycleCount = 1, kDisjointCount = 2, kErrorStatus = 3 };
enum class HeapOp : uint8_t { kVertexTilerStarted = 0, kVertexTilerCompleted = 1, kFragmentCompleted = 3 };
constexpr uint32_t kFlushNone = 0, kFlushClean = 1, kFlushCleanInvalidate = 3; // L2 and LSC
constexpr uint32_t kOtherInvalidate = 2;
constexpr uint32_t kScopeSystem = 0, kScopeCsg = 2;

constexpr uint64_t field(uint64_t v, uint32_t start, uint32_t size) {
    return (v & (size >= 64 ? ~0ull : (1ull << size) - 1)) << start;
}
constexpr uint64_t get(uint64_t w, uint32_t start, uint32_t size) {
    return (w >> start) & (size >= 64 ? ~0ull : (1ull << size) - 1);
}
constexpr Op opcode(uint64_t w) { return Op(w >> 56); }
constexpr uint64_t op(Op o) { return uint64_t(o) << 56; }

constexpr uint64_t nop() { return op(Op::kNop); }
constexpr uint64_t move48(uint32_t dst, uint64_t imm) { return op(Op::kMove48) | field(dst, 48, 8) | field(imm, 0, 48); }
constexpr uint64_t move32(uint32_t dst, uint32_t imm) { return op(Op::kMove32) | field(dst, 48, 8) | imm; }
constexpr uint64_t wait(uint32_t sb_mask, bool progress = false) {
    return op(Op::kWait) | field(sb_mask, 16, 16) | field(progress, 32, 1);
}
constexpr uint64_t add_imm32(uint32_t dst, uint32_t src, int32_t imm) {
    return op(Op::kAddImm32) | field(dst, 48, 8) | field(src, 40, 8) | uint32_t(imm);
}
constexpr uint64_t add_imm64(uint32_t dst, uint32_t src, int32_t imm) {
    return op(Op::kAddImm64) | field(dst, 48, 8) | field(src, 40, 8) | uint32_t(imm);
}
constexpr uint64_t umin32(uint32_t dst, uint32_t src0, uint32_t src1) {
    return op(Op::kUmin32) | field(dst, 48, 8) | field(src0, 40, 8) | field(src1, 32, 8);
}
// Registers base.. selected by mask from or to [addr_reg pair + offset]
constexpr uint64_t load_multiple(uint32_t base, uint32_t addr, uint32_t mask, int32_t offset) {
    return op(Op::kLoadMultiple) | field(base, 48, 8) | field(addr, 40, 8) | field(mask, 16, 16) | field(uint32_t(offset), 0, 16);
}
constexpr uint64_t store_multiple(uint32_t base, uint32_t addr, uint32_t mask, int32_t offset) {
    return op(Op::kStoreMultiple) | field(base, 48, 8) | field(addr, 40, 8) | field(mask, 16, 16) | field(uint32_t(offset), 0, 16);
}
// Branch by offset instructions when register value compares with 0 as cond says
constexpr uint64_t branch(Cond cond, uint32_t value, int32_t offset) {
    return op(Op::kBranch) | field(value, 40, 8) | field(uint32_t(cond), 28, 4) | field(uint32_t(offset), 0, 16);
}
constexpr uint64_t set_sb_entry(uint32_t endpoint, uint32_t other) {
    return op(Op::kSetSbEntry) | field(endpoint, 0, 4) | field(other, 4, 4);
}
constexpr uint64_t progress_wait(uint32_t src, uint32_t queue) {
    return op(Op::kProgressWait) | field(src, 40, 8) | field(queue, 0, 5);
}
constexpr uint64_t set_exception_handler(uint32_t addr, uint32_t len, uint32_t type) {
    return op(Op::kSetExceptionHandler) | field(addr, 40, 8) | field(len, 32, 8) | field(type, 0, 8);
}
// Run the stream at the GPU address in the addr register pair, length in bytes in the len register
constexpr uint64_t call(uint32_t addr, uint32_t len) { return op(Op::kCall) | field(addr, 40, 8) | field(len, 32, 8); }
constexpr uint64_t jump(uint32_t addr, uint32_t len) { return op(Op::kJump) | field(addr, 40, 8) | field(len, 32, 8); }
constexpr uint64_t req_resource(bool compute, bool fragment, bool tiler, bool idvs) {
    return op(Op::kReqResource) | field(compute, 0, 1) | field(fragment, 1, 1) | field(tiler, 2, 1) | field(idvs, 3, 1);
}
constexpr uint64_t flush_cache2(uint32_t l2, uint32_t lsc, uint32_t other, uint32_t sb_mask, uint32_t flush_id,
                                uint32_t signal) {
    return op(Op::kFlushCache2) | field(signal, 48, 4) | field(flush_id, 40, 8) | field(sb_mask, 16, 16) |
           field(other, 8, 4) | field(lsc, 4, 4) | field(l2, 0, 4);
}
namespace detail {
constexpr uint64_t sync(Op o, uint32_t addr, uint32_t data, uint32_t scope, uint32_t sb_mask, uint32_t signal, bool propagate) {
    return op(o) | field(signal, 48, 4) | field(addr, 40, 8) | field(data, 32, 8) | field(sb_mask, 16, 16) |
           field(scope, 1, 2) | field(propagate, 0, 1);
}
constexpr uint64_t sync_wait(Op o, uint32_t addr, uint32_t data, Cond cond, bool reject) {
    return op(o) | field(addr, 40, 8) | field(data, 32, 8) | field(uint32_t(cond), 28, 4) | field(reject, 0, 1);
}
} // namespace detail
// [addr pair] += data (register or pair) after the scoreboard entries of sb_mask, signalling entry signal
constexpr uint64_t sync_add32(uint32_t addr, uint32_t data, uint32_t scope, uint32_t sb_mask, uint32_t signal = 0, bool propagate = false) {
    return detail::sync(Op::kSyncAdd32, addr, data, scope, sb_mask, signal, propagate);
}
constexpr uint64_t sync_set32(uint32_t addr, uint32_t data, uint32_t scope, uint32_t sb_mask, uint32_t signal = 0, bool propagate = false) {
    return detail::sync(Op::kSyncSet32, addr, data, scope, sb_mask, signal, propagate);
}
constexpr uint64_t sync_add64(uint32_t addr, uint32_t data, uint32_t scope, uint32_t sb_mask, uint32_t signal = 0, bool propagate = false) {
    return detail::sync(Op::kSyncAdd64, addr, data, scope, sb_mask, signal, propagate);
}
constexpr uint64_t sync_set64(uint32_t addr, uint32_t data, uint32_t scope, uint32_t sb_mask, uint32_t signal = 0, bool propagate = false) {
    return detail::sync(Op::kSyncSet64, addr, data, scope, sb_mask, signal, propagate);
}
// Wait until [addr pair] compares with the data register as cond says
constexpr uint64_t sync_wait32(uint32_t addr, uint32_t data, Cond cond, bool reject = false) {
    return detail::sync_wait(Op::kSyncWait32, addr, data, cond, reject);
}
constexpr uint64_t sync_wait64(uint32_t addr, uint32_t data, Cond cond, bool reject = false) {
    return detail::sync_wait(Op::kSyncWait64, addr, data, cond, reject);
}
constexpr uint64_t store_state(uint32_t addr, int32_t offset, State s, uint32_t sb_mask, uint32_t signal = 0) {
    return op(Op::kStoreState) | field(signal, 48, 4) | field(addr, 40, 8) | field(uint32_t(s), 32, 8) |
           field(sb_mask, 16, 16) | field(uint32_t(offset), 0, 16);
}
constexpr uint64_t run_compute(uint32_t task_increment, uint32_t axis, uint32_t srt, uint32_t spd, uint32_t tsd,
                               uint32_t fau, bool progress = false) {
    return op(Op::kRunCompute) | field(fau, 46, 2) | field(tsd, 44, 2) | field(spd, 42, 2) | field(srt, 40, 2) |
           field(progress, 32, 1) | field(axis, 14, 2) | field(task_increment, 0, 14);
}
constexpr uint64_t run_compute_indirect(uint32_t wg_per_task, uint32_t srt, uint32_t spd, uint32_t tsd, uint32_t fau,
                                        bool progress = false) {
    return op(Op::kRunComputeIndirect) | field(fau, 46, 2) | field(tsd, 44, 2) | field(spd, 42, 2) |
           field(srt, 40, 2) | field(progress, 32, 1) | field(wg_per_task, 0, 16);
}
struct IdvsSel {
    bool malloc = false, draw_id = false, varying_srt = false, varying_fau = false, varying_tsd = false,
         fragment_srt = false, fragment_tsd = false;
};
constexpr uint64_t run_idvs(uint32_t flags_override, const IdvsSel& s, uint32_t draw_id_reg, bool progress = false) {
    return op(Op::kRunIdvs) | field(draw_id_reg, 40, 8) | field(s.fragment_tsd, 39, 1) | field(s.fragment_srt, 38, 1) |
           field(s.varying_tsd, 37, 1) | field(s.varying_fau, 36, 1) | field(s.varying_srt, 35, 1) |
           field(s.draw_id, 34, 1) | field(s.malloc, 33, 1) | field(progress, 32, 1) | flags_override;
}
constexpr uint64_t run_fragment(bool tem, uint32_t tile_order, bool progress = false) {
    return op(Op::kRunFragment) | field(progress, 32, 1) | field(tile_order, 4, 4) | field(tem, 0, 1);
}
constexpr uint64_t run_fullscreen(uint32_t flags_override, uint32_t dcd_reg, bool progress = false) {
    return op(Op::kRunFullscreen) | field(dcd_reg, 40, 8) | field(progress, 32, 1) | flags_override;
}
constexpr uint64_t finish_tiling(bool progress = false) { return op(Op::kFinishTiling) | field(progress, 32, 1); }
constexpr uint64_t finish_fragment(bool increment, uint32_t sb_mask, uint32_t first_chunk, uint32_t last_chunk, uint32_t signal) {
    return op(Op::kFinishFragment) | field(signal, 48, 4) | field(first_chunk, 40, 8) | field(last_chunk, 32, 8) |
           field(sb_mask, 16, 16) | field(increment, 0, 1);
}
constexpr uint64_t heap_set(uint32_t addr) { return op(Op::kHeapSet) | field(addr, 40, 8); }
constexpr uint64_t heap_operation(HeapOp o, uint32_t sb_mask, uint32_t signal) {
    return op(Op::kHeapOperation) | field(signal, 48, 4) | field(uint32_t(o), 32, 3) | field(sb_mask, 16, 16);
}
constexpr uint64_t error_barrier() { return op(Op::kErrorBarrier); }
constexpr uint64_t prot_region(uint32_t bytes) { return op(Op::kProtRegion) | field(bytes >> 3, 0, 16); }
constexpr uint64_t progress_store(uint32_t src) { return op(Op::kProgressStore) | field(src, 40, 8); }
constexpr uint64_t progress_load(uint32_t dst) { return op(Op::kProgressLoad) | field(dst, 48, 8); }

} // namespace fb::valhall::cs
