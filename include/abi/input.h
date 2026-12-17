// HID keyboard and mouse input event ABI structures
// On /dev/kbd and /dev/mouse, kOpenExclusive (O_EXCL) reserves events for
// that open file until its last close. Other readers see an empty queue
// and a competing exclusive open returns kErrBusy. Each device is independent.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

enum class InputEvType : uint16_t {
    kSync  = 0,
    kKey   = 1, // code = scancode/keycode, value = 1 (press) / 0 (release), ascii in flags
    kRel   = 2, // code = 0 (X) / 1 (Y) / 2 (Wheel) / 3 (horizontal wheel), value = signed delta
    kBtn   = 3, // code = 0 (Left) / 1 (Right) / 2 (Middle), value = 1 (down) / 0 (up)
    kAbs   = 4, // code = 0 (X) / 1 (Y), value = position on the screen, 0..65535
};

struct InputEvent {
    uint16_t type;   // InputEvType
    uint16_t code;   // keycode / axis / button
    int32_t  value;  // press(1)/release(0) or signed relative delta
    uint8_t  ascii;  // translated ASCII char for kKey (0 if non-printable)
    uint8_t  mods;   // bit0=shift, bit1=ctrl, bit2=alt
    uint16_t pad;
};

static_assert(sizeof(InputEvent) == 12, "InputEvent ABI size");

// A SHM read from /dev/kbd at this offset returns the latest key press if it is still held.
constexpr uint64_t kKbdHeldKeyOffset = UINT64_MAX;

constexpr uint8_t kModShift = 1u << 0;
constexpr uint8_t kModCtrl  = 1u << 1;
constexpr uint8_t kModAlt   = 1u << 2;

} // namespace abi
