// vrtl: the screen of a VGA in a window
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vga_screen.h"

#include "machine.h"

namespace vrtl {

// Key codes up to 88 are those of scan code set 1; the others have a prefix there.
void VgaScreen::keys(Machine& machine) {
    constexpr struct { uint8_t code, scan; } kExtended[] = {{96, 0x1C}, {97, 0x1D}, {98, 0x35}, {100, 0x38}, {102, 0x47}, {103, 0x48}, {104, 0x49}, {105, 0x4B},
                                                            {106, 0x4D}, {107, 0x4F}, {108, 0x50}, {109, 0x51}, {110, 0x52}, {111, 0x53}};
    constexpr uint8_t kPrefix = 0xE0, kRelease = 0x80, kPlainKeys = 88;
    _window.events([&](const abi::WmEvent& e) {
        if (e.type == static_cast<uint16_t>(abi::WmEvType::kClose)) machine.stop(Machine::Stop::kQuit);
        if (e.type != static_cast<uint16_t>(abi::WmEvType::kKey)) return;
        const uint8_t up = e.b ? 0 : kRelease;
        if (e.a > 0 && e.a <= kPlainKeys) machine.ps2().key(static_cast<uint8_t>(e.a | up));
        for (const auto& k : kExtended)
            if (e.a == k.code) machine.ps2().key(kPrefix), machine.ps2().key(k.scan | up);
    });
}

void VgaScreen::frame(Machine& machine, uint64_t now) {
    if (!shows(machine.vga())) return hide();
    if (machine.vga().render_if_changed(machine.vm(), now, _picture, !_window.shown()) && !_window.show(_picture)) return;
    keys(machine);
}

void Screens::frame(Machine& machine, uint64_t now) {
    if (!_screens[0] || !_screens[0]->shows(machine.vga())) return _screens[1]->frame(machine, now);
    _screens[1]->hide();
    _screens[0]->frame(machine, now);
}

} // namespace vrtl
