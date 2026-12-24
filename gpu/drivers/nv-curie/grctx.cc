// NVIDIA GeForce FX (NV30, Rankine) to GeForce 7 (NV40, Curie): the PGRAPH context of channel 0. NV4x: a context
// program that moves PGRAPH state between the registers and the image, the image with its initial values; NV3x: the
// image with its initial values, moved by the hardware.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register ranges, initial values, the instruction encoding and the program steps are data from nouveau
// (nvkm/engine/gr/ctxnv40.c, ctxnv40.h, nv30.c, nv34.c, nv35.c), cited by line at each table; the emitter is ours.

#include "drivers/nv-curie/curie_internal.h"

namespace fb::curie {

namespace {

// ---- NV4x: the chipsets as bits of a mask ----

enum : uint16_t {
    k40 = 1u << 0, k41 = 1u << 1, k42 = 1u << 2, k43 = 1u << 3, k44 = 1u << 4, k45 = 1u << 5, k46 = 1u << 6, k47 = 1u << 7,
    k49 = 1u << 8, k4a = 1u << 9, k4b = 1u << 10, k4c = 1u << 11, k4e = 1u << 12, k63 = 1u << 13, k67 = 1u << 14, k68 = 1u << 15,
    kAll = 0xffff,
    kNot40 = kAll & ~k40,
    kG70 = k47 | k49 | k4b,                                   // G70, G71, G73
    kNv44 = k44 | k46 | k4a | k4c | k4e | k63 | k67 | k68,    // nv44_gr_class()
    kNot40G70 = kNot40 & ~kG70,
};

constexpr uint8_t kChipsets[16] = {0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x49, 0x4a, 0x4b, 0x4c, 0x4e, 0x63, 0x67, 0x68};

uint16_t chip_bit(uint32_t c) {
    for (uint32_t i = 0; i < 16; ++i)
        if (kChipsets[i] == c) return static_cast<uint16_t>(1u << i);
    return 0;
}

// ---- register rows ----

// kRange: registers reg + k * stride .. + count - 1 take the next count image words, for each of n; kDef: initial
// value of reg + k * stride for each of n, a word of the last range
enum RowOp : uint8_t { kRange, kDef };
struct Row {
    RowOp op;
    uint16_t chips;
    uint32_t reg, a; // a: count of a range, value of an initial value
    uint8_t n = 1, stride = 4;
};
constexpr Row R(uint16_t chips, uint32_t reg, uint32_t count, uint8_t n = 1, uint8_t stride = 4) { return {kRange, chips, reg, count, n, stride}; }
constexpr Row D(uint16_t chips, uint32_t reg, uint32_t value, uint8_t n = 1, uint8_t stride = 4) { return {kDef, chips, reg, value, n, stride}; }

// General PGRAPH state (ctxnv40.c:159-262)
constexpr Row kGeneral[] = {
    R(kAll, 0x4000a4, 1), D(kAll, 0x4000a4, 0x00000008),
    R(kAll, 0x400144, 58), D(kAll, 0x400144, 0x00000001),
    R(kAll, 0x400314, 1), D(kAll, 0x400314, 0x00000000),
    R(kAll, 0x400400, 10), R(kAll, 0x400480, 10),
    R(kAll, 0x400500, 19), D(kAll, 0x400514, 0x00040000), D(kAll, 0x400524, 0x55555555, 4),
    R(kAll, 0x400560, 6), D(kAll, 0x400568, 0x0000ffff, 2),
    R(kAll, 0x40057c, 5),
    R(kAll, 0x400710, 3), D(kAll, 0x400710, 0x20010001), D(kAll, 0x400714, 0x0f73ef00),
    R(kAll, 0x400724, 1), D(kAll, 0x400724, 0x02008821),
    R(kAll, 0x400770, 3),
    R(k40, 0x400814, 4), R(k40, 0x400828, 5),
    R(k40, 0x400840, 5), D(k40, 0x400850, 0x00000040),
    R(k40, 0x400858, 4), D(k40, 0x400858, 0x00000040, 2), D(k40, 0x400864, 0x80000000),
    R(k40, 0x40086c, 9), D(k40, 0x40086c, 0x80000000, 4), D(k40, 0x400888, 0x00000040), D(k40, 0x40088c, 0x80000000),
    R(k40, 0x4009c0, 8), D(k40, 0x4009cc, 0x80000000), D(k40, 0x4009dc, 0x80000000),
    R(kNot40, 0x400840, 20), D(kNv44, 0x400860, 0x00000001, 8), D(kNot40, 0x400880, 0x00000040, 3),
    R(kNot40, 0x400894, 11), D(kNot40, 0x400894, 0x00000040), D(kNot40 & ~kNv44, 0x4008a0, 0x80000000, 8),
    R(kNot40, 0x4008e0, 2), R(kNot40, 0x4008f8, 2), R(k4c | k63 | k67 | k68, 0x4009f8, 1),
    R(kAll, 0x400a00, 73), D(kAll, 0x400b0c, 0x0b0b0b0c),
    R(kAll, 0x401000, 4),
    R(kAll, 0x405004, 1),
    R(kG70, 0x403448, 1), D(kG70, 0x403448, 0x00001010),
    R(kAll & ~kG70, 0x403440, 1), D(k40, 0x403440, 0x00000010), D(k44 | k46 | k4a, 0x403440, 0x00003010),
    D(kAll & ~(kG70 | k40 | k44 | k46 | k4a), 0x403440, 0x00001010),
};

// 3D state, block 1 (ctxnv40.c:265-367)
constexpr Row kState3d[] = {
    R(k40, 0x401880, 51), D(k40, 0x401940, 0x00000100),
    R(k46 | kG70, 0x401880, 32), D(k46 | kG70, 0x401880, 0x00000111, 16), R(k46, 0x401900, 16), R(k46 | kG70, 0x401940, 3),
    R(kAll, 0x40194c, 18), D(kAll, 0x401954, 0x00000111), D(kAll, 0x401958, 0x00080060), D(kAll, 0x401974, 0x00000080),
    D(kAll, 0x401978, 0xffff0000), D(kAll, 0x40197c, 0x00000001), D(kAll, 0x401990, 0x46400000),
    R(k40, 0x4019a0, 2), R(k40, 0x4019ac, 5), R(kNot40, 0x4019a0, 1), R(kNot40, 0x4019b4, 3),
    D(kAll, 0x4019bc, 0xffff0000),
    R(k46 | kG70, 0x4019c0, 18), D(k46 | kG70, 0x4019c0, 0x88888888, 16),
    R(kAll, 0x401a08, 8), D(kAll, 0x401a10, 0x0fff0000, 2), D(kAll, 0x401a1c, 0x00011100),
    R(kAll, 0x401a2c, 4),
    R(kAll, 0x401a44, 26), D(kAll, 0x401a44, 0x07ff0000, 16), D(kAll, 0x401a8c, 0x4b7fffff),
    R(k40, 0x401ab8, 3), R(kNot40, 0x401ab8, 1), R(kNot40, 0x401ac0, 1),
    R(kAll, 0x401ad0, 8), D(kAll, 0x401ad0, 0x30201000), D(kAll, 0x401ad4, 0x70605040), D(kAll, 0x401ad8, 0xb8a89888),
    D(kAll, 0x401adc, 0xf8e8d8c8),
    R(k40, 0x401b10, 2), R(kNot40, 0x401b10, 1), D(kAll, 0x401b10, 0x40100000),
    R(k40, 0x401b18, 6), R(kNot40, 0x401b18, 5), D(k40, 0x401b28, 0x00000004),
    R(kAll, 0x401b30, 25), D(kAll, 0x401b34, 0x0000ffff), D(kAll, 0x401b68, 0x435185d6), D(kAll, 0x401b6c, 0x2155b699),
    D(kAll, 0x401b70, 0xfedcba98), D(kAll, 0x401b74, 0x00000098), D(kAll, 0x401b84, 0xffffffff), D(kAll, 0x401b88, 0x00ff7000),
    D(kAll, 0x401b8c, 0x0000ffff),
    R(kAll & ~(k44 | k4a | k4e), 0x401b94, 1),
    R(kAll, 0x401b98, 8), D(kAll, 0x401b9c, 0x00ff0000),
    R(kAll, 0x401bc0, 9), D(kAll, 0x401be0, 0x00ffff00),
    R(kAll, 0x401c00, 192), // fragment texture units, then vertex texture units
    D(kAll, 0x401c40, 0x00018488, 16), D(kAll, 0x401c80, 0x00028202, 16), D(kAll, 0x401d00, 0x0000aae4, 16),
    D(kAll, 0x401d40, 0x01012000, 16), D(kAll, 0x401d80, 0x00080008, 16), D(kAll, 0x401e00, 0x00100008, 16),
    D(kAll, 0x401e90, 0x0001bc80, 4), D(kAll, 0x401ea0, 0x00000202, 4), D(kAll, 0x401ec0, 0x00000008, 4),
    D(kAll, 0x401ee0, 0x00080008, 4),
    R(kAll, 0x400f5c, 3), D(kAll, 0x400f5c, 0x00000002),
    R(kAll, 0x400f84, 1),
};

// Vertex units per chipset (ctxnv40.c:120-142)
constexpr uint16_t kVs8 = kG70, kVs6 = k40, kVs5 = k41 | k42, kVs3 = k43 | k44 | k46 | k4a, kVs1 = k45 | k4c | k4e | k63 | k67 | k68;

// 3D state, block 2 (ctxnv40.c:370-531)
constexpr Row kState3d2[] = {
    R(kAll, 0x402000, 1),
    R(k40, 0x402404, 1), R(kNot40, 0x402404, 2),
    D(k40, 0x402404, 0x00000001), D(k4c | k4e | k67, 0x402404, 0x00000020), D(k46 | k49 | k4b, 0x402404, 0x00000421),
    D(kNot40 & ~(k4c | k4e | k67 | k46 | k49 | k4b), 0x402404, 0x00000021), D(kNot40, 0x402408, 0x030c30c3),
    R(k44 | k46 | k4a | k4c | k4e | k67, 0x402440, 1), D(k44 | k46 | k4a | k4c | k4e | k67, 0x402440, 0x00011001),
    R(k40, 0x402480, 8), R(kNot40, 0x402480, 9), D(kAll, 0x402488, 0x3e020200), D(kAll, 0x40248c, 0x00ffffff),
    D(k40, 0x402490, 0x60103f00), D(k47, 0x402490, 0x40103f00), D(k41 | k42 | k49 | k4b, 0x402490, 0x20103f00),
    D(kAll & ~(k40 | k47 | k41 | k42 | k49 | k4b), 0x402490, 0x0c103f00),
    D(k40 | k41 | k42 | k43, 0x40249c, 0x00020000), D(kAll & ~(k40 | k41 | k42 | k43), 0x40249c, 0x00040000),
    R(kAll, 0x402500, 31), D(kAll, 0x402530, 0x00008100),
    R(k40, 0x40257c, 6),
    R(kAll, 0x402594, 16),
    R(kAll, 0x402800, 17), D(kAll, 0x402800, 0x00000001),
    R(kG70, 0x402864, 1), D(kG70, 0x402864, 0x00001001), R(kG70, 0x402870, 3), D(kG70, 0x402878, 0x00000003),
    R(k49 | k4b, 0x402900, 1, 8, 0x40),
    R(k40, 0x402844, 1), D(k40, 0x402844, 0x00000001), R(k40, 0x402850, 1),
    R(kNot40G70, 0x402844, 1), D(kNot40G70, 0x402844, 0x00001001), R(kNot40G70, 0x402850, 2), D(kNot40G70, 0x402854, 0x00000003),
    R(kAll, 0x402c00, 4), D(k40, 0x402c00, 0x80800001), D(kNot40, 0x402c00, 0x00888001),
    R(kG70, 0x402c20, 40), D(kG70, 0x402c40, 0xffffffff, 32), R(kG70, 0x4030b8, 13), D(kG70, 0x4030dc, 0x00000005),
    D(kG70, 0x4030e8, 0x0000ffff),
    R(kAll & ~kG70, 0x402c10, 4), R(k40, 0x402c20, 36), R(k41 | k42, 0x402c20, 24), R(k43 | k44 | k45 | k46 | k4a, 0x402c20, 16),
    R(k4c | k4e | k63 | k67 | k68, 0x402c20, 8),
    R(k40, 0x402cb0, 12), R(kNot40G70, 0x402cb0, 13), D(kAll & ~kG70, 0x402cd4, 0x00000005), D(kNot40G70, 0x402ce0, 0x0000ffff),
    R(k40, 0x403400, 4), R(kNot40, 0x403400, 3), R(k40, 0x403410, 4), R(kNot40, 0x403410, 3),
    R(kVs8, 0x403420, 8), R(kVs6, 0x403420, 6), R(kVs5, 0x403420, 5), R(kVs3, 0x403420, 3), R(kVs1, 0x403420, 1),
    D(kVs8, 0x403420, 0x00005555, 8), D(kVs6, 0x403420, 0x00005555, 6), D(kVs5, 0x403420, 0x00005555, 5),
    D(kVs3, 0x403420, 0x00005555, 3), D(kVs1, 0x403420, 0x00005555, 1),
    R(kNot40, 0x403600, 1), D(kNot40, 0x403600, 0x00000001),
    R(kAll, 0x403800, 1),
    R(kAll, 0x403c18, 1), D(kAll, 0x403c18, 0x00000001),
    R(k46 | kG70, 0x405018, 1), D(k46 | kG70, 0x405018, 0x08e00001), R(k46 | kG70, 0x405c24, 1), D(k46 | kG70, 0x405c24, 0x000e3000),
    R(kAll & ~k4e, 0x405800, 11),
    R(kAll, 0x407000, 1),
};

// Per vertex unit state, moved by the hardware as one block (ctxnv40.c:549-593): byte offsets of its two tables of
// initial values in each unit's state, the unit's state, the entries of the second table
struct VertexUnits {
    uint16_t chips;
    uint16_t b0, b1, len, nr_b1;
};
constexpr VertexUnits kVertexUnits[] = {
    {k40, 0x2200, 0x55a0, 0x6aa0, 128},
    {k41 | k42, 0x2200, 0x4400, 0x4f00, 64},
    {kNv44, 0x1d40, 0x3f40, 0x4980, 64},
    {kAll & ~(k40 | k41 | k42 | kNv44), 0x1d40, 0x3f40, 0x4a40, 64},
};
constexpr uint32_t kVsNrB0 = 363, kVsHead = 0x300, kVsHeadOnes = 0x280; // 16 words of 1.0 every second word at 0x280

// ---- the program ----

// Instructions (ctxnv40.c:91-111)
constexpr uint32_t kCpCtx = 0x00100000, kCpCtxCountShift = 14, kCpCtxCountMax = 0x3f;
constexpr uint32_t kCpLoadSr = 0x00200000, kCpBra = 0x00400000, kCpWait = 0x00500000, kCpSet = 0x00700000;
constexpr uint32_t kCpBraIpShift = 8, kCpBraIfClear = 0x80, kCpWaitSet = 0x80, kCpSet1 = 0x80;
constexpr uint32_t kCpNextToSwap = 0x00600007, kCpNextToCurrent = 0x00600009, kCpSetContextPointer = 0x0060000a;
constexpr uint32_t kCpEnd = 0x0060000e, kCpMagicUnk01 = 0x00800001, kCpMagicNv44Tcl = 0x00800029, kCpMagicNv40Tcl = 0x00800041;

// Flags: register * 32 + bit (ctxnv40.c:57-89)
constexpr uint8_t kFSwapDir = 0, kFUserSave = 5, kFUserLoad = 6, kFStatus = 96, kFAutoSave = 100, kFAutoLoad = 101, kFUnk54 = 102,
                  kFAlways = 104, kFUnk57 = 105;

enum Label : uint8_t { kLCheckLoad, kLSetupAutoLoad, kLSetupLoad, kLSetupSave, kLSwapState, kLOpaqueSave, kLPrepareExit, kLExit, kLabels };

// Steps: branch if flag == state, label, wait for flag == state, set flag, an instruction, load the scratch register,
// the image pointer, a register table, the opaque block's parts, the vertex units
enum StepOp : uint8_t { kBra, kName, kWait, kSetF, kOut, kLsr, kAt, kAtPos, kRows, kOpaqueLsr, kOpaqueSkip, kUnits };
struct Step {
    StepOp op;
    uint8_t flag = 0, state = 0, label = 0;
    uint32_t v = 0;
};
constexpr Step Bra(uint8_t f, bool s, Label l) { return {kBra, f, s, l, 0}; }
constexpr Step Name(Label l) { return {kName, 0, 0, l, 0}; }
constexpr Step Wait(uint8_t f, bool s) { return {kWait, f, s, 0, 0}; }
constexpr Step SetF(uint8_t f, bool s) { return {kSetF, f, s, 0, 0}; }
constexpr Step Op(StepOp op, uint32_t v = 0) { return {op, 0, 0, 0, v}; }

enum Table : uint32_t { kTGeneral, kTState3d, kTState3d2 };

// ctxnv40.c:596-646 and the opaque block of ctxnv40.c:534-546 (0x84 words on the NV44 kind, else 0x684)
constexpr Step kProgram[] = {
    Bra(kFAutoSave, 1, kLSetupSave), Bra(kFUserSave, 1, kLSetupSave),
    Name(kLCheckLoad), Bra(kFAutoLoad, 1, kLSetupAutoLoad), Bra(kFUserLoad, 1, kLSetupLoad), Bra(kFAlways, 1, kLExit),
    Name(kLSetupAutoLoad), Wait(kFStatus, 0), Op(kOut, kCpNextToSwap),
    Name(kLSetupLoad), Wait(kFStatus, 0), SetF(kFSwapDir, 0),
    Op(kOut, 0x00910880), Op(kOut, 0x00901ffe), Op(kOut, 0x01940000), Op(kLsr, 0x20), Op(kOut, 0x0060000b),
    Wait(kFUnk57, 0), Op(kOut, 0x0060000c), Bra(kFAlways, 1, kLSwapState),
    Name(kLSetupSave), SetF(kFSwapDir, 1),
    Name(kLSwapState), Op(kAt, 0x20 / 4), Op(kRows, kTGeneral), Wait(kFStatus, 0),
    Bra(kFUnk54, 0, kLPrepareExit), Op(kRows, kTState3d), Wait(kFStatus, 0), Op(kRows, kTState3d2),
    Op(kOut, 0x300000), Op(kOpaqueLsr, 4), Bra(kFSwapDir, 1, kLOpaqueSave), Op(kOpaqueLsr, 0), Name(kLOpaqueSave),
    Op(kOut, kCpMagicUnk01), Op(kOpaqueSkip),
    Op(kAtPos), Op(kUnits),
    Name(kLPrepareExit), Bra(kFSwapDir, 1, kLCheckLoad), Bra(kFUserSave, 1, kLExit), Op(kOut, kCpNextToCurrent),
    Name(kLExit), SetF(kFUserSave, 0), SetF(kFUserLoad, 0), Op(kOut, kCpEnd),
};

// Emits the program and the initial values for one chipset
struct Emitter {
    uint16_t chip;
    gpu::Vec<uint32_t>& prog;
    gpu::Vec<GrDef>& defs;
    uint32_t next = 0;       // next image word
    uint32_t first = 0;      // image word of the last range's first register
    uint32_t first_reg = 0;  // its register
    uint32_t at[kLabels];    // instruction index of each label, ~0u until placed
    gpu::Vec<uint32_t> open; // branches to labels not placed yet: instruction << 8 | label
    bool ok = true;

