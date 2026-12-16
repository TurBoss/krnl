// Symbol table of a program file
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"

namespace dbg {

class Symbols {
public:
    // False if the file cannot be read, has no symbols, or is another program than the one with this code range.
    bool load(const char* path, uint64_t code_lo, uint64_t code_hi);
    bool empty() const { return syms_.empty(); }

    // The function a breakpoint or variable name stands for.
    bool find(const char* name, uint64_t& addr) const;
    // Name of the symbol that contains addr, or nullptr.
    const char* name_of(uint64_t addr, uint64_t& offset) const;

private:
    struct Symbol {
        uint64_t addr, size;
        uint32_t name;
        uint8_t entry; // ppc64: distance of the entry for calls within the program
    };
    usr::Vec<Symbol> syms_;
    usr::Vec<char> names_;
};

} // namespace dbg
