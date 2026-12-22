// 3Dlabs GLINT family: control registers, the tag interface of the graphics core, partial products and the
// command DMA ring with Sync fences, shared by 3dlabs-permedia (Permedia 2, 2v, 3) and 3dlabs-glint (Gamma + MX)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ring_client.h"
#include "core/vec.h"
#include "drivers/3dlabs-common/mmio.h"

namespace fb::glint {

// Control registers, byte offsets in the register aperture (Permedia 2 PRM p.24, Gamma PRM table 5.1)
constexpr uint32_t kResetStatus = 0x0000, kIntEnable = 0x0008, kIntFlags = 0x0010, kInFifoSpace = 0x0018, kOutFifoWords = 0x0020,
                   kDmaAddress = 0x0028, kDmaCount = 0x0030, kErrorFlags = 0x0038, kVClkCtl = 0x0040, kAperture0 = 0x0050,
                   kAperture1 = 0x0058, kDmaControl = 0x0060, kFifoDiscon = 0x0068, kChipConfig = 0x0070, kOutputFifo = 0x2000,
                   kTagBase = 0x8000;
constexpr uint32_t kBeingReset = 1u << 31;
constexpr uint32_t kMaxDmaWords = 0xffff; // DMACount is 16 bits (PRM p.30)
constexpr uint32_t tag_reg(uint32_t tag) { return kTagBase + tag * 8u; }

// Command words of the DMA stream: tag, mode (0 hold, 1 increment, 2 indexed), data count - 1 or index mask
constexpr uint32_t hold(uint32_t tag, uint32_t n) { return tag | (n - 1u) << 16; }
constexpr uint32_t increment(uint32_t tag, uint32_t n) { return tag | 1u << 14 | (n - 1u) << 16; }
constexpr uint32_t indexed(uint32_t group, uint32_t mask) { return group | 2u << 14 | mask << 16; }
constexpr uint32_t cmd_tag(uint32_t c) { return c & 0x7ffu; }
constexpr uint32_t cmd_mode(uint32_t c) { return c >> 14 & 3u; }
constexpr uint32_t cmd_count(uint32_t c) { return c >> 16; }

// Graphics core tags shared by GLINT 500TX/MX, Gamma and the Permedia family (Permedia 2 PRM appendix A)
enum Tag : uint32_t {
    kStartXDom = 0x000, kdXDom = 0x001, kStartXSub = 0x002, kdXSub = 0x003, kStartY = 0x004, kdY = 0x005, kCount = 0x006,
    kRender = 0x007, kContinueNewLine = 0x008, kContinueNewDom = 0x009, kContinueNewSub = 0x00a, kContinue = 0x00b,
    kBitMaskPattern = 0x00d, kRasterizerMode = 0x014, kWaitForCompletion = 0x017, kRectangleOrigin = 0x01a,
    kRectangleSize = 0x01b, kPackedDataLimits = 0x02a, kScissorMode = 0x030, kScissorMinXY = 0x031, kScissorMaxXY = 0x032,
    kScreenSize = 0x033, kAreaStippleMode = 0x034, kLineStippleMode = 0x035, kWindowOrigin = 0x039, kAreaStipplePattern0 = 0x040,
    kTextureAddressMode = 0x070, kTextureReadMode = 0x090, kTexelLut = 0x0c0, kTextureColorMode = 0x0d0, kFogMode = 0x0d2,
    kFogColor = 0x0d3, kColorDdaMode = 0x0fc, kConstantColor = 0x0fd, kAlphaTestMode = 0x100, kAntialiasMode = 0x101,
    kAlphaBlendMode = 0x102, kDitherMode = 0x103, kFbSoftwareWriteMask = 0x104, kLogicalOpMode = 0x105, kFbWriteData = 0x106,
    kRouterMode = 0x108, kLbReadMode = 0x110, kLbReadFormat = 0x111, kLbSourceOffset = 0x112, kLbWindowBase = 0x117,
    kLbWriteMode = 0x118, kLbWriteFormat = 0x119, kTextureData = 0x11d, kTextureDownloadOffset = 0x11e, kWindow = 0x130,
    kStencilMode = 0x131, kStencilData = 0x132, kStencil = 0x133, kDepthMode = 0x134, kDepth = 0x135, kFbReadMode = 0x150,
    kFbSourceOffset = 0x151, kFbPixelOffset = 0x152, kFbColor = 0x153, kFbData = 0x154, kFbSourceData = 0x155,
    kFbWindowBase = 0x156, kFbWriteMode = 0x157, kFbHardwareWriteMask = 0x158, kFbBlockColor = 0x159, kFilterMode = 0x180,
    kStatisticMode = 0x181, kSync = 0x188, kSuspendUntilFrameBlank = 0x18f,
};
constexpr uint32_t kFilterSyncTagData = 0xc00; // FilterMode: Sync tag and data to the output FIFO (PRM p.219)
constexpr uint32_t kSyncInterrupt = 1u << 31;  // Sync data: interrupt once the Sync leaves the pipeline (PRM p.254)
constexpr uint32_t kScissorUser = 1u, kScissorScreen = 2u;
constexpr uint32_t kWindowDisableLbUpdate = 1u << 18, kWindowForceLbUpdate = 1u << 3;
constexpr uint32_t kLogicOpEnable = 1u;

// Render command (PRM p.243)
constexpr uint32_t kRenderAreaStipple = 1u << 0, kRenderFastFill = 1u << 3, kRenderTrapezoid = 1u << 6, kRenderPoint = 2u << 6, kRenderRectangle = 3u << 6,
                   kRenderSyncOnBitMask = 1u << 11, kRenderSyncOnHostData = 1u << 12, kRenderTexture = 1u << 13,
                   kRenderFog = 1u << 14, kRenderSubPixel = 1u << 16, kRenderIncreaseX = 1u << 21, kRenderIncreaseY = 1u << 22;

// Partial products (PRM appendix C, p.283): the only widths frame buffer, local buffer and texture rows may have
struct Pp {
    uint16_t width;
    uint8_t p0, p1, p2;
};
inline constexpr Pp kPp[] = {
    {32, 1, 0, 0},    {64, 1, 1, 0},    {96, 1, 1, 1},    {128, 2, 1, 1},   {160, 2, 2, 1},   {192, 2, 2, 2},   {224, 3, 2, 1},
    {256, 3, 2, 2},   {288, 3, 3, 1},   {320, 3, 3, 2},   {384, 3, 3, 3},   {416, 4, 3, 1},   {448, 4, 3, 2},   {512, 4, 3, 3},
    {544, 4, 4, 1},   {576, 4, 4, 2},   {640, 4, 4, 3},   {768, 4, 4, 4},   {800, 5, 4, 1},   {832, 5, 4, 2},   {896, 5, 4, 3},
    {1024, 5, 4, 4},  {1056, 5, 5, 1},  {1088, 5, 5, 2},  {1152, 5, 5, 3},  {1280, 5, 5, 4},  {1536, 5, 5, 5},  {1568, 6, 5, 1},
    {1600, 6, 5, 2},  {1664, 6, 5, 3},  {1792, 6, 5, 4},  {2048, 6, 5, 5},
};
// Code of FBReadMode / LBReadMode / TextureMapFormat bits 0-8 of a width, false if it has none
inline bool pp_code(uint32_t width, uint32_t& code) {
    for (const Pp& p : kPp)
        if (p.width == width) return code = p.p0 | p.p1 << 3 | p.p2 << 6, true;
    return false;
}
// Smallest width with partial products of at least w, 0 if none
inline uint32_t pp_width(uint32_t w) {
    for (const Pp& p : kPp)
        if (p.width >= w) return p.width;
    return 0;
}

// Command DMA: slots of contiguous memory, each batch ends with a Sync whose data or count tells that it left the
// pipeline. One batch is fetched at a time; the DMA interrupt only means fetched, so completion comes from the Sync.
struct Ring {
    uintptr_t mmio = 0;          // registers with DMAAddress / DMACount
    abi::IoRing* io = nullptr;   // null: no clock and no interrupt, polls only (host tests)
    uint8_t* va = nullptr;       // slot memory, nullptr: commands go through the input FIFO
    uint32_t pa = 0;             // its bus address
    uint32_t slot_bytes = 0, slots = 0;
    uint32_t tail = 0;           // bytes in the slot being filled
    uint64_t queued = 0, started = 0, done = 0;
    gpu::Vec<uint32_t> len;      // bytes of each slot's batch
    gpu::Vec<uint32_t> fifo;     // the batch without DMA memory
    uint32_t irq = 0, irq_mask = 0; // IntFlags bit of the Sync interrupt, 0: none
    bool irq_claimed = false, lost = false, sync_data = false;
    uint32_t resets = 0;
    void* ctx = nullptr;
    // Fetches slot `s` of `bytes`
    void (*start)(Ring& r, uint32_t s, uint32_t bytes) = nullptr;
    // Ends batch seq with its Sync; at most kTrailerWords
    void (*trailer)(Ring& r, uint64_t seq) = nullptr;
    // Reads what the output FIFOs have, advancing done; count false: discards it
    void (*read_output)(Ring& r, bool count) = nullptr;
    // The engine stopped with batches in it: true once it works again (done and started are then queued)
    bool (*reset)(Ring& r) = nullptr;
    void (*on_reset)(Ring& r, bool ok, uint64_t hung) = nullptr;
    // Acknowledges the Sync interrupt, null: IntFlags = irq_mask
    void (*irq_ack)(Ring& r) = nullptr;
};
constexpr uint32_t kTrailerWords = 8;
constexpr uint64_t kStallUs = 2000000;

// Sets up slots of the given memory; slots == 0 uses the input FIFO
bool ring_init(Ring& r, uint8_t* va, uint32_t pa, uint32_t slot_bytes, uint32_t slots);
// Room for n more words in this batch, true unless the engine was lost
bool ring_room(Ring& r, uint32_t n);
inline uint32_t* ring_at(Ring& r) {
    return reinterpret_cast<uint32_t*>((r.va ? r.va + (r.queued + 1) % r.slots * r.slot_bytes : reinterpret_cast<uint8_t*>(r.fifo.data())) + r.tail);
}
inline void ring_put(Ring& r, uint32_t v) {
    *ring_at(r) = abi::cpu_to_le32(v);
    r.tail += 4;
}
inline void ring_reg(Ring& r, uint32_t tag, uint32_t v) {
    uint32_t* p = ring_at(r);
    p[0] = abi::cpu_to_le32(hold(tag, 1)), p[1] = abi::cpu_to_le32(v);
    r.tail += 8;
}
// Data words of n floats or words after an increment or hold command
void ring_words(Ring& r, const uint32_t* v, uint32_t n);
// Ends the batch and starts it when the engine has nothing to fetch; returns its number
uint64_t ring_kick(Ring& r);
// Reads the output, starts the next batch; true if batch seq is done
bool ring_poll(Ring& r, uint64_t seq);
// Returns once batch seq is done; false: the engine stopped and was reset (or lost)
bool ring_wait(Ring& r, uint64_t seq);
inline bool ring_idle(Ring& r) { return ring_wait(r, ring_kick(r)); }
// Forgets the batches in the engine after a reset: all count as done
void ring_forget(Ring& r);
// Batch words that fit one slot with the trailer
inline uint32_t ring_max_words(const Ring& r) { return (r.va ? r.slot_bytes : 65536u) / 4u - kTrailerWords; }

// Permedia family: Sync tag and data in the output FIFO, data the batch number (bit 31 asks for the interrupt)
void pm_trailer(Ring& r, uint64_t seq);
void pm_read_output(Ring& r, bool count);
void pm_start(Ring& r, uint32_t s, uint32_t bytes);

} // namespace fb::glint
