// Ingenic JZ4780 LCD controller: timings, frame and cursor descriptors, flips, stall detection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers: JZ4780 Programming Manual chapter 5 and Linux drivers/gpu/drm/ingenic/ingenic-drm.h.

#pragma once

#include "core/vec.h"
#include "drivers/common/mode.h"

namespace fb::ingenic {

// All register accesses go through these hooks, so the host test runs the driver against a model.
struct IoHooks {
    uint32_t (*rd)(uintptr_t addr);
    void (*wr)(uintptr_t addr, uint32_t v);
};
extern IoHooks g_io;

// DMA memory of the controller, coherent or write-combined
struct DmaBuffer {
    volatile uint32_t* cpu = nullptr;
    uint32_t bus = 0;
};

inline constexpr uint32_t kCursorSize = 64;
inline constexpr uint32_t kDescriptorBytes = 2 * 8 * 4;                 // one for each foreground
inline constexpr uint32_t kCursorBytes = kCursorSize * kCursorSize * 4;
inline constexpr uint32_t kDmaBytes = 4096 + kCursorBytes;              // descriptors in the first page, then the cursor
inline constexpr uint32_t kFrameAlign = 256;                            // one burst of 64 words

class Lcdc {
public:
    // regs: mapped registers, dma: kDmaBytes of zeroed memory; false without memory
    bool init(uintptr_t regs, const DmaBuffer& dma);

    static bool mode_ok(const modes::ModeTiming& m);
    bool running() const { return _running; }
    // Needs a stopped controller and the pixel clock of the mode running. frame: physical address, pitch in bytes.
    void start(const modes::ModeTiming& m, uint32_t frame, uint32_t pitch);
    // Whatever the state it was found in; false when neither the end of the frame nor a quick stop was reported.
    bool stop();

    // The next frame comes from another address; flip_pending until the controller no longer reads the old one.
    void flip(uint32_t frame);
    bool flip_pending();
    bool flip_wait(); // a few frames at most

    // Call at intervals longer than a frame: restarts a controller that stopped fetching. True after a restart.
    bool watchdog();
    uint32_t frames() const { return _frames; } // seen, not all that were shown
    uint32_t restarts() const { return _restarts; }

    bool cursor_image(const uint32_t* argb, uint32_t hot_x, uint32_t hot_y);
    void cursor_move(int32_t x, int32_t y, bool visible);

private:
    struct Place {
        int32_t x = 0, y = 0; // of the 64x64 window
        int32_t dx = 0, dy = 0; // of the image in it
        bool visible = false;
        bool same_image(const Place& o) const { return visible == o.visible && dx == o.dx && dy == o.dy; }
    };
    uint32_t r(uint32_t reg) const { return g_io.rd(_regs + reg); }
    void w(uint32_t reg, uint32_t v) const { g_io.wr(_regs + reg, v); }
    void desc_w(uint32_t fg, uint32_t word, uint32_t v) const;
    bool wait_state(uint32_t mask, uint32_t us) const;
    bool quick_stop();
    void go();
    bool take_frame_end();
    void cursor_draw(const Place& p) const;
    void cursor_update(bool redraw);

    uintptr_t _regs = 0;
    DmaBuffer _dma;
    uint32_t _width = 0, _height = 0;
    bool _running = false, _flip = false;
    bool _frame_seen = false; // since the last watchdog call
    uint32_t _silent = 0, _frames = 0, _restarts = 0;

    gpu::Vec<uint32_t> _image; // premultiplied
    int32_t _hot_x = 0, _hot_y = 0, _x = 0, _y = 0;
    bool _cursor_wanted = false, _cursor_on = false;
    Place _shown;
};

} // namespace fb::ingenic
