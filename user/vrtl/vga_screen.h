// vrtl: the screen of a VGA in a window
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "screen.h"
#include "window.h"

namespace vrtl {

class VgaScreen : public Screen {
public:
    // With text also the text modes are shown.
    VgaScreen(abi::IoRing& ring, const char* title, bool text) : _window(ring, title), _text(text) {}

    bool shows(const Vga& vga) const override { return !_window.failed() && (_text || vga.graphics()); }
    void frame(Machine& machine, uint64_t now) override;
    void hide() override {
        if (_window.shown()) _window.hide();
    }

private:
    void keys(Machine& machine);
    bool show(Machine& machine, bool changed);

    Window _window;
    bool _text;
    Picture _picture{}, _with_pointer{};
    int32_t _pointer[2] = {-1, -1}; // where it is drawn
    uint32_t _buttons = 0;
};

} // namespace vrtl
