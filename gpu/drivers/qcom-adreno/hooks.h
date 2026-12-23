// Adreno 7xx: gpu-srv hooks for memory, synchronization, uploads, clears and blits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "core/pipe.h"
#include "drivers/fb_drv.h"
#include "drivers/qcom-adreno/gpu.h"
#include "drivers/qcom-adreno/layout.h"
#include "drivers/qcom-adreno/mem.h"
#include "drivers/qcom-adreno/draw.h"
#include "drivers/qcom-adreno/ir3_cg.h"
#include "drivers/qcom-adreno/queue.h"
#include "drivers/qcom-adreno/rt.h"
#include "drivers/qcom-adreno/surf.h"

namespace fb::adreno {

// A surface of gpu-srv as a render or 2D engine target: driver layouts through surf, linear rows as they are
struct Target {
    surf::Planes planes;
    layout::Layout linear;
    rt::Surface rt;
};
bool target_of(const gpu::pipe::Surface& s, bool stencil_plane, Target& t);

// The driver's gpu::pipe::Shader: compiled code in executable memory of the gpu-srv window
struct HwShader {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    ir3::Compiled code;
    uint64_t off = 0, size = 0;
};
inline HwShader* hw(gpu::pipe::Shader* s) { return reinterpret_cast<HwShader*>(s); }

class Driver {
public:
    static constexpr uint32_t kIdleTimeoutUs = 2000000;
    static constexpr uint32_t kStagingPitchAlign = 128; // A2D sources

    // g must be started; [vram_pa, vram_pa + vram_bytes) is the display memory FbDev::pixels maps
    bool init(Gpu& g, const ChipInfo& chip, const Platform& p, uint64_t vram_pa, uint64_t vram_bytes, uint64_t reach);
    void release();
    // Assigns the hooks of this file and points them at this driver
    void hook(FbDev& d);

    bool write(uint64_t off, const void* data, uint32_t bytes);
    bool copy(uint64_t dst, uint64_t src, uint64_t bytes);
    uint64_t tex_size(const gpu::pipe::Texture& t) const;
    bool tex_write(const gpu::pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                   uint32_t h, const void* data);
    bool tex_read(const gpu::pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                  uint32_t h, void* data);
    // GPU copy between an image region and packed rows at GPU memory offset off; false leaves both alone
    bool tex_copy(const gpu::pipe::Texture& t, uint32_t level, uint32_t layer, const gpu::pipe::Rect& r,
                  uint32_t aspect, uint64_t off, uint32_t pitch, bool to_mem);
    bool clear(const gpu::pipe::State& st, const gpu::pipe::Clear& c);
    // Shaders of the ir3 code generator (compute.cc) and dispatches through cs::emit
    gpu::pipe::Shader* shader_create(const gpu::shader::Module& m);
    void shader_destroy(gpu::pipe::Shader* s);
    bool dispatch_supported(const gpu::pipe::State& st, const gpu::pipe::Dispatch& d);
    bool dispatch(const gpu::pipe::State& st, const gpu::pipe::Dispatch& d);
    // The constant upload of a compiled shader: `in` with the stage's constant and storage buffers added
    bool stage_consts(const ir3::Compiled& c, const gpu::pipe::State& st, uint32_t stage, ir3::ConstInputs in,
                      gpu::Vec<uint32_t>& out);
    // Draws (render.cc)
    void caps(abi::PipeCaps& c) const;
    bool draw_supported(const gpu::pipe::State& st, const gpu::pipe::Draw& d);
    bool draw(const gpu::pipe::State& st, const gpu::pipe::Draw& d);

    // Rendering (render.cc): the direct pass of the bound targets stays open across draws until another operation
    bool begin_pass(const gpu::pipe::State& st, gfx::Targets& t);
    void end_pass();
    bool pass_open() const { return pass_open_; }
    // Texture and sampler descriptors of units [0, units) of a stage into scratch memory, border colours appended
    // to border (entries of border::kEntryBytes)
    bool stage_textures(const gpu::pipe::State& st, uint32_t stage, uint32_t units, draw::Stage& out,
                        usr::Vec<uint8_t>& border);
    // Primitive, indices, instances and the current attribute values of a draw; primitives the hardware lacks
    // (line loops, quads, quad strips, polygons) are converted into an index list in scratch memory
    bool geometry(const gpu::pipe::State& st, const gpu::pipe::Draw& d, draw::Inputs& in);
    bool blit(const gpu::pipe::Surface& dst, const gpu::pipe::Surface& src, const gpu::pipe::Blit& b);
    bool wait_idle();

    Queue& queue() { return q_; }
    mem::Space& space() { return space_; }
    Context& context() { return ctx_; }
    const char* reason = nullptr; // why the last operation failed

private:
    bool fail(const char* why) { return reason = why, false; }
    bool undo(size_t mark, const char* why) { return q_.rollback(mark), fail(why); }
    // CPU address of [off, off + bytes) of the display or system memory
    const uint8_t* cpu_of(uint64_t off, uint64_t bytes) const;
    bool copy_from(uint64_t dst_iova, uint64_t src_iova, uint64_t bytes);
    bool staging(abi::PipeFmt f, uint32_t w, uint32_t h, layout::Layout& l, uint64_t& iova, uint8_t*& cpu);
    // Rows of the region in mem: the texture's copy format unless mem_fmt is given; mask: channels written
    struct Rows {
        uint64_t iova = 0;
        const layout::Layout* layout = nullptr;
        abi::PipeFmt mem_fmt = abi::PipeFmt::kNone;
        uint32_t mask = 0xf;
        bool zero_first = false; // clear the rows before a masked copy into them
    };
    bool texel_copy(const gpu::pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                    uint32_t h, bool to_tex, const Rows& rows, bool stencil_plane);

    Gpu* gpu_ = nullptr;
    const ChipInfo* chip_ = nullptr;
    FbDev* dev_ = nullptr;
    Context ctx_;
    mem::Space space_;
    Queue q_;
    bool ready_ = false;
    // Targets of the open pass
    struct PassKey {
        abi::PipeFmt fmt = abi::PipeFmt::kNone;
        uint64_t vram = 0;
        uint32_t level = 0, layer = 0, layers = 0;
        bool operator==(const PassKey&) const = default;
    };
    PassKey pass_[rt::kMaxColor + 2];
    uint32_t pass_samples_ = 0;
    bool pass_open_ = false;
};

} // namespace fb::adreno
