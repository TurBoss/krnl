// RISC-V hypervisor extension: CSR numbers and bits (The RISC-V Instruction Set Manual, Volume II, chapter "H")
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

// CSR numbers, as text for the assembler
#define KRNL_CSR_HSTATUS    "0x600"
#define KRNL_CSR_HEDELEG    "0x602"
#define KRNL_CSR_HIDELEG    "0x603"
#define KRNL_CSR_HTIMEDELTA "0x605"
#define KRNL_CSR_HCOUNTEREN "0x606"
#define KRNL_CSR_HTVAL      "0x643"
#define KRNL_CSR_HVIP       "0x645"
#define KRNL_CSR_HTINST     "0x64a"
#define KRNL_CSR_HGATP      "0x680"
#define KRNL_CSR_VSSTATUS   "0x200"
#define KRNL_CSR_VSIE       "0x204"
#define KRNL_CSR_VSTVEC     "0x205"
#define KRNL_CSR_VSSCRATCH  "0x240"
#define KRNL_CSR_VSEPC      "0x241"
#define KRNL_CSR_VSCAUSE    "0x242"
#define KRNL_CSR_VSTVAL     "0x243"
#define KRNL_CSR_VSATP      "0x280"

namespace hw::riscv {

constexpr uint64_t kHstatusSpv  = 1ull << 7;  // the trap came from a virtual mode; sret returns to one
constexpr uint64_t kHstatusSpvp = 1ull << 8;  // that mode was VS, not VU
constexpr uint64_t kHstatusVtw  = 1ull << 21; // WFI of the guest traps
constexpr uint64_t kHstatusVsxl64 = 2ull << 32;

constexpr uint64_t kHgatpSv39x4 = 8ull << 60;
constexpr unsigned kSv39x4Bits = 41; // of a guest physical address: a root of 2048 entries

constexpr uint64_t kSstatusSpie = 1ull << 5, kSstatusSpp = 1ull << 8;

// scause
constexpr uint64_t kCauseInterrupt = 1ull << 63;
constexpr uint64_t kCauseEcallVs = 10;
constexpr uint64_t kCauseGuestFetch = 20, kCauseGuestLoad = 21, kCauseVirtualInsn = 22, kCauseGuestStore = 23;

// What a guest handles itself: all its exceptions but its supervisor's ecall, and its three interrupts
constexpr uint64_t kGuestExceptions = 0xB1FF;
constexpr uint64_t kVsSoft = 1u << 2, kVsTimer = 1u << 6, kVsExt = 1u << 10;
constexpr uint64_t kVsInterrupts = kVsSoft | kVsTimer | kVsExt;

constexpr uint32_t kInsnWfi = 0x10500073;
constexpr uint32_t kInsnHfenceGvma = 0x62000073, kInsnHfenceVvma = 0x22000073; // of all addresses
constexpr uint32_t kInsnHlvxHuA0 = 0x64354573; // hlvx.hu a0, (a0)

} // namespace hw::riscv
