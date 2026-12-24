// CPU fallback for pipelines mixing BAR offsets and shared system pages.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "core/mem.h"
#include "drivers/fb_drv.h"

namespace fb {

// Optional stages retain cached bindings until the next draw using that stage.
inline bool active_graphics_stage(const gpu::pipe::State& st, uint32_t stage) {
    namespace P = gpu::pipe;
    if (stage == P::kStageGs) return st.gs_ir || st.gs;
    if (stage == P::kStageTcs || stage == P::kStageTes) return st.tes_ir || st.tes;
    return stage < P::kGfxStages;
}

// Keep cached bindings in GPU coordinates. Convert a temporary copy only
// when the software renderer cannot use a single linear aperture.
struct HostBindings {
    gpu::pipe::State* copy = nullptr;
    HostBindings() = default;
    HostBindings(const HostBindings&) = delete;
    HostBindings& operator=(const HostBindings&) = delete;
    ~HostBindings() { gpu::destroy(copy); }

    bool resolve(const FbDev& dev, const gpu::pipe::State& st, gpu::pipe::Dispatch* dispatch = nullptr) {
        return translate(dev, st, dispatch, false);
    }

    bool resolve_geometry(const FbDev& dev, const gpu::pipe::State& st) {
        return translate(dev, st, nullptr, true);
    }

    // out becomes st in CPU addresses, also without system memory in use
    static bool resolve_into(const FbDev& dev, const gpu::pipe::State& st, gpu::pipe::State& out, gpu::pipe::Dispatch* dispatch = nullptr) {
        out = st;
        return address_all(dev, st, &out, dispatch, false);
    }

private:
    bool translate(const FbDev& dev, const gpu::pipe::State& st, gpu::pipe::Dispatch* dispatch, bool geometry) {
        if (!dev.hw_sys_cpu || !dev.sys_used) return true;
        copy = gpu::make<gpu::pipe::State>();
        if (!copy) return false;
        *copy = st;
        return address_all(dev, st, copy, dispatch, geometry);
    }

    static bool address_all(const FbDev& dev, const gpu::pipe::State& st, gpu::pipe::State* copy, gpu::pipe::Dispatch* dispatch, bool geometry) {
        namespace P = gpu::pipe;
        auto address = [&](P::Mem& m) {
            if (!m.size) return true;
            if (m.vram < dev.vram_bytes && m.size <= dev.vram_bytes - m.vram)
                m.vram += reinterpret_cast<uintptr_t>(dev.pixels);
            else if (auto* p = dev.hw_sys_cpu ? dev.hw_sys_cpu(&dev, m.vram, m.size) : nullptr)
                m.vram = reinterpret_cast<uintptr_t>(p);
            else return false;
            return true;
        };
        for (uint32_t s = 0; s < P::kStages; ++s) {
            if (dispatch ? s != P::kStageCs : !active_graphics_stage(st, s)) continue;
            if (geometry && s == 1) continue; // fragment resources stay on the GPU
            for (auto& c : copy->cb[s]) if (!c.cpu && !address(c.mem)) return false;
            for (auto& t : copy->tex[s]) if (!address(t.tex.mem)) return false;
            if (dispatch) continue;
            for (auto& m : copy->gfx_sbuf[s]) if (!address(m)) return false;
            for (auto& im : copy->gfx_img[s]) if (!address(im.tex.mem)) return false;
        }
        if (dispatch) {
            for (auto& m : copy->sbuf) if (!address(m)) return false;
            for (auto& im : copy->img) if (!address(im.tex.mem)) return false;
            return address(dispatch->indirect);
        }
        for (auto& vb : copy->vb) if (!address(vb.mem)) return false;
        for (uint32_t i = 0; i < st.so.nbuf; ++i) if (!address(copy->so.buf[i].mem)) return false;
        if (!address(copy->ib.mem) || !address(copy->edge.mem)) return false;
        if (geometry) return true; // only target dimensions and layout are needed
        for (uint32_t i = 0; i < st.ncolor; ++i) if (!address(copy->color[i].mem)) return false;
        return address(copy->zs.mem) && address(copy->stencil.mem);
    }
};

} // namespace fb
