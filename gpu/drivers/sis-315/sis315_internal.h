// SiS 315 / 315H / 315PRO: device state shared by the driver files
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"
#include "abi/ring.h"
#include "drivers/common/mode.h"
#include "drivers/common/vga_io.h"
#include "drivers/fb_drv.h"
#include "drivers/sis-315/hw.h"
#include "drivers/sis-315/mmio.h"
#include "drivers/sis-315/state.h"

namespace fb::sis315 {

constexpr uint32_t kQueueBytes = 1u << 20;     // at the top of video memory, as the vendor drivers
constexpr uint32_t kScratchBytes = 4096;       // below it: the polygon stipple texture
constexpr uint32_t kPublishAt = 64u << 10;     // unpublished bytes that start the engine
constexpr uint32_t kBurstDwords = 0x1000;      // vertex data of one burst
constexpr uint32_t kStallPolls = 20000000;     // reads of an unmoving read pointer before the engine counts as hung
constexpr uint32_t kStippleBytes = 32 * 32 * 2;

struct Sis315Dev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    vga::Io io;
    uint16_t device = 0;
    bool has_3d = false;
    uint32_t vram = 0; // bytes on the card

    // Command queue in video memory: wp published, pos written
    uint32_t qbase = 0, qsize = 0, qmask = 0, wp = 0, pos = 0, avail = 0;
    bool queue_on = false, hung = false, after_2d = false;
    uint64_t seq = 0; // last fence in the queue, 0x8b70 holds its low half
    uint64_t retired = 0, drain_from = 0; // fences known passed, the first one behind 2D work not known drained
    bool pending_2d = false;
    uint32_t en0 = 0, en1 = 0; // enables the cache clear pulses start from

    // Display
    modes::EdidInfo edid;
    uint32_t scanout = 0;

    // 3D: what the card has of the registers, the stipple texture
    Regs pipe_regs;
    bool pipe_valid = false;
    uint32_t scratch = 0;
    uint32_t stipple[32] = {};
    bool stipple_valid = false;
    uint64_t triangles = 0, bursts = 0, fills = 0, copies = 0;
};

inline Sis315Dev& dev_of(FbDev* f) { return *reinterpret_cast<Sis315Dev*>(f); }
inline const Sis315Dev& dev_of(const FbDev* f) { return *reinterpret_cast<const Sis315Dev*>(f); }

// driver.cc: the queue
bool q_room(Sis315Dev& d, uint32_t dwords);
void q_put(Sis315Dev& d, uint32_t v);
void q_even(Sis315Dev& d);
void q_reg(Sis315Dev& d, uint32_t reg, uint32_t val); // 3D register; room for it reserved
void q_publish(Sis315Dev& d);
void q_end_list(Sis315Dev& d);    // end of list and cache clear; room reserved
bool q_wait_idle(Sis315Dev& d);
void sis315_wait_idle(FbDev* self);

// sis315_3d.cc
void sis315_init_pipe(FbDev& b);

} // namespace fb::sis315
