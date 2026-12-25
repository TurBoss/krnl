// vrtl: what translated code works on
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/vm.h"
#include "abi/vm_x86.h"

#include <stdint.h>

namespace vrtl {

class Interpreter;
struct Region;

// The last operation that set flags: they are computed from its operands when something reads them.
enum class FlagOp : uint8_t { kNone, kAdd, kSub, kLogic, kInc, kDec, kShl, kShr, kSar, kShld, kShrd, kProduct };

struct JitState {
    static constexpr uint32_t kPageShift = 12, kLines = 64, kNoPage = 1;

    // Offsets below the ends need no more checks for accesses of up to 4 bytes.
    struct Segment {
        uint32_t base = 0, load_end = 0, store_end = 0;
    };
    // Pages of RAM: the host's address is host plus the guest's
    struct alignas(16) Line {
        uint32_t load = kNoPage, store = kNoPage;
        uintptr_t host = 0;
    };

    abi::x86::VmRegs g{};
    uint32_t flags = 0; // FlagOp, and the bytes of its operands from bit 8 on
    uint32_t a = 0, b = 0, c = 0;
    int32_t budget = 0;  // instructions until the code returns, counted in loops
    uint32_t failed = 0; // the access has to be left to the interpreter
    uint32_t retry = 0;  // the code returned before an instruction that the interpreter has to carry out
    Segment segments[6]{};
    Line lines[kLines]{};
    uint8_t* direct_ram = nullptr;
    const uint8_t* code_map = nullptr; // 1 byte per 16 bytes of [0, direct_end), non-zero if code overlaps [va, va+3]
    uint32_t direct_end = 0;           // va < direct_end is contiguous RAM with no VGA/shown windows
    Interpreter* interpreter = nullptr;
    const Region* region = nullptr; // that runs

    void settle(); // brings g.rflags up to date
    void flush() {
        for (Line& l : lines) l = Line{};
    }
};

// Called by translated code
struct JitCalls {
    static uintptr_t load(JitState* s, uintptr_t seg, uintptr_t offset, uintptr_t bytes);
    static void store(JitState* s, uintptr_t seg, uintptr_t offset, uintptr_t bytes, uintptr_t v);
    static uintptr_t condition(JitState* s, uintptr_t cc);
    static uintptr_t step(JitState* s, const void* insn); // 0: the code has to return
};

} // namespace vrtl
