// PowerVR PCX2 render-only driver: state shared by the engine, scene, texture and attach parts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "abi/pci.h"
#include "core/util/range_heap.h"
#include "core/vec.h"
#include "drivers/fb_drv.h"
#include "drivers/powervr-pcx/pcx_scene.h"
#include "drivers/powervr-pcx/pcx_texfmt.h"

namespace fb::pcx {

namespace pipe = gpu::pipe;

template <class T> constexpr T mn(T a, T b) { return a < b ? a : b; }
template <class T> constexpr T mx(T a, T b) { return a < b ? b : a; }
template <class T> constexpr T cl(T v, T lo, T hi) { return v < lo ? lo : v > hi ? hi : v; }

inline constexpr uint32_t kParamBlock = 1u << 20;             // one kDmaAlloc, 64 TLB slots
inline constexpr uint32_t kParamBlockIsa = 64u << 10;         // below 16 MiB, kDmaIsa stays within 64 KiB
inline constexpr uint32_t kRegionBytes = 512u << 10;          // region stream area at the end of the TLB space
inline constexpr uint32_t kPlaneBytes = kTlbSpace - kRegionBytes;
inline constexpr uint32_t kTspMinBytes = 128u << 10, kTspWindow = 64, kRecFrames = 64;
inline constexpr uint32_t kLmemUnit = 256;                    // allocation granularity of local memory
inline constexpr uint32_t kTimeoutMs = 2000, kResetReads = 64, kIrqGraceMs = 50;
inline constexpr uint32_t kWhiteTexWord = kTex16Bit | kWhiteTexelOff / 2;
inline constexpr uint32_t kFogRampTexWord = kTex16Bit | kTex4444 | kFogRampOff / 2;

// Register values of one render
struct Render {
    uint32_t packmode, sofaddr, lstride, xclip, fogamount, fogcol, camera, bilinear, fastfog, ieeefp, object_offset, page_ctrl;
    const uint32_t* tlb;
};

// Register state last written: unchanged registers, TLB and fog table are skipped; invalid after the register init
struct Shadow {
    uint32_t reg[kShadowRegs];
    bool written[kShadowRegs];
    uint32_t tlb[kTlbSlots], page_ctrl;
    bool tlb_valid;
    uint32_t fog[kFogEntries];
    bool fog_valid;
};

// Local memory in kLmemUnit units: first fit, MIP chains at one offset in both banks
class Lmem {
public:
    bool init(uint32_t bytes);
    void reserve(uint32_t off, uint32_t bytes);
    // limit: end of the placement; mirror: the same range in the second bank too; ~0u: none
    uint32_t alloc(uint32_t bytes, uint32_t align, uint32_t limit, bool mirror);
    void release(uint32_t off, uint32_t bytes, bool mirror);
    uint32_t avail() const { return free_units_ * kLmemUnit; }
    uint32_t bytes() const { return units_ * kLmemUnit; }

private:
    bool used(uint32_t u) const { return map_[u >> 6] >> (u & 63) & 1; }
    void mark(uint32_t u, uint32_t n, bool on);
    gpu::Vec<uint64_t> map_;
    uint32_t units_ = 0, free_units_ = 0;
};

// Planes and region stream of one render in host memory under the TLB (one block per slot at most), its TSP blocks in
// local memory with a host copy
struct ParamSet {
    uint8_t* va[kTlbSlots];
    uint64_t bus[kTlbSlots];
    uint32_t* isp_block[kTlbSlots];
    uint32_t blocks, block_bytes; // all in one 16 MiB bus window
    uint32_t tlb[kTlbSlots];
    uint32_t page_ctrl;
    uint32_t tsp_off, tsp_bytes; // local memory
    uint32_t* tsp_host;
    uint64_t seq; // render that reads it
};

// A placed map built from a source texture: format, modification, placement and size (pcx_tex.cc VKEY)
struct TexVariant {
    uint32_t key, border;
    uint8_t base, last; // the source levels it holds (base and largest level of the binding)
    uint32_t off, bytes; // local memory, bytes per bank
    bool mirror;         // the same range in the second bank (MIP chains)
    uint32_t texword, log2, drop;
    bool mipmap;
    uint64_t scene_gen, try_gen; // last scene that lists it, last try to restore the full size
    // source changes since the build: whole levels or boxes per level
    bool dirty_all;
    uint16_t dirty_levels;
    int16_t box[kMaxTexLog2 + 1][4]; // x0, y0, x1, y1 (exclusive)
};

// A source texture by its storage, its variants
struct TexSource {
    uint64_t mem, size;
    uint32_t serial;
    TexVariant* var;
    uint32_t nvar, cap;
    bool dirty;
    uint64_t used, written_seq; // last use, last render into it
    uint32_t evict_pass;
};

// Levels of a source texture: tight rows, each level 4 byte aligned
struct SrcLayout {
    uint32_t levels = 0;
    uint64_t off[kMaxTexLog2 + 2] = {}, bytes = 0;
    bool init(const gpu::pipe::Texture& t);
};

// Window to render into
struct Target {
    uint64_t vram = 0;
    uint32_t pitch = 0, width = 0, height = 0, packmode = 0;
    abi::PipeFmt fmt = abi::PipeFmt::kNone;
    bool valid() const { return width != 0; }
    bool same(const Target& o) const { return vram == o.vram && pitch == o.pitch && width == o.width && height == o.height && fmt == o.fmt; }
};

// A depth clear of a rectangle, applied when the scene's depth mapping is known
struct ZClear {
    int x0, y0, x1, y1;
    float z;
};

struct DevStats {
    uint64_t renders = 0, irq_done = 0, poll_done = 0, timeouts = 0, resets = 0, irq_missed = 0;
    uint64_t bands = 0, band_drops = 0, keep_tiles = 0, layers = 0, skipped = 0;
    uint64_t tex_builds = 0, tex_inplace = 0, tex_evicts = 0, tex_fail = 0, tex_reduced = 0, tex_bytes = 0;
    uint64_t tex_enospc = 0, tex_renames = 0, tex_restored = 0;
    uint64_t last_us = 0;
};

struct PcxDev {
    FbDev* fb = nullptr; // the display, whose hooks this card takes over for 3D
    FbDev disp; // the display's own hooks, chained

