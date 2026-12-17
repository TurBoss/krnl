// HID keyboard and mouse driver interface and probe declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "abi/input.h"
#include "abi/pci.h"
#include "common/pci_client.h"
#include "common/ring_client.h"

namespace hid {

struct EventSink {
    void (*push_kbd)(void* ctx, const abi::InputEvent& ev) = nullptr;
    void (*push_mouse)(void* ctx, const abi::InputEvent& ev) = nullptr;
    void* ctx = nullptr;
};

struct HidDev {
    const char* name = nullptr;
    bool hw_present = false;
    uint32_t kbd_irq = 0;
    uint32_t mouse_irq = 0;
    uint32_t poll_ms = 0; // longest wait between two looks at hardware that does not announce its input, 0 = none needed
    // A futex word that changes with new input; arm() returns the value to wait for, before the last look.
    const uint32_t* event = nullptr;
    uint32_t (*arm)(HidDev* self) = nullptr;

    void (*poll_hw)(HidDev* self, abi::IoRing& ring, const EventSink& sink) = nullptr;
    void (*feed_scancode)(HidDev* self, uint8_t sc, const EventSink& sink) = nullptr;
    void (*feed_mouse_byte)(HidDev* self, uint8_t b, const EventSink& sink) = nullptr;
};

HidDev* probe_ps2(abi::IoRing& ring);
HidDev* probe_hid_ipc(abi::IoRing& ring);
HidDev* probe_virtio_input_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
HidDev* probe_hid(abi::IoRing& ring);

} // namespace hid
