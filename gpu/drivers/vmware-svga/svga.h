// VMware SVGA II driver state, register access and the command FIFO
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/util/wait.h"
#include "core/vec.h"
#include "drivers/fb_drv.h"
#include "drivers/vmware-svga/svga_io.h"
#include "drivers/vmware-svga/svga3d_regs.h"
#include "drivers/vmware-svga/svga_regs.h"

namespace fb::svga {

constexpr uint32_t kTimeoutUs = 2000000;

// A screen depth of FbDev and how the device shows it: bits per pixel, SVGA_REG_DEPTH and the colour masks
struct DepthMode {
    uint32_t depth, bpp, svga_depth, red, green, blue;
};

// A guest-backed memory object: its pages and the page table the device walks
struct Mob {
    uint32_t id = kInvalidId, depth = 0;
    uint64_t root = 0; // page number of the only data page or of the top table page
    DevMem data, pt;
};

// Ids of one kind of object, below the size of its table
struct IdPool {
    gpu::Vec<uint8_t> used;
    uint32_t limit = 0, hint = 0;
    uint32_t take();
    void give(uint32_t id);
};

struct GbSurface {
    uint32_t sid = kInvalidId, fmt = 0, w = 0, h = 0, cpp = 0; // cpp: bytes per pixel, rows are w * cpp bytes
    Mob mob;
};

// SVGA3D state: command buffers, object tables and one DX context
struct Gb {
    bool dx = false, ready = false; // the device offers a DX context; it is set up
    uint32_t cap2 = 0, cb_max = 0, cb_status = 0, cb_error = 0;
    uint64_t cb_id = 0;
    gpu::Vec<uint32_t> devcaps;
    DevMem cb;              // header, then the commands
    gpu::Vec<uint32_t> cmd; // commands being built
    Mob otable[kOtCount];
    uint32_t ot_entries[kOtCount] = {};
    IdPool mobs, surfaces, dx_contexts, rt_views;
    uint32_t cid = kInvalidId;
    Mob ctx_mob, cotable[kCoCount];

    template <class... W> void put(uint32_t id, W... body) {
        cmd.push(id), cmd.push(static_cast<uint32_t>(sizeof...(body) * 4u));
        (cmd.push(static_cast<uint32_t>(body)), ...);
    }
};

struct SvgaDev {
    FbDev base;
    Sys sys;
    uint16_t port = 0;
    volatile uint32_t* fifo = nullptr;
    uint32_t fifo_bytes = 0, fifo_min = 0, next = 0; // next: our copy of SVGA_FIFO_NEXT_CMD
    uintptr_t vram = 0;
    uint64_t vram_size = 0;
    uint32_t caps = 0, fifo_caps = 0, max_w = 0, max_h = 0;
    bool lost = false; // the device stopped taking commands
    bool rects_ok = false; // rect commands arrive at the current mode
    uint64_t probe_after_us = 0;
    uint32_t rects = 0; // rect commands sent
    gpu::Vec<uint32_t> cmd;            // the command being built
    uint64_t fence_seq = 0, fence_done = 0;
    gpu::Vec<uint32_t> cursor;         // last shape, 64x64 ARGB, to define again at another depth
    uint32_t cursor_hx = 0, cursor_hy = 0;
    Gb gb;

    uint32_t rd(uint32_t reg) const {
        port_out32(port + kIndexPort, reg);
        return port_in32(port + kValuePort);
    }
    void wr(uint32_t reg, uint32_t v) const {
        port_out32(port + kIndexPort, reg);
        port_out32(port + kValuePort, v);
    }
    uint32_t fifo_rd(uint32_t i) const { return abi::le32_to_cpu(fifo[i]); }
    void fifo_wr(uint32_t i, uint32_t v) const { fifo[i] = abi::cpu_to_le32(v); }
    bool fifo_has(uint32_t reg) const { return reg * 4u < fifo_min; }
    template <class Cond> bool wait_for(Cond&& cond) const { return gpu::wait_for(sys, cond, kTimeoutUs); }

    // Starts a command; words follow with put(), fifo_commit() hands it to the device
    void begin(uint32_t id) { cmd.clear(), cmd.push(id); }
    void put(uint32_t w) { cmd.push(w); }
};

inline SvgaDev& dev(FbDev* self) { return *reinterpret_cast<SvgaDev*>(self); }

bool fifo_init(SvgaDev& d);
bool fifo_commit(SvgaDev& d);
void fifo_ping(SvgaDev& d, uint32_t reason);
bool sync_idle(SvgaDev& d);

bool gb_probe(SvgaDev& d);
bool gb_init(SvgaDev& d);
void gb_fini(SvgaDev& d);
bool gb_submit(SvgaDev& d, bool in_context);
bool mob_create(SvgaDev& d, uint32_t bytes, Mob& m);
void mob_destroy(SvgaDev& d, Mob& m);
bool surface_create(SvgaDev& d, uint32_t fmt, uint32_t w, uint32_t h, uint32_t flags, GbSurface& s);
void surface_destroy(SvgaDev& d, GbSurface& s);
bool surface_update(SvgaDev& d, const GbSurface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
bool surface_readback(SvgaDev& d, const GbSurface& s);
uint32_t rt_view_create(SvgaDev& d, const GbSurface& s);
void rt_view_destroy(SvgaDev& d, uint32_t view);
bool rt_view_clear(SvgaDev& d, uint32_t view, const float rgba[4]);

} // namespace fb::svga