    abi::IoRing* io = nullptr;
    const ChipInfo* chip = nullptr;
    uint32_t bdf = 0, irq = 0;
    bool irq_claimed = false, dead = false;
    uintptr_t regs = 0;
    volatile uint8_t* lmem = nullptr;
    uint32_t lmem_bytes = 0;
    Shadow shadow{};
    Lmem heap;

    // host memory of hw_sys_take when the display has none: offsets past its VRAM
    struct SysBlock {
        uint64_t off, bytes;
        void* mem; // ours, else the display's
        uint8_t* cpu;
    };
    gpu::Vec<SysBlock> sys;
    gpu::RangeHeap sys_space;

    // renders
    gpu::Vec<ParamSet> sets;
    uint32_t cur = 0;
    uint64_t seq_kicked = 0, seq_done = 0;
    uint64_t kick_us = 0;
    uint64_t kick_mem = 0, kick_bytes = 0; // the target of the last render
    bool running = false;
    uint32_t tsp_want = kTspMinBytes, tsp_peak = 0, tsp_renders = 0;

    // the scene
    Scene scene;
    bool scene_open = false, chain = false;
    uint64_t scene_gen = 0;
    size_t chain_bins = 0;
    Target target;
    bool clear_pending = false;
    uint32_t clear_rgb = 0;
    float clear_depth = 1.0f;
    bool depth_cleared = false; // else the depth buffer is unknown: the far end
    gpu::Vec<ZClear> zclears;
    int polarity = 1, scene_polarity = 0;
    Smooth smooth = kSmoothShared; // Gouraud colours, Mesa pcx_smooth (default 0: the vendor's shared hue)
    int scene_filter = -1, tex_filter = 0;
    bool scene_fogged = false, fog_on = false, fog_custom = false;
    uint32_t fog_rgb = 0, fog_amount = 0;
    uint32_t fog_table[kFogEntries]{};
    uint32_t rec_frames = 0;
    gpu::Vec<uint8_t> keep_listed;
    gpu::Vec<uint32_t> keep_tex;

