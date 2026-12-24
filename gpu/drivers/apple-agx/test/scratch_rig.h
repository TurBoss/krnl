// Host tests: spill stacks of the interpreter backed by the driver's scratch buffer and helper program
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <memory>
#include <vector>

#include "drivers/apple-agx/scratch.h"
#include "agx_sim.h"

namespace scratch_rig {

namespace sc = fb::apple_agx::scratch;

inline const std::vector<uint8_t>& helper_code() {
    static const std::vector<uint8_t> code = [] {
        gpu::Vec<uint8_t> c;
        sc::helper_program(c);
        return std::vector<uint8_t>(c.data(), c.data() + c.size());
    }();
    return code;
}

// Buffer for stacks of dwords at va: header and lists for the helper, blocks as the machine's memory
inline bool attach(agxsim::Machine& m, uint32_t dwords, uint64_t va, const sc::Cores& c, uint32_t core, uint32_t subgroups,
                   sc::Layout* out = nullptr, const std::vector<uint8_t>* code = nullptr) {
    sc::Layout l;
    if (!sc::layout(dwords, c, l, subgroups)) return false;
    std::vector<uint8_t> all(l.bytes);
    sc::fill(l, c, all.data(), va);
    auto& hw = m.stack_hw.emplace();
    hw.code = code ? code : &helper_code();
    hw.va = va, hw.core = core, hw.bucket = sc::bucket(dwords);
    hw.buf.assign(all.begin(), all.begin() + static_cast<long>(l.blocks_off));
    m.mem[va + l.blocks_off] = std::vector<uint8_t>(all.begin() + static_cast<long>(l.blocks_off), all.end());
    if (out) *out = l;
    return true;
}

} // namespace scratch_rig
