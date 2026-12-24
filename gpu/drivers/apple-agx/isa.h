// Apple AGX (G13) instruction encoder
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "core/vec.h"

// Field layouts are those of Dougall Johnson's applegpu ISA description (github.com/dougallj/applegpu, applegpu.py,
// rendered at dougallj.github.io/applegpu/docs.html), cited per instruction as "applegpu.py:<line>" of revision
// main as of 2026-12-24. Fields no public source explains carry the values Mesa's early asahi compiler emits
// (src/asahi/compiler/agx_pack.c, agx_compile.c) and are marked UNVERIFIED.
namespace fb::apple_agx::isa {

// Register file: 128 32-bit GPRs r0..r127 (halves r0l/r0h numbered 0, 1, ...), r0l is the execution mask
// stack counter; 256 32-bit uniform registers (512 halves). Thread groups are 32 wide.
inline constexpr uint32_t kGprs = 128, kUniforms = 256, kSimdWidth = 32;

enum class Size : uint8_t { k16, k32, k64 };

// Source operand: GPR, uniform register or 8-bit immediate. n is the register number in its size: a half for
// 16-bit, a 32-bit register (pair base for 64-bit) otherwise.
struct Src {
    enum class K : uint8_t { kNone, kReg, kUreg, kImm } k = K::kNone;
    Size size = Size::k32;
    uint16_t n = 0;
    bool cache = false, discard = false; // register cache hints
    bool abs = false, neg = false;       // float sources
    bool sx = false;                     // sign extension of integer multiply and add sources
    uint16_t half() const { return size == Size::k16 ? n : static_cast<uint16_t>(n * 2); }
};
inline Src r32(uint32_t n) { return {Src::K::kReg, Size::k32, static_cast<uint16_t>(n)}; }
inline Src r64(uint32_t n) { return {Src::K::kReg, Size::k64, static_cast<uint16_t>(n)}; }
inline Src r16(uint32_t half) { return {Src::K::kReg, Size::k16, static_cast<uint16_t>(half)}; }
inline Src u32(uint32_t n) { return {Src::K::kUreg, Size::k32, static_cast<uint16_t>(n)}; }
inline Src u64(uint32_t n) { return {Src::K::kUreg, Size::k64, static_cast<uint16_t>(n)}; }
inline Src imm8(uint32_t v) { return {Src::K::kImm, Size::k16, static_cast<uint16_t>(v & 0xffu)}; }
inline Src imm16(int32_t v) { return {Src::K::kImm, Size::k16, static_cast<uint16_t>(v)}; } // memory offsets
inline Src fneg(Src s) { s.neg = !s.neg; return s; }
inline Src fabs(Src s) { s.abs = true, s.neg = false; return s; }

struct Dst {
    Size size = Size::k32;
    uint16_t n = 0;
    bool cache = false;
};
inline Dst d32(uint32_t n) { return {Size::k32, static_cast<uint16_t>(n)}; }
inline Dst d64(uint32_t n) { return {Size::k64, static_cast<uint16_t>(n)}; }
inline Dst d16(uint32_t half) { return {Size::k16, static_cast<uint16_t>(half)}; }

// Float immediate of an 8-bit source: sign, 3-bit exponent, 4-bit fraction (applegpu.py:737). Returns false when
// f has no exact encoding.
bool float_imm8(float f, uint8_t& out);

// Unary float operations (applegpu.py:3392-3533, op field at bit 28)
enum class FUnop : uint8_t {
    kFloor = 0x00, kRsqrtSpecial = 0x01, kDfdx = 0x04, kDfdy = 0x06, kRcp = 0x08, kRsqrt = 0x09, kSinPt1 = 0x0a,
    kLog2 = 0x0c, kExp2 = 0x0d, kSinPt2 = 0x0e, kCeil = 0x10, kTrunc = 0x20, kRint = 0x30,
};

// Integer comparison: bit 2 signed, bits 0-1 eq/lt/gt, bit 3 inverts (applegpu.py:1690)
enum class ICond : uint8_t { kUeq = 0, kUlt = 1, kUgt = 2, kSeq = 4, kSlt = 5, kSgt = 6, kInv = 8 };
// Float comparison (applegpu.py:1725); codes 3, 5, 6, 7 have contradictory or no descriptions and are not used
enum class FCond : uint8_t { kEq = 0, kLt = 1, kGt = 2, kInv = 8 };
constexpr ICond inv(ICond c) { return static_cast<ICond>(static_cast<uint8_t>(c) ^ 8u); }
constexpr FCond inv(FCond c) { return static_cast<FCond>(static_cast<uint8_t>(c) ^ 8u); }

// convert mode (applegpu.py:2668); round 0 toward zero, 1 to nearest
enum class Conv : uint8_t {
    kU8ToF = 0, kS8ToF = 1, kFToU16 = 4, kFToS16 = 5, kU16ToF = 6, kS16ToF = 7, kFToU32 = 8, kFToS32 = 9, kU32ToF = 10,
    kS32ToF = 11,
};
enum class Round : uint8_t { kRtz = 0, kRte = 1 };

// Memory formats of device and tile loads and stores (applegpu.py:4482)
enum class AtomicOp : uint8_t { kAdd = 0, kSub, kXchg, kCmpXchg, kUMin, kIMin, kUMax, kIMax, kAnd, kOr, kXor };

enum class MemFmt : uint8_t {
    kI8 = 0, kI16 = 1, kI32 = 2, kF16 = 3, kU8Norm = 4, kS8Norm = 5, kU16Norm = 6, kS16Norm = 7, kRgb10a2 = 8,
    kSrgba8 = 10, kRg11b10f = 12, kRgb9e5 = 13,
};
// Bytes of one element of a format at the offset unit of device_load (applegpu.py:5040-5052)
uint32_t mem_fmt_item(MemFmt f);

// Texture dimensions of texture_sample / texture_load (applegpu.py:5430)
enum class TexDim : uint8_t {
    k1D = 0, k1DArray = 1, k2D = 2, k2DArray = 3, k2DMs = 4, k3D = 5, kCube = 6, kCubeArray = 7, k2DMsArray = 8,
};
// LOD source modes (applegpu.py:5585): register forms; gradients: 32-bit d/dx, d/dy pairs per coordinate
// (agx_compile.c:2283-2317)
enum class LodMode : uint8_t { kAuto = 0, kGrad = 4, kBiasReg = 5, kLodReg = 6, kGradMin = 12 };

// Special registers of get_sr (applegpu.py:24-50, docs.html "Move From Special Register")
enum class Sr : uint8_t {
    kThreadPosInGridX = 80, kThreadPosInGridY = 81, kThreadPosInGridZ = 82, kBackfacing = 62, kThreadIndexInThreadgroup = 51,
    kActiveThread = 63, // 0 in fragment helper invocations
    kThreadgroupPosX = 0, kThreadPosInThreadgroupX = 48, // + 1, + 2 for y and z (applegpu.py:24-58)
    kCoreIndex = 20,
    kLayerId = 2, // threadgroup z: the layer in background and end-of-tile programs (agx_compile.c:1506-1507)
    // Helper programs: request and its argument (applegpu.py:56-58 opfifo, Mesa agx_opcodes.py:145-147)
    kHelperOp = 144, kHelperArgLo = 146, kHelperArgHi = 147,
};

// Writes instructions as little-endian bytes. Branches are emitted with offset 0 and patched later.
class Emitter {
public:
    explicit Emitter(gpu::Vec<uint8_t>& out) : _out(out) {}

