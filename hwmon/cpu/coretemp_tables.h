// Intel coretemp TjMax tables (generated from Linux coretemp)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: linux (Linux 7.2.10) drivers/hwmon/coretemp.c arch/x86/include/asm/intel-family.h
// Regenerate with hwmon/cpu/tools/gen_tables.cc; do not edit.
//
// Copyright (C) 2007 Rudolf Marek <r.marek@assembler.cz>

#pragma once

#include <stdint.h>

namespace hwmon::coretemp {

// x86_vfm = family << 8 | model for Intel (intel-family.h).
inline constexpr uint32_t kVfmCoreYonah = 0x60e;
inline constexpr uint32_t kVfmCore2Merom = 0x60f;
inline constexpr uint32_t kVfmCore2Penryn = 0x617;
inline constexpr uint32_t kVfmAtomBonnell = 0x61c;

// Intel PCI host bridge device ID at 00:00.0 -> TjMax (mC)
struct TjmaxPci {
    uint16_t device;
    int32_t  tjmax;
};

inline constexpr TjmaxPci kTjmaxPci[] = {
    {0x0708, 110000},
    {0x0c72, 102000},
    {0x0c73, 95000},
    {0x0c75, 95000},
};

// Model string fragment -> TjMax (mC)
struct TjmaxId {
    const char* id;
    int32_t     tjmax;
};

inline constexpr TjmaxId kTjmaxId[] = {
    {"CPU  230", 100000},
    {"CPU  330", 125000},
};

// x86_vfm and stepping (kAnyStepping matches all) -> TjMax (mC), first match wins
inline constexpr uint8_t kAnyStepping = 0xFF;

struct TjmaxModel {
    uint32_t vfm;
    uint8_t  stepping;
    int32_t  tjmax;
};

inline constexpr TjmaxModel kTjmaxModel[] = {
    {0x61c, 10, 100000}, // INTEL_ATOM_BONNELL
    {0x61c, kAnyStepping, 90000}, // INTEL_ATOM_BONNELL
    {0x626, kAnyStepping, 90000}, // INTEL_ATOM_BONNELL_MID
    {0x627, kAnyStepping, 90000}, // INTEL_ATOM_SALTWELL_MID
    {0x635, kAnyStepping, 90000}, // INTEL_ATOM_SALTWELL_TABLET
    {0x636, kAnyStepping, 100000}, // INTEL_ATOM_SALTWELL
    {0x637, 9, 110000}, // INTEL_ATOM_SILVERMONT
    {0x637, kAnyStepping, 90000}, // INTEL_ATOM_SILVERMONT
    {0x64a, kAnyStepping, 90000}, // INTEL_ATOM_SILVERMONT_MID
    {0x65a, kAnyStepping, 90000}, // INTEL_ATOM_SILVERMONT_MID2
    {0x64c, kAnyStepping, 90000}, // INTEL_ATOM_AIRMONT
    {0x65c, kAnyStepping, 105000}, // INTEL_ATOM_GOLDMONT
    {0x67a, kAnyStepping, 105000}, // INTEL_ATOM_GOLDMONT_PLUS
    {0x696, kAnyStepping, 105000}, // INTEL_ATOM_TREMONT
    {0x69c, kAnyStepping, 105000}, // INTEL_ATOM_TREMONT_L
};

} // namespace hwmon::coretemp