    Emitter(uint16_t c, gpu::Vec<uint32_t>& p, gpu::Vec<GrDef>& d) : chip(c), prog(p), defs(d) {
        for (auto& l : at) l = ~0u;
    }
    bool nv44() const { return chip & kNv44; }
    void put(uint32_t w) { ok &= prog.push(w); }
    void value(uint32_t word, uint32_t v) { ok &= defs.push(GrDef{word, v}); }
    void range(uint32_t reg, uint32_t count) {
        first = next, first_reg = reg, next += count;
        if (count > kCpCtxCountMax) put(kCpLoadSr | count), count = 0;
        put(kCpCtx | count << kCpCtxCountShift | (reg - 0x400000) >> 2);
    }
    void rows(const Row* r, size_t n) {
        for (const Row* e = r + n; r < e; ++r) {
            if (!(r->chips & chip)) continue;
            for (uint32_t k = 0; k < r->n; ++k) {
                const uint32_t reg = r->reg + k * r->stride;
                if (r->op == kRange) range(reg, r->a);
                else value(first + (reg - first_reg) / 4, r->a);
            }
        }
    }
    void pointer(uint32_t word) {
        next = word;
        put(kCpLoadSr | word), put(kCpSetContextPointer);
    }
    void units() {
        const uint32_t nr = chip & kVs8 ? 8 : chip & kVs6 ? 6 : chip & kVs5 ? 5 : chip & kVs3 ? 3 : 1;
        const VertexUnits* u = kVertexUnits;
        while (!(u->chips & chip)) ++u;
        const uint32_t len = u->len / 4u;
        put(kCpLoadSr | (len * nr + kVsHead / 4)), put(nv44() ? kCpMagicNv44Tcl : kCpMagicNv40Tcl);
        uint32_t w = next + kVsHeadOnes / 4;
        next += kVsHead / 4 + nr * len;
        for (uint32_t i = 0; i < 16; ++i, w += 2) value(w, 0x3f800000);
        for (uint32_t vs = 0; vs < nr; ++vs, w += len) {
            for (uint32_t i = 0; i < kVsNrB0; ++i) value(w + u->b0 / 4 + 6 * i, 0x00000001);
            for (uint32_t i = 0; i < u->nr_b1; ++i) value(w + u->b1 / 4 + 4 * i, 0x3f800000);
        }
    }
    void step(const Step& s) {
        const uint32_t opaque = nv44() ? 0x84 : 0x684;
        switch (s.op) {
        case kBra: {
            const uint32_t to = at[s.label];
            if (to == ~0u) ok &= open.push(static_cast<uint32_t>(prog.size()) << 8 | s.label);
            put(kCpBra | (to == ~0u ? 0 : to << kCpBraIpShift) | s.flag | (s.state ? 0 : kCpBraIfClear));
            break;
        }
        case kName:
            at[s.label] = static_cast<uint32_t>(prog.size());
            for (const uint32_t o : open)
                if ((o & 0xff) == s.label) prog[o >> 8] |= at[s.label] << kCpBraIpShift;
            break;
        case kWait: put(kCpWait | s.flag | (s.state ? kCpWaitSet : 0)); break;
        case kSetF: put(kCpSet | s.flag | (s.state ? kCpSet1 : 0)); break;
        case kOut: put(s.v); break;
        case kLsr: put(kCpLoadSr | s.v); break;
        case kAt: pointer(s.v); break;
        case kAtPos: pointer(next); break;
        case kRows:
            if (s.v == kTGeneral) rows(kGeneral, sizeof(kGeneral) / sizeof(kGeneral[0]));
            else if (s.v == kTState3d) rows(kState3d, sizeof(kState3d) / sizeof(kState3d[0]));
            else rows(kState3d2, sizeof(kState3d2) / sizeof(kState3d2[0]));
            break;
        case kOpaqueLsr: put(kCpLoadSr | (opaque - s.v)); break;
        case kOpaqueSkip: next += opaque; break;
        case kUnits: units(); break;
        }
    }
};

// NV3x images: runs of one value, from byte at to end inclusive in steps
struct Run {
    uint16_t at, end, step;
    uint32_t v;
};

// nv30.c:43-102 (NV30, NV31)
constexpr Run kNv30Image[] = {
    {0x0410, 0x0410, 4, 0x00000101}, {0x0424, 0x0424, 4, 0x00000111}, {0x0428, 0x0428, 4, 0x00000060},
    {0x0444, 0x0444, 4, 0x00000080}, {0x0448, 0x0448, 4, 0xffff0000}, {0x044c, 0x044c, 4, 0x00000001},
    {0x0460, 0x0460, 4, 0x44400000}, {0x048c, 0x048c, 4, 0xffff0000}, {0x04e0, 0x04e4, 4, 0x0fff0000},
    {0x04ec, 0x04ec, 4, 0x00011100}, {0x0508, 0x0544, 4, 0x07ff0000}, {0x0550, 0x0550, 4, 0x4b7fffff},
    {0x058c, 0x058c, 4, 0x00000080}, {0x0590, 0x0590, 4, 0x30201000}, {0x0594, 0x0594, 4, 0x70605040},
    {0x0598, 0x0598, 4, 0xb8a89888}, {0x059c, 0x059c, 4, 0xf8e8d8c8}, {0x05b0, 0x05b0, 4, 0xb0000000},
    {0x0600, 0x063c, 4, 0x00010588}, {0x0640, 0x067c, 4, 0x00030303}, {0x06c0, 0x06fc, 4, 0x0008aae4},
    {0x0700, 0x073c, 4, 0x01012000}, {0x0740, 0x077c, 4, 0x00080008}, {0x085c, 0x085c, 4, 0x00040000},
    {0x0860, 0x0860, 4, 0x00010000}, {0x0864, 0x0870, 4, 0x00040004}, {0x1f18, 0x3088, 16, 0x10700ff9},
    {0x1f1c, 0x308c, 16, 0x0436086c}, {0x1f20, 0x3090, 16, 0x000c001b}, {0x30b8, 0x30c4, 4, 0x0000ffff},
    {0x344c, 0x344c, 4, 0x3f800000}, {0x3808, 0x3808, 4, 0x3f800000}, {0x381c, 0x381c, 4, 0x3f800000},
    {0x3848, 0x3848, 4, 0x40000000}, {0x384c, 0x384c, 4, 0x3f800000}, {0x3850, 0x3850, 4, 0x3f000000},
    {0x3858, 0x3858, 4, 0x40000000}, {0x385c, 0x385c, 4, 0x3f800000}, {0x3864, 0x3864, 4, 0xbf800000},
    {0x386c, 0x386c, 4, 0xbf800000},
};

// nv34.c:42-98 (NV34)
constexpr Run kNv34Image[] = {
    {0x040c, 0x040c, 4, 0x01000101}, {0x0420, 0x0420, 4, 0x00000111}, {0x0424, 0x0424, 4, 0x00000060},
    {0x0440, 0x0440, 4, 0x00000080}, {0x0444, 0x0444, 4, 0xffff0000}, {0x0448, 0x0448, 4, 0x00000001},
    {0x045c, 0x045c, 4, 0x44400000}, {0x0480, 0x0480, 4, 0xffff0000}, {0x04d4, 0x04d8, 4, 0x0fff0000},
    {0x04e0, 0x04e0, 4, 0x00011100}, {0x04fc, 0x0538, 4, 0x07ff0000}, {0x0544, 0x0544, 4, 0x4b7fffff},
    {0x057c, 0x057c, 4, 0x00000080}, {0x0580, 0x0580, 4, 0x30201000}, {0x0584, 0x0584, 4, 0x70605040},
    {0x0588, 0x0588, 4, 0xb8a89888}, {0x058c, 0x058c, 4, 0xf8e8d8c8}, {0x05a0, 0x05a0, 4, 0xb0000000},
    {0x05f0, 0x062c, 4, 0x00010588}, {0x0630, 0x066c, 4, 0x00030303}, {0x06b0, 0x06ec, 4, 0x0008aae4},
    {0x06f0, 0x072c, 4, 0x01012000}, {0x0730, 0x076c, 4, 0x00080008}, {0x0850, 0x0850, 4, 0x00040000},
    {0x0854, 0x0854, 4, 0x00010000}, {0x0858, 0x0864, 4, 0x00040004}, {0x15ac, 0x271c, 16, 0x10700ff9},
    {0x15b0, 0x2720, 16, 0x0436086c}, {0x15b4, 0x2724, 16, 0x000c001b}, {0x274c, 0x2758, 4, 0x0000ffff},
    {0x2ae0, 0x2ae0, 4, 0x3f800000}, {0x2e9c, 0x2e9c, 4, 0x3f800000}, {0x2eb0, 0x2eb0, 4, 0x3f800000},
    {0x2edc, 0x2edc, 4, 0x40000000}, {0x2ee0, 0x2ee0, 4, 0x3f800000}, {0x2ee4, 0x2ee4, 4, 0x3f000000},
    {0x2eec, 0x2eec, 4, 0x40000000}, {0x2ef0, 0x2ef0, 4, 0x3f800000}, {0x2ef8, 0x2ef8, 4, 0xbf800000},
    {0x2f00, 0x2f00, 4, 0xbf800000},
};

// nv35.c:42-98 (NV35, NV36)
constexpr Run kNv35Image[] = {
    {0x040c, 0x040c, 4, 0x00000101}, {0x0420, 0x0420, 4, 0x00000111}, {0x0424, 0x0424, 4, 0x00000060},
    {0x0440, 0x0440, 4, 0x00000080}, {0x0444, 0x0444, 4, 0xffff0000}, {0x0448, 0x0448, 4, 0x00000001},
    {0x045c, 0x045c, 4, 0x44400000}, {0x0488, 0x0488, 4, 0xffff0000}, {0x04dc, 0x04e0, 4, 0x0fff0000},
    {0x04e8, 0x04e8, 4, 0x00011100}, {0x0504, 0x0540, 4, 0x07ff0000}, {0x054c, 0x054c, 4, 0x4b7fffff},
    {0x0588, 0x0588, 4, 0x00000080}, {0x058c, 0x058c, 4, 0x30201000}, {0x0590, 0x0590, 4, 0x70605040},
    {0x0594, 0x0594, 4, 0xb8a89888}, {0x0598, 0x0598, 4, 0xf8e8d8c8}, {0x05ac, 0x05ac, 4, 0xb0000000},
    {0x0604, 0x0640, 4, 0x00010588}, {0x0644, 0x0680, 4, 0x00030303}, {0x06c4, 0x0700, 4, 0x0008aae4},
    {0x0704, 0x0740, 4, 0x01012000}, {0x0744, 0x0780, 4, 0x00080008}, {0x0860, 0x0860, 4, 0x00040000},
    {0x0864, 0x0864, 4, 0x00010000}, {0x0868, 0x0874, 4, 0x00040004}, {0x1f1c, 0x308c, 16, 0x10700ff9},
    {0x1f20, 0x3090, 16, 0x0436086c}, {0x1f24, 0x3094, 16, 0x000c001b}, {0x30bc, 0x30c8, 4, 0x0000ffff},
    {0x3450, 0x3450, 4, 0x3f800000}, {0x380c, 0x380c, 4, 0x3f800000}, {0x3820, 0x3820, 4, 0x3f800000},
    {0x384c, 0x384c, 4, 0x40000000}, {0x3850, 0x3850, 4, 0x3f800000}, {0x3854, 0x3854, 4, 0x3f000000},
    {0x385c, 0x385c, 4, 0x40000000}, {0x3860, 0x3860, 4, 0x3f800000}, {0x3868, 0x3868, 4, 0xbf800000},
    {0x3870, 0x3870, 4, 0xbf800000},
};

template <size_t N> bool runs(const Run (&t)[N], gpu::Vec<GrDef>& defs) {
    bool ok = true;
    for (const Run& r : t)
        for (uint32_t b = r.at; b <= r.end; b += r.step) ok &= defs.push(GrDef{b / 4u, r.v});
    return ok;
}

} // namespace

bool nv40_grctx(uint32_t chipset, gpu::Vec<uint32_t>& prog, gpu::Vec<GrDef>& defs, uint32_t& words) {
    prog.clear(), defs.clear();
    const uint16_t chip = chip_bit(chipset);
    if (!chip) return false;
    Emitter e(chip, prog, defs);
    for (const Step& s : kProgram) e.step(s);
    words = e.next;
    return e.ok && prog.size() <= kCtxProgMax;
}

bool nv30_grctx(uint32_t chipset, gpu::Vec<GrDef>& defs, uint32_t& words) {
    defs.clear();
    // word 0x28 / 4: valid, channel 0 (nv30.c:43); sizes nv30.c:37, nv34.c:36, nv35.c:36
    if (!defs.push(GrDef{0x28 / 4, 0x00000001})) return false;
    if (chipset == 0x34) return words = 0x46dc / 4, runs(kNv34Image, defs);
    if (chipset == 0x35 || chipset == 0x36) return words = 0x577c / 4, runs(kNv35Image, defs);
    return words = 0x5f48 / 4, runs(kNv30Image, defs);
}

} // namespace fb::curie