    size_t pos() const { return _out.size(); }

    void mov_imm(Dst d, uint32_t v);
    void get_sr(Dst d, Sr sr);
    void fadd(Dst d, Src a, Src b, bool sat = false);
    void fmul(Dst d, Src a, Src b, bool sat = false);
    void fmadd(Dst d, Src a, Src b, Src c, bool sat = false);
    void funop(FUnop op, Dst d, Src a, bool sat = false);
    // d = a + (b << shift) or a - (b << shift)
    void iadd(Dst d, Src a, Src b, bool sub = false, uint32_t shift = 0, bool sat = false);
    void imadd(Dst d, Src a, Src b, Src c, bool sub = false, uint32_t shift = 0, bool sat = false);
    // Truth table bit k is the result for (a, b) = (k & 1, k >> 1) (applegpu.py:2947)
    void bitop(uint8_t tt, Dst d, Src a, Src b);
    void bfi(Dst d, Src a, Src b, Src c, uint32_t m = 0);
    void bfeil(Dst d, Src a, Src b, Src c, uint32_t m = 0);
    void asr(Dst d, Src a, Src b);
    void convert(Conv mode, Dst d, Src s, Round r);
    void icmpsel(ICond cc, Dst d, Src a, Src b, Src x, Src y);
    void fcmpsel(FCond cc, Dst d, Src a, Src b, Src x, Src y);

