// Power ISA 3.0 Book III: radix tree translation, and the registers and interrupts of a hypervisor's guests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw::ppc {

// Entries of a radix tree, big endian in memory ("Radix Tree Page Directory Entry", "Radix Tree Page Table Entry")
constexpr uint64_t kRadixValid = 1ull << 63, kRadixLeaf = 1ull << 62;
constexpr uint64_t kRadixRpn = 0x01FFFFFFFFFFF000;     // of a leaf
constexpr uint64_t kRadixNextBase = 0x0FFFFFFFFFFFFF00; // NLB of a directory entry
constexpr uint64_t kRadixNextSize = 0x1F;              // NLS: the next level has 2^NLS entries
constexpr uint64_t kRadixReferenced = 0x100, kRadixChanged = 0x80;
constexpr uint64_t kRadixPrivileged = 8, kRadixRead = 4, kRadixReadWrite = 2, kRadixExecute = 1; // EAA
constexpr unsigned kRadixMinLevelBits = 5;

// The shape the ISA's implementations have: 52 bits by a root of 2^13 entries and three levels of 2^9
constexpr unsigned kRadixBits = 52, kRadixRootBits = 13, kRadixLevelBits = 9;

// Second doubleword of a partition table entry, and first of a process table entry
constexpr uint64_t kProcessTableBase = 0x0FFFFFFFFFFFF000; // PRTB
constexpr uint64_t kProcessTableSize = 0x1F;               // PRTS: 2^(12 + PRTS) bytes
constexpr unsigned kProcessEntryBytes = 16;
constexpr uint64_t kRootBase = kRadixNextBase, kRootSize = kRadixNextSize; // RPDB, RPDS
// RTS: the tree translates 2^(RTS + 31) bytes
constexpr unsigned radix_tree_bits(uint64_t entry) {
    return 31 + static_cast<unsigned>(((entry >> 61) & 3) << 3 | ((entry >> 5) & 7));
}
constexpr uint64_t radix_tree_size(unsigned bits) {
    return static_cast<uint64_t>((bits - 31) >> 3) << 61 | static_cast<uint64_t>((bits - 31) & 7) << 5;
}

constexpr uint64_t kMsrSf = 1ull << 63, kMsrEe = 1ull << 15, kMsrPr = 1ull << 14, kMsrFp = 1ull << 13, kMsrMe = 1ull << 12;
constexpr uint64_t kMsrIr = 1ull << 5, kMsrDr = 1ull << 4, kMsrRi = 1ull << 1, kMsrLe = 1ull << 0;
constexpr uint64_t kRealAddress = 0x0FFFFFFFFFFFFFFF; // of an effective address with translation off
constexpr uint64_t kSrr1Status = 0x783F0000; // bits 33:36 and 42:47, which an interrupt sets or clears

constexpr uint64_t kLpcrDpfd = 7ull << 52, kLpcrIle = 1ull << 25, kLpcrAil = 3ull << 23, kLpcrLd = 1ull << 17;
constexpr uint64_t kLpcrMer = 1ull << 11; // a mediated external interrupt is requested
constexpr unsigned kLpcrAilShift = 23;
// Where interrupts go with AIL 2 and 3 and translation on
constexpr uint64_t kAilOffset2 = 0x18000, kAilOffset3 = 0xC000000000004000;

// Facilities of HFSCR, by bit number
constexpr uint64_t kHfscrFp = 1ull << 0, kHfscrVecVsx = 1ull << 1, kHfscrDscr = 1ull << 2, kHfscrTar = 1ull << 8;
constexpr uint64_t kHfscrScv = 1ull << 12, kHfscrPrefix = 1ull << 13; // prefixed instructions: ISA 3.1

// Interrupt vectors
constexpr uint64_t kVecExternal = 0x500, kVecDecrementer = 0x900, kVecHdec = 0x980, kVecSyscall = 0xC00;
constexpr uint64_t kVecHdsi = 0xE00, kVecHisi = 0xE20, kVecHea = 0xE40, kVecHvirt = 0xEA0, kVecHfac = 0xF80;

// HDSISR of a hypervisor data storage interrupt
constexpr uint64_t kDsisrNoPte = 0x40000000, kDsisrProtection = 0x08000000, kDsisrStore = 0x02000000;
constexpr uint64_t kDsisrProcessTable = 0x00020000; // while the guest's process table or its tree were read

constexpr uint32_t kDecMax = 0x7FFFFFFF; // of a decrementer of 32 bits

} // namespace hw::ppc
