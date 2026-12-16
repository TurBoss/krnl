// Intel Xe (DG1) RCS 3D pipeline: batch arena, kernel heap, surface shadows and the gpu::pipe hooks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "gt.h"
#include "core/pipe.h"
#include "drivers/intel-xe/eu/cg.h"

namespace fb::xe {

inline constexpr uint32_t kRelocState = 1u << 31, kRelocBulk = 1u << 30;

// One RCS submission: indirect state and commands are staged in system memory, then copied into an
// arena chunk whose start is the surface / dynamic state base of the batch. 64-bit fields holding a
// chunk-relative address are listed in relocs and rebased when the chunk is known.
struct Batch {
    gpu::Vec<uint32_t> state; // indirect state (offsets relative to the chunk start)
    gpu::Vec<uint32_t> cmd;   // batch commands, placed after the state
    gpu::Vec<uint32_t> relocs; // cmd dword index, or state dword index | kRelocState (| kRelocBulk: bulk-relative)
    const void* bulk = nullptr; // data copied behind the commands at submission
    uint32_t bulk_bytes = 0;
    bool oom = false;
    void reset() { state.clear(), cmd.clear(), relocs.clear(), bulk = nullptr, bulk_bytes = 0, oom = false; }

    void reloc_cmd(const uint32_t* at);  // qword at `at` in cmd
    void reloc_state(uint32_t byte_off, bool to_bulk = false); // qword at byte_off in state
    uint32_t* dw(uint32_t n);                                // n command dwords
    uint32_t alloc(uint32_t bytes, uint32_t align, uint32_t** p); // state block, returns its offset
    uint32_t put(const void* data, uint32_t bytes, uint32_t align);
    template <class S> void emit(const S& s) {
        if (uint32_t* p = dw(S::kLength)) s.pack(p);
    }
    template <class S> uint32_t state_of(const S& s, uint32_t align) {
        uint32_t* p = nullptr;
        const uint32_t off = alloc(S::kLength * 4, align, &p);
        if (p) s.pack(p);
        return off;
    }
};

// Compiled shader: kernel in the instruction heap plus the compiler's interface description.
struct XeShader {
    eu::Program prog;
    uint64_t ksp = 0;   // offset from the instruction base
    uint64_t size = 0;  // heap bytes (code plus prefetch padding)
};

// Surface as the 3D pipeline addresses it: render target, texture, RAW buffer or depth buffer.
struct HwSurf {
    uint64_t addr = 0;                   // GPU address, or offset in the batch's bulk data when local
    uint32_t format = 0;                 // SURFACE_FORMAT (depth: 3DSTATE_DEPTH_BUFFER format)
    uint32_t type = 1;                   // SURFTYPE_*
    uint32_t width = 1, height = 1, depth = 1; // depth: array layers, cube faces (6 per cube) or 3D depth
    uint32_t pitch = 0, qpitch = 0;      // bytes, element rows between layers
    uint32_t levels = 1, min_lod = 0;    // sampled: MIP count and base level
    uint32_t lod = 0, layer = 0;         // render target level, first array layer
    bool tiled_y = false, integer = false, local = false;
    uint8_t swizzle[4] = {4, 5, 6, 7};   // SCS_RED .. SCS_ALPHA
};

struct HwVb {
    uint64_t addr = 0;                   // GPU address, or batch state offset when local
    uint32_t size = 0, stride = 0, divisor = 0;
    bool local = false;
};

struct HwElem {
    uint32_t vb = 0, offset = 0, format = 0, bytes = 16;
    uint8_t comps = 4;                   // components the format provides
    bool integer = false;                // missing w is 1 as integer
    bool bgra = false;
};

// Constant buffer as the shaders read it: CPU bytes or a GPU range.
struct HwCbuf {
    const uint8_t* cpu = nullptr;
    uint64_t addr = 0;
    uint32_t bytes = 0;
};

// Complete hardware state of one draw; pipe draws and internal rect draws both build one.
struct DrawSetup {
    const struct XeShader* vs = nullptr;
    const struct XeShader* fs = nullptr;
    HwSurf rt[gpu::pipe::kMaxTargets];
    bool rt_alpha_one[gpu::pipe::kMaxTargets] = {}; // format without alpha: destination alpha reads 1
    uint32_t nrt = 0;
    gpu::pipe::Blend blend[gpu::pipe::kMaxTargets];
    float blend_color[4] = {};
    bool has_depth = false, has_stencil = false;
    HwSurf depth, stencil;
    gpu::pipe::DepthStencil ds;
    gpu::pipe::Raster rs;
    gpu::pipe::Viewport vp;
    bool scissor_en = false;
    gpu::pipe::Rect scissor;
    uint32_t fb_width = 1, fb_height = 1;
    HwSurf tex[gpu::pipe::kStages][eu::kMaxTexUnits];
    gpu::pipe::Sampler samp[gpu::pipe::kStages][eu::kMaxTexUnits];
    HwCbuf cb[gpu::pipe::kStages][gpu::pipe::kMaxCbufs];
    HwVb vb[gpu::pipe::kMaxVertexBuffers];
    HwElem elem[gpu::pipe::kMaxAttribs];  // by VS input location
    bool elem_valid[gpu::pipe::kMaxAttribs] = {};
    uint32_t elem_const[gpu::pipe::kMaxAttribs][4] = {}; // locations without a bound attribute
    HwVb edge;                            // polygon edge flag bytes
    bool edge_flags = false;
    gpu::pipe::StreamOut so;              // addr of its buffers in so_addr
    uint64_t so_addr[abi::kPipeMaxStreamBuffers] = {};
    uint64_t ib_addr = 0;
    uint32_t ib_size = 0, ib_bytes = 0;
    bool ib_restart = false;
    uint32_t restart_index = 0;
    gpu::pipe::Draw draw;
    bool count = false;                   // samples passed advance PS_DEPTH_COUNT
    uint64_t count_begin = 0, count_end = 0; // GPU addresses of its value before and after the draw (0: not stored)
};

// Counter values at the begin and end of one occlusion query interval, complete once seqno passed.
struct QuerySlot {
    uint64_t gtt = 0, lmem = 0;
    uint32_t seqno = 0;
};
struct XeQuery {
    gpu::Vec<QuerySlot> pend; // ended intervals not summed yet
    QuerySlot open;
    bool active = false, counted = false; // counted: a draw stored the begin value
    uint32_t end_seqno = 0; // last work before the end: results become available in submission order
    uint64_t total = 0;
};

// Driver copy of a gpu::pipe surface in a layout the 3D pipeline needs: Intel mip layout textures, Y-tiled depth
// and Y-tiled stencil (Gen12 keeps the two apart, gpu::pipe packs them in kZ24UnormS8Uint).
enum class ShadowKind : uint8_t { kTexture, kDepth, kStencil, kColor };
struct Shadow {
    gpu::pipe::Mem src;       // linear source range in the pool
    gpu::pipe::PipeFmt fmt = gpu::pipe::PipeFmt::kNone;
    uint32_t width = 0, height = 0, depth = 1, levels = 1, dim = 2, serial = 0;
    uint32_t src_pitch = 0;   // linear row pitch (all but textures)
    Mem mem;                  // shadow storage (GPU only)
    uint32_t pitch = 0;
    ShadowKind kind = ShadowKind::kTexture;
    bool src_valid = true;    // the linear source holds the current data
    bool shadow_valid = false;
    uint32_t last_use = 0;    // draw serial, for eviction
    uint32_t small_reads = 0; // since the last write (colour)
};

// Consecutive draws into the same targets share a batch that is submitted when anything else needs the engine.
// Small writes to memory the open draws do not touch run before them, from a batch of their own.
struct OpenDraws {
    struct Range {
        uint64_t start, end; // GPU addresses
    };
    Batch writes, draws;
    bool open = false;
    uint32_t nrt = 0;
    HwSurf rt[gpu::pipe::kMaxTargets], depth, stencil;
    bool has_depth = false, has_stencil = false;
    gpu::Vec<Range> reads;   // textures and buffers
    gpu::Vec<Range> streams; // stream output buffers
};

struct Render {
    OpenDraws od;
    Mem arena;                // batch chunks (CPU-visible, GGTT mapped)
    uint64_t arena_head = 0;
    struct Pending {
        uint64_t start, end;
        uint32_t seqno;
    };
    gpu::Vec<Pending> pending; // in submission and arena order, entries before pending_first are done
    size_t pending_first = 0;
    Mem kernels;              // instruction heap
    gpu::RangeHeap kheap;
    gpu::Vec<Shadow*> shadows;
    uint32_t serial = 0;
    XeShader* empty_fs = nullptr; // bound when the pipe state has no fragment shader
    XeShader *rect_vs = nullptr, *rect_sample = nullptr, *rect_fetch = nullptr, *rect_const = nullptr,
             *rect_mono = nullptr;
    Mem scratch[2];               // shader scratch memory per stage (VS, PS), grown on demand
    uint32_t scratch_thread[2] = {}; // bytes per thread, a power of two
    XeQuery* query = nullptr;     // open interval
    gpu::Vec<QuerySlot> qfree;
    int8_t d16 = -1;              // D16 workaround registers as last programmed (-1 unknown)
    bool ok = false;
};

// URB partition: every VS entry is kUrbRows 512-bit rows (4 VUE slots each), fixed for all draws.
inline constexpr uint32_t kUrbRows = 8, kMaxVueSlots = 4 * kUrbRows;

// render.cc
bool render_init(Device& d);
void render_hook(Device& d);
bool render_submit(Device& d, Batch& b);     // after the open draws
bool draws_submit(Device& d);                // closes the open draws
bool render_idle(Device& d);
void cpu_write(volatile uint8_t* p, const uint8_t* s, uint32_t bytes); // in the widest accesses
bool gpu_idle(Device& d);                    // both engines idle
bool engine_order(Device& d, Engine& next);  // waits for the other engine before work on `next`

XeShader* shader_create(Device& d, const gpu::shader::Module& ir, const eu::CgOptions& o);
void shader_destroy(Device& d, XeShader* s);

// render_state.cc: full pipeline state and the draw command of one DrawSetup
// next: follows another draw into the same targets in this batch, the state they share is kept
bool emit_draw(Device& d, Batch& b, const DrawSetup& s, bool next = false);
void emit_finish(Batch& b); // ends a batch of draws
bool scratch_ready(Device& d, const DrawSetup& s);
// Stores rows of dwords at a GPU address after all earlier work; va, pitch and row are multiples of 4
// (first: the batch is empty).
bool emit_store(Batch& b, uint64_t va, uint64_t pitch, const void* data, uint32_t row, uint32_t rows, bool first = true);
inline constexpr uint32_t kSurftype1D = 0, kSurftype2D = 1, kSurftype3D = 2, kSurftypeCube = 3, kSurftypeBuffer = 4,
                          kSurftypeNull = 7;
inline constexpr float kMinPointSize = 1.0f, kMaxPointSize = 255.875f, kMaxLineWidth = 7.9921875f;

// render_fmt.cc
inline constexpr uint32_t kNoSurfaceFormat = 0xffff;
uint32_t fmt_tex(gpu::pipe::PipeFmt f);
uint32_t fmt_vtx(gpu::pipe::PipeFmt f);
bool fmt_render(gpu::pipe::PipeFmt f);
bool fmt_filter(gpu::pipe::PipeFmt f);
uint32_t fmt_uint_alias(uint32_t bytes);

// render_shadow.cc: Y-tiled colour / depth / stencil and Intel mip layout copies of linear gpu::pipe surfaces
bool depth_supported(Device& d, const gpu::pipe::Surface& zs);
Mem driver_alloc(Device& d, uint64_t bytes);
bool tex_supported(Device& d, const gpu::pipe::Texture& t);
bool has_stencil(const gpu::pipe::Surface& zs);
// Depth or stencil buffer of zs for a draw. write: the draw updates it; discard: it overwrites every texel.
bool zs_target(Device& d, const gpu::pipe::Surface& zs, ShadowKind kind, bool write, bool discard, HwSurf& out);
bool depth_clear(Device& d, const gpu::pipe::Surface& zs, const gpu::pipe::Rect& r, bool depth, float z,
                 uint8_t stencil_mask, uint8_t stencil);
bool tex_surface(Device& d, const gpu::pipe::Texture& t, HwSurf& out);
HwSurf rt_surf(const Device& d, const gpu::pipe::Surface& s); // linear view
// Colour surface for a write: its Y-tiled copy from a write that overwrites every texel (discard) until something needs
// the linear texels.
bool color_target(Device& d, const gpu::pipe::Surface& s, bool discard, HwSurf& out);
// Colour surface for a read: the Y-tiled copy while it is current
bool color_source(Device& d, const gpu::pipe::Surface& s, HwSurf& out);
// Y-tiled copy that is newer than the linear surface at vram; null if the linear texels are current
Shadow* tiled_newer(Device& d, uint64_t vram, uint32_t pitch, uint32_t bytes);
void shadows_free(Device& d, const gpu::pipe::Mem& m);                // the linear range no longer exists
void shadows_gpu_wrote(Device& d, const gpu::pipe::Mem& m);           // linear range written by the GPU
bool before_gpu_read(Device& d, const gpu::pipe::Mem& m);             // linear range read by the GPU next
bool before_gpu_write(Device& d, const gpu::pipe::Mem& m);            // ... written next (partially)
bool before_cpu_access(Device& d, const gpu::pipe::Mem& m, bool write);
bool shadows_to_linear(Device& d);                                    // every linear copy current

// render_query.cc
void query_hook(Device& d);

// render_rect.cc: internal rectangle draws
struct CopyRect {
    HwSurf dst, src;     // single-level 2D views, copied from (0, 0) to (0, 0)
    uint32_t w = 0, h = 0;
    uint8_t mask = 0xf;  // destination channels written
};
bool rect_init(Device& d);
bool rect_clear_color(Device& d, const HwSurf& dst, const gpu::pipe::Rect& r, const uint32_t c[4], uint8_t mask);
bool rect_clear_stencil(Device& d, const HwSurf& dst, const gpu::pipe::Rect& r, uint8_t mask, uint8_t v);
// Rows of packed bytes into linear memory at a GPU address; data stays valid until the call returns
bool rect_upload(Device& d, uint64_t va, uint64_t pitch, const uint8_t* data, uint32_t row, uint32_t rows);
bool rect_copies(Device& d, const CopyRect* c, uint32_t n);
bool rect_blit(Device& d, const HwSurf& dst, const gpu::pipe::Rect& dr, const HwSurf& src, const gpu::pipe::Rect& sr,
               abi::PipeFilter f, bool integer, bool mirror_x, bool mirror_y);
bool rect_mono(Device& d, const HwSurf& dst, const gpu::pipe::Rect& r, uint32_t fg, uint32_t bg, const uint8_t* bits);

// blt.cc
bool blt_copy_linear(Device& d, uint64_t dst, uint64_t src, uint64_t bytes);
struct BltSurf {
    uint64_t addr = 0; // GPU address
    uint32_t pitch = 0;
    bool tiled_y = false;
};
// Unscaled copy of w x h elements of 1 to 16 bytes between surfaces that do not overlap
bool blt_copy(Device& d, uint32_t bytes, const BltSurf& dst, uint32_t dx, uint32_t dy, const BltSurf& src, uint32_t sx,
              uint32_t sy, uint32_t w, uint32_t h);
bool blt_blit(Device& d, const gpu::pipe::Surface& ds, const gpu::pipe::Rect& dr, const gpu::pipe::Surface& ss,
              const gpu::pipe::Rect& sr);

} // namespace fb::xe