    // Execution mask stack, r0l implicit (applegpu.py:3638-3884)
    void if_icmp(ICond cc, Src a, Src b, uint32_t n);
    void else_icmp(ICond cc, Src a, Src b, uint32_t n);
    void while_icmp(ICond cc, Src a, Src b, uint32_t n);
    void if_fcmp(FCond cc, Src a, Src b, uint32_t n);
    void pop_exec(uint32_t n);
    size_t jmp_exec_any();
    size_t jmp_exec_none();
    void patch_branch(size_t at, size_t target);
    void stop();
    void trap();

    void wait(uint32_t slot);
    // Up to four elements at base + ((offset << shift) + i) * mem_fmt_item(fmt) into consecutive registers from r.
    // offset: 32-bit register or imm16
    void device_load(MemFmt fmt, uint32_t mask, Src r, Src base, Src offset, bool offset_unsigned, uint32_t shift,
                     uint32_t slot);
    void device_store(MemFmt fmt, uint32_t mask, Src r, Src base, Src offset, bool offset_unsigned, uint32_t shift,
                      uint32_t slot);

    // 32-bit device atomic at base + index * 4 (applegpu.py:5685-5710, agx_pack.c:795-827): data in s (cmpxchg:
    // s new value, s + 1 comparand), old value into r unless r is none (Src{})
    void atomic(AtomicOp op, Src r, Src base, Src index, bool index_unsigned, Src s, uint32_t slot);
    // Barriers (applegpu.py:5623, 6042-6066): memory_barrier, image_barrier_1..4, threadgroup_barrier
    void memory_barrier(uint32_t a, uint32_t b, uint32_t c);
    void threadgroup_barrier();
    // Threadgroup memory (applegpu.py:5289-5320, 5712-5735; agx_pack.c:769-793, 829-855): mask's 32-bit elements
    // at byte address base (16-bit register, uniform or imm 0) + index (16-bit register or imm16) elements
    void local_load(uint32_t mask, Src r, Src base, Src index);
    void local_store(uint32_t mask, Src r, Src base, Src index);
    // 32-bit atomic as atomic(), old value into r unless r is none
    void local_atomic(AtomicOp op, Src r, Src base, Src index, Src s);

    // Thread-private stack of spilled registers (applegpu.py:5204-5286 fields, agx_pack.c:1119-1173 constants):
    // mask's elements at byte offset off (agx_lower_spill.c:41), after stack_adjust reserved dwords
    void stack_store(MemFmt fmt, uint32_t mask, Src r, uint32_t off);
    void stack_load(MemFmt fmt, uint32_t mask, Dst r, uint32_t off, uint32_t slot);
    void stack_adjust(int32_t dwords);
    // Helper programs: doorbell imm after a jmp_if_skipping_doorbell over it (applegpu.py:5785-5797, the 6-byte
    // sequence of agx_opcodes.py:431); stack block slot 0-3 from or to a 32-bit register (agx_pack.c:1091-1115)
    void doorbell(uint32_t imm);
    void stack_map(uint32_t slot, Src r);
    void stack_unmap(Dst d, uint32_t slot);

