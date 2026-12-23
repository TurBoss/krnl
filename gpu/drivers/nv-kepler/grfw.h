// NVIDIA Kepler PGRAPH firmware: FECS/GPCCS context switch microcode and the GR init tables, loaded at run time
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include <stddef.h>
#include <stdint.h>

namespace fb::kep {

struct Chip;

// A firmware file in a buffer of usr::malloc; the loader returns false when the file is missing or out of bounds.
struct FwFile {
    uint8_t* data = nullptr;
    size_t len = 0;
};
struct FwLoader {
    bool (*load)(void* ctx, const char* name, FwFile& out, size_t min_bytes, size_t max_bytes) = nullptr;
    void* ctx = nullptr;
};

// Register or bundle address and value (netlist "av" entries; "aiv" entries carry an index that is not used here).
struct GrInit {
    uint32_t addr, data;
};
// Class method default: method byte offset and value.
struct GrMthd {
    uint16_t cls, mthd;
    uint32_t data;
};

// Host interface of the context switch microcode: NVIDIA's (method interface at 0x409500/0x409504, status in
// 0x409800), or krnl's own once it exists.
enum class CtxswAbi : uint8_t { kNvidia };

struct GrUcode {
    gpu::Vec<uint32_t> code, data;
};

struct GrFw {
    CtxswAbi abi = CtxswAbi::kNvidia;
    GrUcode fecs, gpccs;
    gpu::Vec<GrInit> nonctx; // PGRAPH init outside the context (sw_nonctx)
    gpu::Vec<GrInit> ctx;    // context register defaults (sw_ctx)
    gpu::Vec<GrInit> bundle; // bundles through 0x400200 (sw_bundle_init)
    gpu::Vec<GrMthd> method; // class method defaults through 0x404488 (sw_method_init)
    char file[64]{};         // the file of a failed load
    uint32_t bad = 0;        // the offending entry of a failed check
};

// Netlist entry parsers on little-endian file bytes; why names the first problem.
bool parse_av(const uint8_t* p, size_t n, gpu::Vec<GrInit>& out, const char*& why);
bool parse_aiv(const uint8_t* p, size_t n, gpu::Vec<GrInit>& out, const char*& why);
bool parse_methods(const uint8_t* p, size_t n, const Chip& chip, gpu::Vec<GrMthd>& out, const char*& why);
bool parse_ucode(const uint8_t* p, size_t n, gpu::Vec<uint32_t>& out, size_t max_bytes, const char*& why);

// Register lists must stay in PGRAPH, bundles below 0x20000; first offending entry in bad.
bool check_regs(const gpu::Vec<GrInit>& l, uint32_t& bad);
bool check_bundles(const gpu::Vec<GrInit>& l, uint32_t& bad);

// Loads microcode and tables of the chip; why tells which file is missing or malformed.
bool gr_fw_load(const FwLoader& ld, const Chip& chip, GrFw& fw, const char*& why);

} // namespace fb::kep
