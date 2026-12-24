// Linear access to colour buffers in the driver's layout (FbDev::color_layout)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "gpu-srv/draw2d.h"

namespace gpusrv {

// As the pipe draws to it and copies it
inline gpu::pipe::Surface color_surface(const fb::ColorSurf& c) {
    gpu::pipe::Surface s;
    s.mem = {c.vram_off, c.bytes};
    s.width = c.width, s.height = c.height, s.pitch = c.pitch, s.fmt = c.fmt, s.tiling = c.tiling;
    return s;
}

// Width in pixels of bpp bytes of the tiles in which the driver's CPU views are in place (FbDev::view_tile_w); 0: no
// tiles, or a tile is not a whole, even number of pixels and accesses are not cut (2x2 quads stay whole)
inline uint32_t view_tile_px(const fb::FbDev* dev, uint32_t bpp) {
    if (!dev->view_tile_w || !dev->view_tile_h || (dev->view_tile_h & 1) || !bpp || dev->view_tile_w % bpp) return 0;
    const uint32_t w = dev->view_tile_w / bpp;
    return w & 1 ? 0 : w;
}

// f(piece) for the parts of r inside one tile of each width in w[0, n) pixels and FbDev::view_tile_h rows, row of tiles
// after row of tiles, only those r touches; r at once without widths. False as soon as f is.
template <class F> bool view_pieces(const fb::FbDev* dev, const gpu::pipe::Rect& r, const uint32_t* w, uint32_t n, F f) {
    if (!n || !r.w || !r.h) return f(r);
    const uint32_t th = dev->view_tile_h, x1 = r.x + r.w, y1 = r.y + r.h;
    for (uint32_t y = r.y, ye; y < y1; y = ye) {
        ye = y1 - y > th - y % th ? y + (th - y % th) : y1;
        for (uint32_t x = r.x, xe; x < x1; x = xe) {
            xe = x1;
            for (uint32_t k = 0; k < n; ++k)
                if (x1 - x > w[k] - x % w[k] && x + (w[k] - x % w[k]) < xe) xe = x + (w[k] - x % w[k]);
            if (!f(gpu::pipe::Rect{x, y, xe - x, ye - y})) return false;
        }
    }
    return true;
}

// The same for a tiled colour buffer s
template <class F> bool color_pieces(const fb::FbDev* dev, const fb::ColorSurf& s, const gpu::pipe::Rect& r, F f) {
    const uint32_t w = s.tiling ? view_tile_px(dev, gpu::pipe::fmt_info(s.fmt).bytes) : 0;
    return view_pieces(dev, r, &w, w ? 1u : 0u, f);
}

// Linear rows of a rectangle for the CPU: the driver's view, else a copy that the GPU makes in video memory. One at a time.
class ColorView {
    fb::FbDev* dev_ = nullptr; // open
    fb::ColorSurf s_, copy_;   // copy_.bytes: no view of the driver
    gpu::pipe::Rect r_;
    fb::CpuRows rows_;

    bool blit(bool back) {
        const gpu::pipe::Rect all{0, 0, r_.w, r_.h};
        const gpu::pipe::Surface s = color_surface(s_), c = color_surface(copy_);
        return dev_->pipe_blit && (back ? dev_->pipe_blit(dev_, s, r_, c, all, abi::PipeFilter::kNearest, false, false)
                                        : dev_->pipe_blit(dev_, c, all, s, r_, abi::PipeFilter::kNearest, false, false));
    }
    void drop() {
        if (dev_->hw_wait_idle && !dev_->hw_lost) dev_->hw_wait_idle(dev_);
        if (dev_->hw_vram_free) dev_->hw_vram_free(dev_, copy_.vram_off, copy_.bytes);
        vram_free(copy_.vram_off, copy_.bytes);
        copy_.bytes = 0;
    }

public:
    ColorView() = default;
    ColorView(const ColorView&) = delete;
    ColorView& operator=(const ColorView&) = delete;
    ~ColorView() { (void)close(false); }

    // r lies inside s. Without keep the caller writes all of it.
    bool open(fb::FbDev* dev, const fb::ColorSurf& s, const gpu::pipe::Rect& r, bool keep) {
        dev_ = dev, s_ = s, r_ = r;
        if (dev->color_cpu_begin(dev, s_, r_, keep, rows_)) return true;
        const uint32_t unit = dev->pipe_2d_pitch > 256 ? dev->pipe_2d_pitch : 256;
        copy_ = {};
        copy_.fmt = s.fmt, copy_.width = r.w, copy_.height = r.h;
        copy_.pitch = (r.w * gpu::pipe::fmt_info(s.fmt).bytes + unit - 1) / unit * unit;
        const uint64_t bytes = uint64_t{copy_.pitch} * r.h;
        if (!vram_alloc(dev, bytes, copy_.vram_off)) return dev_ = nullptr, false;
        copy_.bytes = bytes;
        bool ok = !keep || (!dev->hw_lost && blit(false));
        if (dev->hw_wait_idle && !dev->hw_lost) dev->hw_wait_idle(dev);
        ok &= !keep || !dev->hw_lost; // also when the wait lost it
        if (!ok) return drop(), dev_ = nullptr, false;
        rows_ = {reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(dev->pixels)) + copy_.vram_off, copy_.pitch};
        return true;
    }
    // False: what the CPU wrote did not get into the buffer.
    bool close(bool written) {
        if (!dev_) return !written;
        bool ok = true;
        if (!copy_.bytes) {
            dev_->color_cpu_end(dev_, s_, r_, written);
        } else {
            if (written && dev_->pipe_cpu_wrote) dev_->pipe_cpu_wrote(dev_, copy_.vram_off, copy_.bytes);
            ok = !written || (!dev_->hw_lost && blit(true));
            drop();
        }
        dev_ = nullptr;
        return ok;
    }
    uint32_t pitch() const { return rows_.pitch; }
    uint8_t* at() const { return rows_.at; } // the first pixel of r
    // Where pixel (0, 0) of the whole buffer would be; only r may be accessed
    uint8_t* origin() const {
        const uint64_t skip = uint64_t{r_.y} * rows_.pitch + uint64_t{r_.x} * gpu::pipe::fmt_info(s_.fmt).bytes;
        return reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(rows_.at) - static_cast<uintptr_t>(skip));
    }
};

} // namespace gpusrv