    // Coefficient register interpolation into count (1-4) consecutive registers from d; with persp the result is
    // divided by coefficient register w (applegpu.py:4686)
    void iter(Dst d, uint32_t count, uint32_t cf, bool persp, uint32_t w_cf);
    // Three coefficients per component, flat values in the third (applegpu.py:4748, agx_compile.c:212)
    void ldcf(Dst d, uint32_t count, uint32_t cf);
    void st_var(uint32_t reg, uint32_t index, bool final);

    struct Tex {
        bool load = false;  // texture_load (0x71) instead of texture_sample (0x31)
        Dst d;              // first of mask's registers
        uint32_t mask = 0xf;
        Src coords;         // first register; 32-bit, arrays: 16-bit halves with the layer last
        TexDim dim = TexDim::k2D;
        LodMode lod = LodMode::kAuto;
        Src lod_reg;        // 16-bit register for the register forms
        uint32_t texture = 0, sampler = 0;
        bool compare = false;
        Src compare_reg;    // 32-bit reference
        // Texel offsets: 16-bit register of 4-bit fields per coordinate, the half after the reference with compare
        // (applegpu.py SampleCompareOffDesc, agx_nir_lower_texture.c offset packing)
        bool offset = false;
        Src offset_reg;
        uint32_t gather = 0;    // 0 none, 1 r, 3 g, 5 b, 7 a (agx_opcodes.py GATHER)
        bool query_lod = false; // result x clamped, y unclamped LOD (applegpu.py "query_lod")
        bool coherent = false;  // q3 bit 43: texture_load sees earlier image stores (agx_pack.c:879-892)
        uint32_t slot = 0;
    };
    void texture(const Tex& t);

    // Fragment output: count registers from r (32-bit when r32) to byte offset off of the tile buffer; samples: an
    // immediate sample mask (0xff all samples) or a 16-bit register holding one (applegpu.py:4517 "S")
    void st_tile(MemFmt fmt, uint32_t mask, Src r, uint32_t off, Src samples = imm8(0xff));
    void ld_tile(MemFmt fmt, uint32_t mask, Dst d, uint32_t off, Src samples = imm8(0xff));
    // Samples in targets run their depth/stencil tests when in live, else they are killed; 8-bit immediates or
    // 16-bit registers (applegpu.py:6021, agx_nir_lower_sample_mask.c:14-66)
    void sample_mask(Src targets, Src live);
    void sample_mask(uint32_t targets, uint32_t live) { sample_mask(imm8(targets), imm8(live)); }
    // Depth (32-bit register) of all samples (applegpu.py:6030)
    void zs_emit_depth(uint32_t reg);
    void wait_pix(uint32_t i, uint32_t j);
    // End-of-tile store of a target through the PBE descriptor in texture state register pbe (below 64); off_reg:
    // 32-bit register with the tile buffer byte offset; implicit pixel coordinates (applegpu.py:5815, agx_pack.c:989);
    // array dims: the 16-bit layer at half coord_half, after a 16-bit 0 for multisampled ones (agx_compile.c:898-911)
    void block_image_store(MemFmt fmt, uint32_t pbe, uint32_t off_reg, TexDim dim, uint32_t coord_half = 0);
    // Image store of four 32-bit registers from r at 32-bit coordinates (x, y, layer or z per dim) of level lod (an
    // immediate) through the PBE descriptor in texture state register pbe (applegpu.py:5894, agx_pack.c:946-987)
    void image_write(Src r, Src coords, uint32_t lod, uint32_t pbe, TexDim dim);

private:
    gpu::Vec<uint8_t>& _out;
};

} // namespace fb::apple_agx::isa
