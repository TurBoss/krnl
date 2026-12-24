// NVIDIA GeForce FX (NV30, Rankine) to GeForce 7 (NV40, Curie) driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/common/mode.h"
#include "drivers/fb_drv.h"
#include "drivers/nv-common/bios.h"
#include "drivers/nv-curie/curie_regs.h"

namespace fb::vga { struct Io; }

namespace fb::curie {

struct CurieDev : nv::Gpu {
    abi::IoRing* ring = nullptr;
    uint32_t vram = 0;       // bytes of video memory
    uint32_t usable = 0;     // CPU visible bytes below the driver areas
    uint32_t push_off = 0;   // push buffer, below the instance memory
    uint32_t cursor_off = 0; // 64x64 ARGB, premultiplied
    uint32_t tile_regions = 0;
    // Push buffer state as the X driver keeps it, in words
    uint32_t put = 0, cur = 0, free = 0;
    bool dead = false; // the engine locked up and did not recover
    nv04::State2d s2d;
    uint32_t fence_seq = 0; // last REF_CNT value queued
    // Display: head A drives the output the monitor answered on
    nv::Bios bios;
    gpu::Vec<nv::DcbOutput> outs;
    int outp = -1; // index into outs
    gpu::Vec<uint8_t> edid;
    modes::EdidInfo edid_info;
    modes::ModeTiming native; // panel timing of a digital output
    uint32_t scan_off = 0;
    uint32_t pci_device = 0;
    uint32_t fp_control = 0;     // FP_TG_CONTROL of the mode, while the scripts run
    uint32_t min_front_porch = 0; // least FP CRTC to sync start gap of the VBIOS
    uint8_t cr52_boot = 0;
    uint32_t cursor_hot_x = 0, cursor_hot_y = 0;
    bool cursor_ready = false, cursor_on = false;
    uint64_t kicks = 0, words = 0, fills = 0, blits = 0, lockups = 0;
};

extern CurieDev g_curie;

inline CurieDev* dev_of(FbDev* self) { return reinterpret_cast<CurieDev*>(self); }
inline uint32_t rd(const CurieDev* d, uint32_t off) { return d->mmio.rd(off); }
inline void wr(CurieDev* d, uint32_t off, uint32_t v) { d->mmio.wr(off, v); }
inline bool is_nv40(const CurieDev* d) { return d->chipset >= 0x40; }
// nv44_gr_class(): the NV44 kind of 3D engine and memory controller
inline bool is_nv44(const CurieDev* d) { return (d->chipset & 0xf0) == 0x60 || (d->chipset >= 0x40 && !(0x0aafu & 1u << (d->chipset & 0xf))); }
inline bool is_igp(const CurieDev* d) { return d->chipset == 0x4c || d->chipset == 0x4e || (d->chipset & 0xf0) == 0x60; }
void sleep_ms(CurieDev* d, uint32_t ms);
uint64_t now_us(CurieDev* d);
void lockup(CurieDev* d, const char* where);
uint64_t vram_usable(const CurieDev* d);

bool open_card(CurieDev* d);

// Channel 0 of the push buffer for nv04_chan.h (driver.cc)
uint32_t ring_get(CurieDev* d);
void ring_put(CurieDev* d, uint32_t words);
void ring_word(CurieDev* d, uint32_t v);
uint32_t ring_words(const CurieDev* d);
bool engine_idle(CurieDev* d);
void curie_wait_idle(FbDev* self);

// Display (display.cc)
vga::Io vga_of(CurieDev* d);
bool display_init(CurieDev* d);

} // namespace fb::curie