    // textures
    gpu::Vec<TexSource> tex;
    TexSource* tex_busy = nullptr; // its variants are in use
    TexVariant* cur_var = nullptr;  // of the draw, until it returns
    float tc_lo[2]{}, tc_hi[2]{};    // of the draw: texture coordinates the clamp emulation draws exactly
    uint64_t tex_clock = 0;
    uint32_t evict_pass = 1;
    gpu::Vec<uint8_t> tex_tmp; // RGBA8 level while a variant builds
    gpu::Vec<uint16_t> tex_words;

    // local memory renders may still read: back once the scene of gen closed and its renders ended
    struct Pending {
        uint32_t off, bytes;
        bool mirror;
        uint64_t gen;
    };
    struct Closing {
        uint64_t gen, seq; // closed scene, its last render
    };
    gpu::Vec<Pending> pending;
    gpu::Vec<Closing> closing;
    uint64_t gen_done = 0; // scenes up to this one closed with their renders ended

    DevStats stats;
};

extern PcxDev g_pcx;
inline PcxDev* dev_of(const FbDev*) { return &g_pcx; }

// pcx_hw.cc
bool hw_init(PcxDev* d);
void hw_regs_init(PcxDev* d);
bool param_sets_init(PcxDev* d, uint32_t n);
void param_sets_fini(PcxDev* d);
bool tsp_resize(PcxDev* d, ParamSet& s, uint32_t bytes);
void kick(PcxDev* d, ParamSet& s, const RenderInfo& info, const Target& t);
bool wait_render(PcxDev* d, uint64_t seq);
bool render_busy(PcxDev* d);
bool kick_writes(const PcxDev* d, uint64_t mem, uint64_t bytes); // the running render writes into the range
void lmem_write_reserved(PcxDev* d);

// pcx_render.cc
bool scene_open(PcxDev* d);
void render_scene(PcxDev* d, bool keep_open);
void close_scene(PcxDev* d);
bool scene_full(PcxDev* d);
void scene_layer(PcxDev* d, float dz, bool clip);
void scene_zclear(PcxDev* d, const ZClear& z, int polarity);
void scene_quiesce(PcxDev* d);
float depth_value(const PcxDev* d, float z, int polarity);

// pcx_tex.cc
bool tex_format_ok(abi::PipeFmt f);
bool tex_use(PcxDev* d, const gpu::pipe::State& st, TexMod mod, uint8_t ref, bool opaque, bool alpha_only, State& ps);
bool fmt_alpha(const gpu::pipe::Texture& t);
void tex_written(PcxDev* d, const gpu::pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void tex_rendered(PcxDev* d, uint64_t mem, uint64_t bytes);
void tex_forget(PcxDev* d, uint64_t mem, uint64_t bytes);
bool tex_evict(PcxDev* d, uint32_t bytes);
void lmem_retire(PcxDev* d, uint32_t off, uint32_t bytes, bool mirror, uint64_t gen);
void lmem_reclaim(PcxDev* d);
uint8_t* cpu_of(PcxDev* d, uint64_t off, uint64_t bytes);

// pcx_3d.cc
void init_pipe(PcxDev* d);

// driver.cc
void sync_display(PcxDev* d);
bool attach(abi::IoRing* io, FbDev& display, const abi::PciDevInfo& p, const ChipInfo& chip, uintptr_t regs, volatile uint8_t* lmem, uint32_t lmem_bytes);

} // namespace fb::pcx
