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
#include "drivers/qcom-adreno/queue.h"

namespace fb::adreno {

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
    // Compute (compute.cc): shaders of the ir3 code generator, dispatches through cs::emit
    gpu::pipe::Shader* shader_create(const gpu::shader::Module& m);
    void shader_destroy(gpu::pipe::Shader* s);
    bool dispatch_supported(const gpu::pipe::State& st, const gpu::pipe::Dispatch& d);
    bool dispatch(const gpu::pipe::State& st, const gpu::pipe::Dispatch& d);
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
};

} // namespace fb::adreno
