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
    Window(abi::IoRing& ring, const char* title, bool text) : ring_(ring), drm_(ring), page_(ring), title_(title), text_(text) {}
    ~Window();

    bool shows(const Vga& vga) const override { return !failed_ && (text_ || vga.graphics()); }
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

    abi::IoRing& ring_;
    usr::Drm2d drm_;
    usr::SharedPage page_; // for events
    const char* title_;
    bool text_, failed_ = false, fresh_ = false;
    int32_t session_ = -1;
    uint32_t window_ = 0, surface_ = 0, width_ = 0, height_ = 0;
    Picture picture_{};
    std::vector<uint32_t> shown_{}, scaled_{};
};

} // namespace vrtl
