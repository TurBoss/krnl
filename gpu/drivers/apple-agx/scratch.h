// Apple AGX spill stacks: per-core scratch buffers and the helper program that hands their blocks out
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The hardware asks a helper program (the render command's vertex and fragment helpers, the compute helper) for
// stack memory when a SIMD group of a spilling program needs it, and gives it back at the end. Protocol and block
// words as Mesa's agx_scratch.c and libagx/helper.cl document them; the buffer layout is this driver's own.

#pragma once

#include <stdint.h>

#include "core/vec.h"

namespace fb::apple_agx::scratch {

// agx_scratch.c:11-21: blocks of 8 << 2 log4 dwords per thread, at most 4 per SIMD group
constexpr uint32_t kUnitDwords = 8, kThreads = 32, kMaxLog4 = 6, kMaxBlocks = 4;
constexpr uint32_t kMaxDwords = (kUnitDwords << 2 * kMaxLog4) * kMaxBlocks;
constexpr uint32_t kAddrShift = 8;       // block words hold the address >> 8
constexpr uint32_t kSubgroups = 128;     // SIMD groups per core with a stack (agx_scratch.c:15-16, UNVERIFIED)
constexpr uint32_t kBuckets = 16;        // size classes the hardware passes with an allocation (helper.h:15)

// Requests and answers (helper.cl:9-19)
enum Op : uint32_t { kStackAlloc = 0, kStackFree = 1, kTgAlloc = 4, kTgFree = 5, kEnd = 15 };
constexpr uint32_t kDbNext = 32, kDbAck = 48, kDbNack = 49;

// Buffer: a header with the SIMD groups per core, one entry per core index, then the block lists and the blocks
constexpr uint32_t kHdrBytes = 8, kCoreBytes = 88, kListEntryBytes = 16;
constexpr uint32_t kCoreList = 0, kCoreCur = 8, kCoreMax = 12, kCoreFailed = 16, kCoreCounts = 24; // in an entry

// Cores of the GPU: per-cluster masks of present cores (regs.rs:279-293)
struct Cores {
    uint32_t clusters = 0, per_cluster = 0;
    const uint32_t* masks = nullptr;
    // Hardware core index of core c in cluster k: clusters at powers of two (agx_scratch.c:137-147, UNVERIFIED)
    uint32_t index(uint32_t k, uint32_t c) const;
    bool present(uint32_t k, uint32_t c) const { return k < clusters && c < per_cluster && (masks[k] >> c & 1u); }
    uint32_t count() const;
};
// Unpacks the packed core mask registers into one mask per cluster
bool unpack_masks(const uint32_t* packed, uint32_t words, uint32_t clusters, uint32_t per_cluster, gpu::Vec<uint32_t>& out);

struct Layout {
    uint32_t dwords = 0;          // stack per thread the blocks of a SIMD group hold
    uint32_t log4 = 0, blocks = 0; // block of kUnitDwords << 2 log4 dwords per thread, blocks per SIMD group
    uint32_t block_bytes = 0;     // also the alignment of the blocks
    uint32_t cores = 0, entries = 0; // present cores, core entries (highest index + 1)
    uint32_t subgroups = 0;       // stacks per core
    uint64_t list_off = 0, blocks_off = 0, bytes = 0;
};

// Size class of a stack (agx_scratch.c:53-70), as the USC registers word carries it
uint32_t bucket(uint32_t dwords);
// Smallest layout for stacks of dwords; false past kMaxDwords or without cores
bool layout(uint32_t dwords, const Cores& c, Layout& l, uint32_t subgroups = kSubgroups);
// Header, block lists and their block words for the buffer at va (zeroed memory)
void fill(const Layout& l, const Cores& c, uint8_t* cpu, uint64_t va);
// First block word and the following ones (bit 0 set when present) of one SIMD group's stack
uint32_t block_word(const Layout& l, uint64_t va, uint32_t block);

// The helper program for helper_arg = the buffer: serves kStackAlloc / kStackFree until kEnd (helper.cl:21-94)
bool helper_program(gpu::Vec<uint8_t>& code);

} // namespace fb::apple_agx::scratch
