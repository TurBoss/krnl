// Intel EU message descriptors for the shared functions shaders use: sampler, data port, LSC, render target, URB, ...
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "gen.h"

namespace fb::xe::eu {

// Function control of one message, without its lengths. err names why the generation cannot express it.
struct Msg {
    uint8_t sfid = kSfidNull;
    uint32_t desc = 0, ex_desc = 0, ex_extra = 0; // ex_extra: Xe2 surface state offset bits (Inst::ex_extra)
    const char* err = nullptr;
};

// Fills a SEND; lengths count registers of the generation. Returns false when the message or a length is not encodable.
bool set_msg(Inst& i, const Msg& m, uint32_t mlen, uint32_t ex_mlen, uint32_t rlen, bool header, const Gen& g = gfx12());

// --- sampler ---

enum class Sample : uint8_t {
    kSample, kBias, kLod, kCompare, kDerivs, kBiasCompare, kLodCompare, kDerivCompare, kLz, kCompareLz,
    kLd, kLdLz, kLd2dmsW, kLd2dms, kLd2dss, kLdMcs,
    kGather4, kGather4C, kGather4Po, kGather4PoC, kQueryLod, kResinfo, kSampleInfo,
};
inline constexpr uint32_t kSamples = 23;

struct SamplerMsg {
    Sample op = Sample::kSample;
    uint8_t bti = 0, sampler = 0;   // sampler: index 0..15, higher ones through the header
    uint8_t simd = 8;               // Xe2: 16 or 32
    bool half_coords = false;       // 16-bit payload (Gfx11 and later)
    bool half_return = false;       // 16-bit response
};
Msg sampler(const SamplerMsg& s, const Gen& g = gfx12());

// Payload parameters in message order, one SIMD-wide value each; kPad ones are sent as zero.
enum class Param : uint8_t {
    kU, kV, kR, kAi, kRef, kBias, kLod, kMinLod, kDudx, kDudy, kDvdx, kDvdy, kDrdx, kDrdy, kSi, kMcsLow, kMcsHigh,
    kOffU, kOffV, kPad,
};
// coords: 1..4 texture coordinates including the array index. Returns false when the message has no such form. Before Gfx7
// all coordinates come first, in fixed places when other parameters follow.
bool sampler_params(Sample op, uint32_t coords, bool array, bool min_lod, gpu::Vec<Param>& out, const Gen& g = gfx12());

// Header dword 2: texel offsets -8..7, gathered component and the response channels to leave out.
constexpr uint32_t sampler_header(int32_t off_u, int32_t off_v, int32_t off_r, uint32_t gather, uint32_t skip_channels) {
    return (static_cast<uint32_t>(off_u) & 0xf) << 8 | (static_cast<uint32_t>(off_v) & 0xf) << 4 |
           (static_cast<uint32_t>(off_r) & 0xf) | skip_channels << 12 | gather << 16;
}

// --- legacy data port (Gfx7.5 to Gfx12.5; on Gfx6 scratch memory is reached through the render cache) ---

// Before Gfx8 kBtiCoherent is the only stateless surface. Haswell now and then looks it up in the binding table: not for scratch
inline constexpr uint8_t kBtiCoherent = 255, kBtiSlm = 254, kBtiStateless = 253, kBtiBindless = 252;

enum class Atomic : uint8_t { // integer operations
    kAnd = 1, kOr, kXor, kMov, kInc, kDec, kAdd, kSub, kRevSub, kIMax, kIMin, kUMax, kUMin, kCmpWr, kPreDec,
};
enum class FloatAtomic : uint8_t { kMax = 1, kMin, kCmpWr, kAdd };

Msg hdc_untyped(bool write, uint8_t bti, uint32_t channels, uint32_t simd, const Gen& g = gfx12());
Msg hdc_untyped_atomic(Atomic op, uint8_t bti, uint32_t simd, bool ret, const Gen& g = gfx12());
Msg hdc_untyped_atomic(FloatAtomic op, uint8_t bti, uint32_t simd, bool ret, const Gen& g = gfx12());
Msg hdc_typed(bool write, uint8_t bti, uint32_t channels, uint32_t group, const Gen& g = gfx12()); // SIMD8 halves
Msg hdc_typed_atomic(Atomic op, uint8_t bti, uint32_t group, bool ret, const Gen& g = gfx12());
Msg hdc_byte_scattered(bool write, uint8_t bti, uint32_t bits, uint32_t simd, const Gen& g = gfx12());
Msg hdc_dword_scattered(bool write, uint8_t bti, uint32_t simd, const Gen& g = gfx12());
Msg hdc_dword_atomic(Atomic op, uint8_t bti, const Gen& g); // Gfx6, SIMD8; always returns the old value
Msg hdc_oword_block(bool write, uint8_t bti, uint32_t owords, bool aligned, const Gen& g = gfx12());
Msg hdc_constant_block(uint8_t bti, uint32_t owords, bool aligned, const Gen& g = gfx12()); // read-only data cache
Msg a64_untyped(bool write, uint32_t channels, uint32_t simd, const Gen& g = gfx12());
Msg a64_byte_scattered(bool write, uint32_t bits, uint32_t simd, const Gen& g = gfx12());
Msg a64_oword_block(bool write, uint32_t owords, bool aligned, const Gen& g = gfx12());
Msg a64_atomic(Atomic op, uint32_t bits, bool ret, const Gen& g = gfx12());      // SIMD8; 16 bits from Gfx12 on
Msg a64_atomic(FloatAtomic op, uint32_t bits, bool ret, const Gen& g = gfx12());
Msg hdc_fence(bool commit, uint8_t bti, const Gen& g = gfx12()); // bti kBtiSlm orders SLM, 0 the data cache
Msg render_fence(bool commit, const Gen& g = gfx12());

// --- load/store cache (Gfx12.5 and later) ---

enum class Lsc : uint8_t {
    kLoad = 0, kLoadCmask = 2, kLoad2d = 3, kStore = 4, kStoreCmask = 6, kStore2d = 7,
    kInc = 8, kDec, kAtomicLoad, kAtomicStore, kAdd, kSub, kMin, kMax, kUMin, kUMax, kCmpXchg,
    kFAdd, kFSub, kFMin, kFMax, kFCmpXchg, kAnd, kOr, kXor,
};
enum class LscAddr : uint8_t { kFlat = 0, kBindless = 1, kSurfaceState = 2, kBti = 3 };
enum class LscSize : uint8_t { kD8 = 0, kD16, kD32, kD64, kD8U32, kD16U32, kD16BF32 };
enum class LscFenceScope : uint8_t { kGroup = 0, kLocal, kTile, kGpu, kAllGpu, kSystemRelease, kSystemAcquire };
enum class LscFlush : uint8_t { kNone = 0, kEvict, kInvalidate, kDiscard, kClean, kL3Only };

struct LscMsg {
    Lsc op = Lsc::kLoad;
    uint8_t sfid = kSfidUgm;        // kSfidUgm, kSfidSlm, kSfidTgm; Xe2 also kSfidUrb
    LscAddr addr = LscAddr::kFlat;
    uint8_t addr_bits = 32;         // 16, 32 or 64; unused by 2D blocks
    LscSize size = LscSize::kD32;
    uint32_t elems = 1;             // vector length, or channel mask for the cmask operations
    bool transpose = false, vnni = false;
    uint8_t cache = 0;              // L1 / L3 override code of the generation, 0 follows the surface state
    uint32_t surface = 0;           // binding table index or surface state index
    int32_t offset = 0, offset_y = 0; // Xe2 address offset; offset_y for 2D blocks
};
Msg lsc(const LscMsg& m, const Gen& g);
// Gfx12.5 scratch: per-lane dwords at byte offsets in the thread's scratch space. The extended descriptor is g0.5[31:10]
// with the SFID and the data length in a0, at byte scratch_a0(ex_mlen) (Mesa brw_lower_fill_spill.cpp build_ex_desc).
Msg scratch_lsc(bool write, const Gen& g);
inline constexpr uint32_t kScratchA0Lens = 3; // reads and writes of one or two GRFs
inline constexpr uint8_t scratch_a0(uint32_t ex_mlen) { return static_cast<uint8_t>(16 + 4 * ex_mlen); }
void use_scratch_a0(Inst& i, uint32_t ex_mlen); // after set_msg()
Msg lsc_fence(uint8_t sfid, LscFenceScope scope, LscFlush flush, bool route_to_lsc, const Gen& g);

// --- render target ---

struct RtMsg {
    uint8_t bti = 0, index = 0;     // surface, and BLEND_STATE entry
    uint8_t simd = 8, group = 0;    // channel group of the thread
    bool dual_source = false, replicated = false, last = false, null_rt = false;
    bool src0_alpha = false, omask = false, depth = false, stencil = false; // optional payload parts
    bool coarse = false, per_sample = false;
    bool header = false;            // before Gfx11 index and src0_alpha travel in g0 and g1 sent along
};
inline constexpr uint32_t kRtSrc0Alpha = 1u << 11; // header dword 0; the index is dword 2, the pixel mask dword 15
Msg rt_write(const RtMsg& m, const Gen& g = gfx12());
Msg rt_read(const RtMsg& m, const Gen& g = gfx12());

// --- fixed functions ---

enum class Urb : uint8_t { kAtomicMov = 4, kAtomicInc = 5, kAtomicAdd = 6, kWrite = 7, kRead = 8, kFence = 9 };
Msg urb(Urb op, uint32_t offset, bool per_slot, bool channel_mask, const Gen& g = gfx12()); // offset in OWORDs

// Gfx6 and 7 URB access of two vertices or primitives with vec4s interleaved in registers: header dword 0 / 1 handles, 3 / 4 offsets
// with per_slot, 5 channel mask in bits 15:8. Offsets in 32 byte units, 16 byte ones for a single OWORD. Gfx6 has writes
// only, of whole units, without per_slot and channel masks.
struct UrbVec4Msg {
    bool read = false, oword = false, per_slot = false;
    bool complete = false; // last write of a vertex shader; reads: the last one of the entries
    bool single = false;   // one entry with two vec4s to a register, per_slot and OWORD as for vertex 0
    uint32_t offset = 0;
};
inline constexpr uint32_t kUrbAllChannels = 0xff00;
Msg urb_vec4(const UrbVec4Msg& m, const Gen& g);
// Gfx7.5: kAtomicMov of header dword 2 or kAtomicInc, which returns the value before, of a dword of the entry in header dword 0.
// Its index is in the descriptor from this bit on.
inline constexpr uint32_t kUrbAtomicIndexShift = 3;
Msg urb_atomic(Urb op, const Gen& g);

// Gfx6 geometry threads: header dword 0 is the handle of one vertex whose vec4s follow each other, two to a register, dword 2
// the kUrbPrim flags. Offset in 32 byte units; next: the vertex is complete, the response is the handle for another one.
inline constexpr uint32_t kUrbPrimEnd = 1, kUrbPrimStart = 2, kUrbPrimTypeShift = 2;
Msg urb_vertex(uint32_t offset, bool next, const Gen& g);
Msg urb_release(const Gen& g); // ends the thread without using the handle; dword 2 bits 31:16: primitives streamed out
// Waits for the threads before and allocates a vertex. Header dword 0: vertices to stream out << 16 | primitives, dword 1:
// primitives; the response is the handle and, from dword 1 on, the stream output indices at the start of the thread.
Msg ff_sync(const Gen& g);
// Element `header dword 5` of a stream output surface from header dwords 0 to 3; commit: a response when it is written
Msg svb_write(uint8_t bti, bool commit, const Gen& g);

enum class Interp : uint8_t { kSharedOffset = 0, kSample = 1, kCentroid = 2, kPerSlotOffset = 3 };
// data: shared offset as two signed 4-bit sixteenths of a pixel (y << 4 | x), or sample index << 4.
Msg pixel_interp(Interp mode, uint32_t data, bool noperspective, bool coarse, uint32_t simd, uint32_t group,
                 const Gen& g = gfx12());

enum class Gateway : uint8_t { kOpen = 0, kClose, kForward, kTimestamp, kBarrier, kUpdateState, kMmio };
Msg gateway(Gateway op, const Gen& g = gfx12());
uint32_t barrier_id_mask(const Gen& g = gfx12()); // bits of g0.2 a barrier message carries in payload dword 2; 0: see docs

// Releases the resources of a compute thread; sent with EOT and g0 as payload.
Msg thread_end(const Gen& g = gfx12());

} // namespace fb::xe::eu
