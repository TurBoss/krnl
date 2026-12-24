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
inline uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
inline uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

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

// A command buffer: the header, then the commands, in one contiguous range
struct CmdBuf {
    enum State : uint8_t { kFree, kQueued, kSent, kDone }; // kQueued: waits for a full queue, kDone: retired out of order
    DevMem mem;
    uint64_t seq = 0;             // its fence
    uint32_t bytes = 0, start = 0; // commands; the first one the device runs, past a refused command
    uint32_t flags = 0, cid = 0;
    State state = kFree;
};

struct SvgaDev;

// SVGA3D state: command buffers, object tables and one DX context
struct Gb {
    bool dx = false, ready = false; // the device offers a DX context; it is set up
    bool cb = false, lost = false;  // command buffers carry all commands; the device stopped taking them
    uint32_t cap2 = 0, cb_max = 0;
    uint64_t cb_id = 0;
    gpu::Vec<uint32_t> devcaps;
    static constexpr uint32_t kRingSlots = 8; // below SVGA_CB_MAX_QUEUED_PER_CONTEXT (S:257)
    CmdBuf ring[kRingSlots]; // filled at open, in flight from tail on
    CmdBuf dc;             // the device queue
    uint32_t open = 0, tail = 0;
    uint64_t seq_last = 0, seq_done = 0;
    uint32_t errors = 0, error_cmd = 0, queue_full = 0; // refused commands, the last one's id; full queues met
    Mob otable[kOtCount];
    uint32_t ot_entries[kOtCount] = {};
    IdPool mobs, surfaces, dx_contexts, rt_views;
    uint32_t cid = kInvalidId;
    Mob ctx_mob, cotable[kCoCount];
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

bool cb_init(SvgaDev& d);
void cb_fini(SvgaDev& d);
// Room for a command of `words` in the open buffer, of the DX context or not; valid until the next call
uint32_t* cmd_space(SvgaDev& d, bool dx, uint32_t words);
bool cb_flush(SvgaDev& d);
bool cb_passed(SvgaDev& d, uint64_t seq);
bool cb_wait(SvgaDev& d, uint64_t seq);
bool cb_idle(SvgaDev& d);
uint64_t cb_fence(SvgaDev& d);
template <class... W> bool put3d(SvgaDev& d, bool dx, uint32_t id, W... body) {
    uint32_t* w = cmd_space(d, dx, 2u + sizeof...(body));
    if (!w) return false;
    uint32_t i = 2;
    w[0] = abi::cpu_to_le32(id), w[1] = abi::cpu_to_le32(static_cast<uint32_t>(sizeof...(body) * 4u));
    ((w[i++] = abi::cpu_to_le32(static_cast<uint32_t>(body))), ...);
    return true;
}

bool gb_probe(SvgaDev& d);
bool gb_init(SvgaDev& d);
void gb_fini(SvgaDev& d);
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
