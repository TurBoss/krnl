// vrtl: the guest's screen in a window of the desktop, or without one in the middle of the display
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/wm.h"
#include "common/drm2d.h"
#include "common/shm_map.h"
#include "screen.h"

#include <vector>

namespace vrtl {

class Window : public Screen {
public:
    // With text also the text modes are shown.
    Window(abi::IoRing& ring, const char* title, bool text) : _ring(ring), _drm(ring), _page(ring), _title(title), _text(text) {}
    ~Window();

    bool shows(const Vga& vga) const override { return !_failed && (_text || vga.graphics()); }
    void frame(Machine& machine, uint64_t now) override;

private:
    bool open(uint32_t width, uint32_t height);
    void fit();
    void connect(); // to the desktop, if there is one
    void close();
    void fail();
    bool draw();
    void keys(Machine& machine);
    int32_t request(abi::WmOp op, int32_t pass_fd = -1);

    abi::IoRing& _ring;
    usr::Drm2d _drm;
    usr::SharedPage _page; // for events
    const char* _title;
    bool _text, _failed = false, _fresh = false;
    int32_t _session = -1;
    uint32_t _window = 0, _surface = 0, _width = 0, _height = 0;
    Picture _picture{};
    std::vector<uint32_t> _shown{}, _scaled{};
};

} // namespace vrtl
