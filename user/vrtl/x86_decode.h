// vrtl: x86 instructions, decoded for the interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace vrtl {

enum Seg : uint8_t { kEs, kCs, kSs, kDs, kFs, kGs };

constexpr uint16_t kOp0F = 0x100; // of the opcodes after 0Fh
constexpr size_t kMaxInsn = 15;
constexpr uint8_t kNoReg = 0xFF;

struct Insn {
    uint16_t op = 0;
    uint8_t len = 0;
    uint8_t size = 0;    // bytes of the operands
    uint8_t address = 0; // bytes of addresses
    uint8_t rep = 0;     // F2h or F3h
    bool rex = false;    // registers 4 to 7 are SPL to DIL
    uint8_t mod = 3, reg = 0, rm = 0;
    // The memory operand
    uint8_t base = kNoReg, index = kNoReg, scale = 0;
    Seg seg = kDs;
    bool rip = false; // relative to the next instruction
    int64_t disp = 0;
    int64_t imm = 0; // sign extended
};

// Decodes the instruction in the n bytes at p of code with addresses of mode (2, 4 or 8) bytes.
// False if they are too few or it is none of those that the interpreter knows.
bool decode(const uint8_t* p, size_t n, uint8_t mode, Insn& in);

} // namespace vrtl
