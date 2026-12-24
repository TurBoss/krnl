// VMware SVGA II driver state, register access and the command FIFO
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/util/wait.h"
#include "core/vec.h"
#include "drivers/fb_drv.h"
#include "drivers/vmware-svga/svga_io.h"
#include "drivers/vmware-svga/svga_regs.h"

namespace fb::svga {

constexpr uint32_t kTimeoutUs = 2000000;

// A screen depth of FbDev and how the device shows it: bits per pixel, SVGA_REG_DEPTH and the colour masks
struct DepthMode {
    uint32_t depth, bpp, svga_depth, red, green, blue;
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

} // namespace fb::svga
