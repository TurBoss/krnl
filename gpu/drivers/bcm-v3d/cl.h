// Broadcom V3D 4.2 and 7.1 control list packets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

// Packet numbers, lengths and field positions as Mesa's src/broadcom/cle/v3d_packet.xml describes them.
// Fields are little-endian bit ranges after the opcode byte; an address ends where its field ends, its low bits
// are the fields below it. ver is 42 or 71.
namespace fb::v3d::cl {

enum Op : uint8_t {
    kHalt = 0, kNop = 1, kFlush = 4, kFlushAllState = 5, kStartTileBinning = 6,
    kIncrementSemaphore = 7, kWaitSemaphore = 8, kWaitPrevFrame = 9,
    kEndOfRendering = 13, kWaitTransformFeedback = 14,
    kBranchAutoChain = 15, kBranch = 16, kBranchSubList = 17, kReturn = 18, kFlushVcdCache = 19,
    kGenericTileList = 20, kBranchImplicitTile = 21, kBranchExplicitSupertile = 22, kSupertileCoords = 23,
    kClearTileBuffers = 25, kEndOfLoads = 26, kEndOfTileMarker = 27,
    kStoreTileBufferGeneral = 29, kLoadTileBufferGeneral = 30, kTfFlushAndCount = 31,
    kIndexedPrimList = 32, kIndirectIndexedInstanced = 33, kIndexedInstancedPrimList = 34,
    kVertexArrayPrims = 36, kIndirectVertexArrayInstanced = 37, kVertexArrayInstancedPrims = 38,
    kVertexArraySingleInstance = 39, kBaseVertexBaseInstance = 43, kIndexBufferSetup = 44,
    kSetInstanceId = 54, kSetPrimitiveId = 55, kPrimListFormat = 56, kSerialNumberListStart = 57,
    kGlShaderState = 64, kGlShaderStateTs = 65, kGlShaderStateGs = 66, kGlShaderStateTsGs = 67,
    kVcmCacheSize = 71, kPrimCountsFeedback = 72, kTfBuffer = 73, kTfSpecs = 74, kFlushTfData = 75,
    kL1CacheFlushControl = 76, kL2tCacheFlushControl = 77,
    kStencilCfg = 80, kBlendEnables = 83, kBlendCfg = 84, kBlendConstantColor = 86, kColorWriteMasks = 87,
    kZeroAllCentroidFlags = 88, kCentroidFlags = 89, kSampleState = 91, kOcclusionQueryCounter = 92,
    kDepthBoundsTestLimits = 93, kCfgBits = 96, kZeroAllFlatShadeFlags = 97, kFlatShadeFlags = 98,
    kZeroAllNoperspectiveFlags = 99, kNoperspectiveFlags = 100, kPointSize = 104, kLineWidth = 105,
    kDepthOffset = 106, kClipWindow = 107, kViewportOffset = 108, kClipperZMinMax = 109, kClipperXy = 110,
    kClipperZ = 111, kClipperZNoGuardband = 112, kNumberOfLayers = 119, kTileBinningModeCfg = 120,
    kTileRenderingModeCfg = 121, kMulticoreSupertileCfg = 122, kMulticoreTileListBase = 123,
    kTileCoordinates = 124, kTileCoordinatesImplicit = 125, kTileListInitialBlockSize = 126,
};

// Bytes of a packet with its opcode; 0 for opcodes the version does not have
constexpr uint32_t length(uint32_t ver, uint8_t op) {
    switch (op) {
    case kHalt: case kNop: case kFlush: case kFlushAllState: case kStartTileBinning: case kIncrementSemaphore:
    case kWaitSemaphore: case kWaitPrevFrame: case 10: case 11: case 12: case kEndOfRendering: case kReturn:
    case kFlushVcdCache: case kEndOfLoads: case kEndOfTileMarker: case kTfFlushAndCount: case kFlushTfData:
    case kZeroAllCentroidFlags: case kZeroAllFlatShadeFlags: case kZeroAllNoperspectiveFlags:
    case kTileCoordinatesImplicit:
        return 1;
    case kWaitTransformFeedback: case kBranchImplicitTile: case kPrimListFormat: case kVcmCacheSize: case kTfSpecs:
    case kBlendEnables: case kNumberOfLayers: case kTileListInitialBlockSize:
        return 2;
    case kClearTileBuffers: return ver >= 71 ? 1 : 2;
    case kSupertileCoords: case kL1CacheFlushControl: return 3;
    case kCfgBits: case kTileCoordinates: return 4;
    case kBranchAutoChain: case kBranch: case kBranchSubList: case kSetInstanceId: case kSetPrimitiveId:
    case kSerialNumberListStart: case kGlShaderState: case kGlShaderStateTs: case kGlShaderStateGs:
    case kGlShaderStateTsGs: case kPrimCountsFeedback: case kBlendCfg: case kColorWriteMasks: case kCentroidFlags:
    case kSampleState: case kOcclusionQueryCounter: case kFlatShadeFlags: case kNoperspectiveFlags: case kPointSize:
    case kLineWidth: case kMulticoreTileListBase:
        return 5;
    case kStencilCfg: return 6;
    case kBranchExplicitSupertile: return 8;
    case kGenericTileList: case kBaseVertexBaseInstance: case kIndexBufferSetup: case kTfBuffer:
    case kBlendConstantColor: case kDepthOffset: case kClipWindow: case kViewportOffset: case kClipperZMinMax:
    case kClipperXy: case kClipperZ: case kTileBinningModeCfg: case kTileRenderingModeCfg:
    case kMulticoreSupertileCfg:
        return 9;
    case kDepthBoundsTestLimits: case kClipperZNoGuardband: return ver >= 71 ? 9 : 0;
    case kIndexedPrimList: case kVertexArrayPrims: return 10;
    case kL2tCacheFlushControl: return 10;
    case kIndirectIndexedInstanced: case kIndirectVertexArrayInstanced: return 11;
    case kStoreTileBufferGeneral: case kLoadTileBufferGeneral: return 13;
    case kIndexedInstancedPrimList: case kVertexArrayInstancedPrims: case kVertexArraySingleInstance: return 14;
    default: return 0;
    }
}

// Little-endian bit fields of a packet or record
struct Bits {
    uint8_t* b;
    void put(uint32_t at, uint32_t width, uint64_t v) const {
        for (uint32_t i = 0; i < width; ++i)
            if ((v >> i) & 1u) b[(at + i) / 8] |= static_cast<uint8_t>(1u << ((at + i) % 8));
    }
    void u32(uint32_t at, uint32_t v) const { put(at, 32, v); }
    void f32(uint32_t at, float f) const { u32(at, __builtin_bit_cast(uint32_t, f)); }
    // An address whose field ends at bit end: the low bits below it belong to other fields
    void addr(uint32_t end, uint32_t a) const { put(end - 32, 32, a); }
    uint64_t get(uint32_t at, uint32_t width) const {
        uint64_t v = 0;
        for (uint32_t i = 0; i < width; ++i) v |= uint64_t{(b[(at + i) / 8] >> ((at + i) % 8)) & 1u} << i;
        return v;
    }
};

// Upper 16 bits of a float, the "f187" fields
inline uint32_t f187(float f) { return __builtin_bit_cast(uint32_t, f) >> 16; }

// A control list in GPU memory: cpu is its mapping, gpu its address for the V3D. Overflow is sticky.
class Writer {
public:
    Writer() = default;
    Writer(uint8_t* cpu, uint32_t gpu, uint32_t cap) : cpu_(cpu), gpu_(gpu), cap_(cap) {}
    uint32_t here() const { return gpu_ + used_; }
    uint32_t used() const { return used_; }
    uint32_t start() const { return gpu_; }
    const uint8_t* data() const { return cpu_; }
    bool ok() const { return !over_; }
    uint32_t left() const { return cap_ - used_; }
    uint8_t* cursor() const { return cpu_ + used_; }
    // Room for a packet of n bytes, zeroed; a scratch area once the list is full
    Bits packet(uint8_t op, uint32_t n) {
        if (!n || over_ || cap_ - used_ < n) return over_ = true, Bits{scratch_};
        uint8_t* p = cpu_ + used_;
        for (uint32_t i = 0; i < n; ++i) p[i] = 0;
        p[0] = op, used_ += n;
        return Bits{p + 1};
    }
    Bits emit(uint32_t ver, uint8_t op) { return packet(op, length(ver, op)); }
    // Raw bytes: records that the CL refers to
    uint8_t* reserve(uint32_t n, uint32_t align) {
        const uint32_t pad = (align - (gpu_ + used_) % align) % align;
        if (over_ || cap_ - used_ < pad + n) return over_ = true, nullptr;
        for (uint32_t i = 0; i < pad + n; ++i) cpu_[used_ + i] = 0;
        used_ += pad;
        uint8_t* p = cpu_ + used_;
        used_ += n;
        return p;
    }

private:
    uint8_t* cpu_ = nullptr;
    uint32_t gpu_ = 0, cap_ = 0, used_ = 0;
    bool over_ = false;
    uint8_t scratch_[16] = {};
};

enum Prim : uint8_t { kPoints = 0, kLines = 1, kLineLoop = 2, kLineStrip = 3, kTris = 4, kTriStrip = 5, kTriFan = 6 };
enum MemFormat : uint8_t { kRaster = 0, kLinearTile = 1, kUbLinear1 = 2, kUbLinear2 = 3, kUifNoXor = 4, kUifXor = 5 };
enum Buffer : uint8_t { kRt0 = 0, kNone = 8, kZ = 9, kStencil = 10, kZs = 11 };
enum Decimate : uint8_t { kSample0 = 0, kDecimate4x = 1, kAllSamples = 3 };
enum Bpp : uint8_t { kBpp32 = 0, kBpp64 = 1, kBpp128 = 2 };
enum DepthType : uint8_t { kDepth32f = 0, kDepth24 = 1, kDepth16 = 2 };

// Primitive tile binning (thread 0)
struct BinCfg {
    uint32_t width = 0, height = 0;
    uint32_t rts = 1;                 // 4.2
    uint32_t max_bpp = kBpp32;        // 4.2
    bool msaa = false, double_buffer = false; // 4.2
    uint32_t log2_tile_w = 0, log2_tile_h = 0; // 7.1, 0 = 8 pixels
    uint32_t initial_block = 1, block = 0; // 0: 64, 1: 128, 2: 256 bytes
};
inline bool tile_binning_mode_cfg(Writer& w, uint32_t ver, const BinCfg& c) {
    const Bits p = w.emit(ver, kTileBinningModeCfg);
    p.put(2, 2, c.initial_block), p.put(4, 2, c.block);
    if (ver >= 71) {
        p.put(8, 3, c.log2_tile_w), p.put(11, 3, c.log2_tile_h);
    } else {
        p.put(8, 4, c.rts - 1), p.put(12, 2, c.max_bpp), p.put(14, 1, c.msaa), p.put(15, 1, c.double_buffer);
    }
    p.put(32, 16, c.width - 1), p.put(48, 16, c.height - 1);
    return w.ok();
}
inline void number_of_layers(Writer& w, uint32_t ver, uint32_t layers) { w.emit(ver, kNumberOfLayers).put(0, 8, layers - 1); }
inline void simple(Writer& w, uint32_t ver, Op op) { (void)w.emit(ver, op); }
inline void occlusion_query_counter(Writer& w, uint32_t ver, uint32_t addr) { w.emit(ver, kOcclusionQueryCounter).addr(32, addr); }
inline void branch(Writer& w, uint32_t ver, Op op, uint32_t addr) { w.emit(ver, op).addr(32, addr); }

// Tile rendering (thread 1)
struct RenderCfg {
    uint32_t width = 0, height = 0, rts = 1;
    uint32_t max_bpp = kBpp32;      // 4.2
    bool msaa = false, double_buffer = false;
    uint32_t depth_type = kDepth32f;
    bool early_z_disable = false, early_z_dir = false, early_zs_clear = false;
    bool depth_disable = false;     // 7.1
    uint32_t log2_tile_w = 0, log2_tile_h = 0; // 7.1
};
inline void rendering_common(Writer& w, uint32_t ver, const RenderCfg& c) {
    const Bits p = w.emit(ver, kTileRenderingModeCfg);
    p.put(4, 4, c.rts - 1), p.put(8, 16, c.width), p.put(24, 16, c.height);
    if (ver < 71) p.put(40, 2, c.max_bpp);
    p.put(42, 1, c.msaa), p.put(43, 1, c.double_buffer);
    if (ver >= 71) p.put(44, 1, c.depth_disable);
    p.put(45, 1, c.early_z_dir), p.put(46, 1, c.early_z_disable), p.put(47, 4, c.depth_type), p.put(51, 1, c.early_zs_clear);
    if (ver >= 71) p.put(52, 3, c.log2_tile_w), p.put(55, 3, c.log2_tile_h);
}
struct RtCfg {
    uint32_t bpp = kBpp32;
    uint32_t type = 0;   // internal type (4.2) or type and clamping (7.1)
    uint32_t clamp = 0;  // 4.2
    uint32_t clear[4] = {}; // clear colour in the internal format, 128 bits
    uint32_t base = 0, stride = 0; // 7.1: tile buffer base in 512-bit units, stride in 128-bit units
    uint32_t uif_pad = 0;          // 4.2 part 3: padded height in UIF blocks, if the store needs it
    uint32_t height_or_stride = 0; // 4.2 part 3
};
// 4.2: the four render target formats in one packet
inline void rendering_color42(Writer& w, const RtCfg* rt, uint32_t n) {
    const Bits p = w.emit(42, kTileRenderingModeCfg);
    p.put(0, 4, 1);
    for (uint32_t i = 0; i < n && i < 4; ++i) {
        const uint32_t at = 4 + 8 * i;
        p.put(at, 2, rt[i].bpp), p.put(at + 2, 4, rt[i].type), p.put(at + 6, 2, rt[i].clamp);
    }
}
// Clear colour (4.2) or render target layout and clear colour (7.1) of render target i
inline void rendering_rt(Writer& w, uint32_t ver, uint32_t i, const RtCfg& rt) {
    const uint32_t* c = rt.clear;
    if (ver >= 71) {
        Bits p = w.emit(ver, kTileRenderingModeCfg);
        p.put(0, 3, 2), p.put(3, 3, i), p.put(7, 11, rt.base), p.put(18, 7, rt.stride - 1), p.put(25, 2, rt.bpp);
        p.put(27, 5, rt.type), p.u32(32, c[0]);
        if (rt.bpp >= kBpp64) {
            p = w.emit(ver, kTileRenderingModeCfg);
            p.put(0, 3, 3), p.put(3, 3, i), p.put(24, 40, uint64_t{c[1]} | uint64_t{c[2] & 0xffu} << 32);
        }
        if (rt.bpp >= kBpp128) {
            p = w.emit(ver, kTileRenderingModeCfg);
            p.put(0, 3, 4), p.put(3, 3, i), p.put(8, 56, uint64_t{c[2] >> 8} | uint64_t{c[3]} << 24);
        }
        return;
    }
    Bits p = w.emit(ver, kTileRenderingModeCfg);
    p.put(0, 4, 3), p.put(4, 4, i), p.u32(8, c[0]), p.put(40, 24, c[1] & 0xffffffu);
    if (rt.bpp >= kBpp64) {
        p = w.emit(ver, kTileRenderingModeCfg);
        p.put(0, 4, 4), p.put(4, 4, i), p.u32(8, c[1] >> 24 | c[2] << 8), p.put(40, 24, c[2] >> 24 | (c[3] & 0xffffu) << 8);
    }
    if (rt.bpp >= kBpp128 || rt.uif_pad) {
        p = w.emit(ver, kTileRenderingModeCfg);
        p.put(0, 4, 5), p.put(4, 4, i), p.put(8, 16, c[3] >> 16), p.put(24, 16, rt.height_or_stride);
        p.put(40, 13, rt.uif_pad);
    }
}
inline void rendering_zs_clear(Writer& w, uint32_t ver, float z, uint32_t stencil) {
    const Bits p = w.emit(ver, kTileRenderingModeCfg);
    p.put(0, 4, ver >= 71 ? 1 : 2), p.put(8, 8, stencil), p.f32(16, z);
}
inline void initial_block_size(Writer& w, uint32_t ver, uint32_t size, bool chained) {
    const Bits p = w.emit(ver, kTileListInitialBlockSize);
    p.put(0, 2, size), p.put(2, 1, chained);
}
inline void tile_list_base(Writer& w, uint32_t ver, uint32_t addr, uint32_t set) {
    const Bits p = w.emit(ver, kMulticoreTileListBase);
    p.addr(32, addr & ~63u), p.put(0, 4, set);
}
struct SupertileCfg {
    uint32_t st_w = 1, st_h = 1;           // supertile size in tiles
    uint32_t frame_st_w = 1, frame_st_h = 1; // frame in supertiles
    uint32_t tiles_w = 1, tiles_h = 1;     // frame in tiles
    bool multicore = false, raster_order = false;
    uint32_t bin_lists = 1;
};
inline void supertile_cfg(Writer& w, uint32_t ver, const SupertileCfg& c) {
    const Bits p = w.emit(ver, kMulticoreSupertileCfg);
    p.put(0, 8, c.st_w - 1), p.put(8, 8, c.st_h - 1), p.put(16, 8, c.frame_st_w), p.put(24, 8, c.frame_st_h);
    p.put(32, 12, c.tiles_w), p.put(44, 12, c.tiles_h), p.put(56, 1, c.multicore), p.put(60, 1, c.raster_order);
    p.put(61, 3, c.bin_lists - 1);
}
inline void tile_coordinates(Writer& w, uint32_t ver, uint32_t x, uint32_t y) {
    const Bits p = w.emit(ver, kTileCoordinates);
    p.put(0, 12, x), p.put(12, 12, y);
}
inline void supertile_coords(Writer& w, uint32_t ver, uint32_t x, uint32_t y) {
    const Bits p = w.emit(ver, kSupertileCoords);
    p.put(0, 8, x), p.put(8, 8, y);
}
inline void generic_tile_list(Writer& w, uint32_t ver, uint32_t start, uint32_t end) {
    const Bits p = w.emit(ver, kGenericTileList);
    p.addr(32, start), p.addr(64, end);
}
inline void branch_implicit_tile(Writer& w, uint32_t ver, uint32_t set) { w.emit(ver, kBranchImplicitTile).put(0, 8, set); }
inline void prim_list_format(Writer& w, uint32_t ver, uint32_t type, bool strip_fan) {
    const Bits p = w.emit(ver, kPrimListFormat);
    p.put(0, 6, type), p.put(7, 1, strip_fan);
}
inline void set_instance_id(Writer& w, uint32_t ver, uint32_t id) { w.emit(ver, kSetInstanceId).u32(0, id); }
// 4.2: clear the colour and/or depth/stencil tile buffers; 7.1: all render targets
inline void clear_tile_buffers(Writer& w, uint32_t ver, bool rts, bool zs) {
    const Bits p = w.emit(ver, kClearTileBuffers);
    if (ver < 71) p.put(0, 1, rts), p.put(1, 1, zs);
}

// Load or store of one tile buffer
struct TileIo {
    uint32_t buffer = kNone;
    uint32_t format = kRaster;      // MemFormat
    bool flip_y = false;
    uint32_t dither = 0;            // store only
    uint32_t decimate = kSample0;
    uint32_t image_format = 0;      // output image format
    bool clear = false;             // store: clear the buffer it stored; load: force alpha to 1
    bool channel_reverse = false, rb_swap = false;
    uint32_t height_in_ub_or_stride = 0, height = 0;
    uint32_t addr = 0;
};
inline void tile_buffer_io(Writer& w, uint32_t ver, bool store, const TileIo& t) {
    const Bits p = w.emit(ver, store ? kStoreTileBufferGeneral : kLoadTileBufferGeneral);
    p.put(0, 4, t.buffer), p.put(4, 3, t.format), p.put(7, 1, t.flip_y);
    if (store) p.put(8, 2, t.dither);
    p.put(10, 2, t.decimate), p.put(12, 6, t.image_format), p.put(18, 1, t.clear), p.put(19, 1, t.channel_reverse);
    p.put(20, 1, t.rb_swap), p.put(28, 20, t.height_in_ub_or_stride), p.put(48, 16, t.height), p.u32(64, t.addr);
}

// Draw state of the binner
struct CfgBits {
    bool front = true, back = true, clockwise = false, depth_offset = false;
    uint32_t line_raster = 0, oversample = 0;
    bool wireframe = false;
    uint32_t depth_func = 7; // always
    bool z_updates = false, early_z = false, early_z_updates = false; // early Z: 4.2
    bool stencil = false, blend = false, point_fill = false, d3d_provoking = false;
    bool depth_bounds = false, z_clamp = false; // 7.1
    uint32_t z_clip = 0;                         // 7.1
};
inline void cfg_bits(Writer& w, uint32_t ver, const CfgBits& c) {
    const Bits p = w.emit(ver, kCfgBits);
    p.put(0, 1, c.front), p.put(1, 1, c.back), p.put(2, 1, c.clockwise), p.put(3, 1, c.depth_offset);
    if (ver >= 71) p.put(4, 1, c.line_raster), p.put(5, 1, c.depth_bounds), p.put(10, 1, c.z_clamp), p.put(22, 2, c.z_clip);
    else p.put(4, 2, c.line_raster), p.put(16, 1, c.early_z), p.put(17, 1, c.early_z_updates);
    p.put(6, 2, c.oversample), p.put(11, 1, c.wireframe), p.put(12, 3, c.depth_func), p.put(15, 1, c.z_updates);
    p.put(18, 1, c.stencil), p.put(19, 1, c.blend), p.put(20, 1, c.point_fill), p.put(21, 1, c.d3d_provoking);
}
// Translation in pixels; fine parts must be positive, coarse ones count 64 pixels
inline void viewport_offset(Writer& w, uint32_t ver, float x, float y) {
    // Negative parts move into the coarse field in whole 64-pixel blocks; fine is u14.8, rounded (as Mesa)
    auto split = [](float v, int32_t& coarse) {
        coarse = 0;
        if (!(v >= -32768.0f)) v = 0.0f; // NaN and far left: nothing sensible to draw
        if (v < 0.0f) {
            coarse = -static_cast<int32_t>((-v + 63.999f) / 64.0f);
            v -= 64.0f * static_cast<float>(coarse);
        }
        const float fine = v * 256.0f + 0.5f;
        return fine >= 4194303.0f ? 4194303u : static_cast<uint32_t>(fine);
    };
    int32_t cx = 0, cy = 0;
    const uint32_t fx = split(x, cx), fy = split(y, cy);
    const Bits p = w.emit(ver, kViewportOffset);
    p.put(0, 22, fx), p.put(22, 10, static_cast<uint32_t>(cx));
    p.put(32, 22, fy), p.put(54, 10, static_cast<uint32_t>(cy));
}
// Half the viewport in pixels; the packet takes 1/256 (4.2) or 1/64 (7.1) pixels
inline void clipper_xy(Writer& w, uint32_t ver, float half_w, float half_h) {
    const float g = ver >= 71 ? 64.0f : 256.0f;
    const Bits p = w.emit(ver, kClipperXy);
    p.f32(0, half_w * g), p.f32(32, half_h * g);
}
inline void clipper_z(Writer& w, uint32_t ver, float scale, float offset, bool no_guardband = false) {
    const Bits p = w.emit(ver, ver >= 71 && no_guardband ? kClipperZNoGuardband : kClipperZ);
    p.f32(0, scale), p.f32(32, offset);
}
inline void clipper_z_minmax(Writer& w, uint32_t ver, float zmin, float zmax) {
    const Bits p = w.emit(ver, kClipperZMinMax);
    p.f32(0, zmin), p.f32(32, zmax);
}
inline void clip_window(Writer& w, uint32_t ver, uint32_t x, uint32_t y, uint32_t cw, uint32_t ch) {
    const Bits p = w.emit(ver, kClipWindow);
    p.put(0, 16, x), p.put(16, 16, y), p.put(32, 16, cw), p.put(48, 16, ch);
}
inline void point_size(Writer& w, uint32_t ver, float s) { w.emit(ver, kPointSize).f32(0, s); }
inline void line_width(Writer& w, uint32_t ver, float s) { w.emit(ver, kLineWidth).f32(0, s); }
inline void depth_offset(Writer& w, uint32_t ver, float factor, float units, float limit) {
    const Bits p = w.emit(ver, kDepthOffset);
    p.put(0, 16, f187(factor)), p.put(16, 16, f187(units)), p.f32(32, limit);
}
inline void blend_enables(Writer& w, uint32_t ver, uint32_t mask) { w.emit(ver, kBlendEnables).put(0, 8, mask); }
struct Blend {
    uint32_t alpha_mode = 0, alpha_src = 1, alpha_dst = 0, color_mode = 0, color_src = 1, color_dst = 0;
    uint32_t rt_mask = 0xf;
};
inline void blend_cfg(Writer& w, uint32_t ver, const Blend& b) {
    const Bits p = w.emit(ver, kBlendCfg);
    p.put(0, 4, b.alpha_mode), p.put(4, 4, b.alpha_src), p.put(8, 4, b.alpha_dst), p.put(12, 4, b.color_mode);
    p.put(16, 4, b.color_src), p.put(20, 4, b.color_dst), p.put(24, ver >= 71 ? 8 : 4, b.rt_mask);
}
inline void blend_constant(Writer& w, uint32_t ver, const uint16_t rgba_f16[4]) {
    const Bits p = w.emit(ver, kBlendConstantColor);
    for (uint32_t i = 0; i < 4; ++i) p.put(16 * i, 16, rgba_f16[i]);
}
// Bits set disable writes: four per render target, render target 0 lowest
inline void color_write_masks(Writer& w, uint32_t ver, uint32_t disabled) { w.emit(ver, kColorWriteMasks).u32(0, disabled); }
struct Stencil {
    uint32_t ref = 0, test_mask = 0xff, func = 7, sfail = 1, zfail = 1, pass = 1, write_mask = 0xff;
    bool front = true, back = true;
};
inline void stencil_cfg(Writer& w, uint32_t ver, const Stencil& s) {
    const Bits p = w.emit(ver, kStencilCfg);
    p.put(0, 8, s.ref), p.put(8, 8, s.test_mask), p.put(16, 3, s.func), p.put(19, 3, s.sfail), p.put(22, 3, s.zfail);
    p.put(25, 3, s.pass), p.put(28, 1, s.front), p.put(29, 1, s.back), p.put(32, 8, s.write_mask);
}
// Flags of 24 varyings from offset on (flat shading, centroid, noperspective); lower and higher ones per action
inline void varying_flags(Writer& w, uint32_t ver, Op op, uint32_t offset, uint32_t lower, uint32_t higher, uint32_t flags) {
    const Bits p = w.emit(ver, op);
    p.put(0, 4, offset), p.put(4, 2, lower), p.put(6, 2, higher), p.put(8, 24, flags);
}
inline void sample_state(Writer& w, uint32_t ver, uint32_t mask, float coverage) {
    const Bits p = w.emit(ver, kSampleState);
    p.put(0, 4, mask), p.put(16, 16, f187(coverage));
}
inline void vcm_cache_size(Writer& w, uint32_t ver, uint32_t bin, uint32_t render) {
    const Bits p = w.emit(ver, kVcmCacheSize);
    p.put(0, 4, bin), p.put(4, 4, render);
}
// Shader state record at addr (32-byte aligned) with attrs attribute records behind it
inline void gl_shader_state(Writer& w, uint32_t ver, uint32_t addr, uint32_t attrs) {
    const Bits p = w.emit(ver, kGlShaderState);
    p.addr(32, addr & ~31u), p.put(0, 5, attrs);
}
inline void vertex_array_prims(Writer& w, uint32_t ver, uint32_t mode, uint32_t count, uint32_t first) {
    const Bits p = w.emit(ver, kVertexArrayPrims);
    p.put(0, 8, mode), p.u32(8, count), p.u32(40, first);
}
inline void vertex_array_instanced(Writer& w, uint32_t ver, uint32_t mode, uint32_t count, uint32_t instances, uint32_t first) {
    const Bits p = w.emit(ver, kVertexArrayInstancedPrims);
    p.put(0, 8, mode), p.u32(8, count), p.u32(40, instances), p.u32(72, first);
}
// index type: 0 8-bit, 1 16-bit, 2 32-bit; offset in bytes into the index buffer
inline void indexed_prims(Writer& w, uint32_t ver, uint32_t mode, uint32_t type, uint32_t count, bool restart, uint32_t offset) {
    const Bits p = w.emit(ver, kIndexedPrimList);
    p.put(0, 6, mode), p.put(6, 2, type), p.put(8, 31, count), p.put(39, 1, restart), p.u32(40, offset);
}
inline void indexed_instanced(Writer& w, uint32_t ver, uint32_t mode, uint32_t type, uint32_t count, bool restart,
                              uint32_t instances, uint32_t offset) {
    const Bits p = w.emit(ver, kIndexedInstancedPrimList);
    p.put(0, 6, mode), p.put(6, 2, type), p.put(8, 31, count), p.put(39, 1, restart), p.u32(40, instances), p.u32(72, offset);
}
inline void index_buffer_setup(Writer& w, uint32_t ver, uint32_t addr, uint32_t size) {
    const Bits p = w.emit(ver, kIndexBufferSetup);
    p.addr(32, addr), p.u32(32, size);
}
inline void base_vertex_base_instance(Writer& w, uint32_t ver, uint32_t base_vertex, uint32_t base_instance) {
    const Bits p = w.emit(ver, kBaseVertexBaseInstance);
    p.u32(0, base_vertex), p.u32(32, base_instance);
}

} // namespace fb::v3d::cl
