// Intel Gen6 to Gen7.5 driver: device state and interfaces of its parts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/util/range_heap.h"
#include "core/vec.h"
#include "drivers/fb_drv.h"
#include "drivers/intel-common/io.h"

namespace fb::gen6 {

inline constexpr uint32_t kPage = 4096;

struct Chip {
    uint16_t device;
    uint8_t  verx10; // 60, 70, 75
    uint8_t  gt;     // 1 to 3
    const char* name;
};

enum class Cache : uint8_t { kNone, kLlc };

// Driver memory: CPU-cached pages, normally coherent through the last level cache. The SNB ring needs explicit flushes.
struct SysMem {
    uint8_t* cpu = nullptr;
    uint32_t gtt = 0, size = 0;
    explicit operator bool() const { return size != 0; }
};

struct Device;

// Ring buffer engine. Commands take effect at the next ring_submit(); a fence is only written when somebody waits.
struct Engine {
    const char* name = "";
    Device*  d = nullptr;
    uint32_t base = 0, hws_pga = 0, reset = 0; // reset: its bit in GDRST
    bool     render = false;
    SysMem   ring, hws, empty_batch;
    uint32_t tail = 0, submitted = 0, space = 0; // bytes
    uint32_t seqno = 0;           // last fence
    bool     dirty = false;       // commands behind the last fence
    bool     stale_tlb = false;
    bool     ok = false;
};

struct Display {
    uint32_t pipe = 0, trans = 0;         // offsets of its register blocks
    uint32_t width = 0, height = 0;       // panel size
    uint32_t refresh = 0;                 // Hz
    bool     can_scale = false;
    uint32_t cursor = 0;                  // pool offset of the cursor image
    uint32_t hot_x = 0, hot_y = 0;
    bool     cursor_on = false;
};

struct Device : FbDev, intel::Io {
    const Chip* chip = nullptr;
    uint32_t pte_base = 0;                // of the GTT in BAR0
    uint64_t gtt_size = 0;
    uint32_t pool = 0;                    // GTT address of FbDev::pixels, inside the CPU aperture
    volatile uint8_t* aperture = nullptr; // CPU view of `pool`
    uint64_t stolen = 0, stolen_size = 0; // memory the firmware set aside
    gpu::RangeHeap gtt_heap;              // addresses behind the aperture
    Engine bcs;
    Display disp;
    SysMem readback;
    bool overlap = false;                 // the blitter orders overlapping copies itself
    char info[256]{};
    size_t info_len = 0;

    bool snb() const { return chip->verx10 == 60; }
    bool gen7() const { return chip->verx10 >= 70; }
    bool hsw() const { return chip->verx10 == 75; }
};

inline Device& dev(FbDev* f) { return static_cast<Device&>(*f); }

inline void wmb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

// gt.cc
bool forcewake_get(Device& d);
void clocks_init(Device& d);

// gtt.cc
bool gtt_init(Device& d, uint32_t gmch, uint32_t bdsm);
bool pool_init(Device& d, uint32_t fb_off, uint32_t fb_bytes, uint64_t aperture, uint64_t ram);
void cache_flush(const uint8_t* p, size_t n);
bool sysmem_alloc(Device& d, SysMem& m, uint32_t bytes, Cache cache = Cache::kLlc);

// ring.cc
bool engine_start(Device& d, Engine& e);
bool ring_begin(Engine& e, uint32_t dwords); // contiguous space, false when the engine is lost
void ring_emit(Engine& e, uint32_t v);
void ring_submit(Engine& e);
bool engine_idle(Engine& e);

// blt.cc
bool blt_init(Device& d);

// display.cc
bool snb_display_init(Device& d, uint32_t fb);
bool display_make_linear(Device& d, uint32_t fb);
bool display_init(Device& d);

} // namespace fb::gen6
