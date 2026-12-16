// Input events from HID reports: keyboards, pointers, touch screens and pens
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/hid_report.h"
#include "drivers/hid_drv.h"

namespace hid {

// Decodes the Input reports of one HID interface.
class Input {
public:
    // False if the descriptor is malformed or holds nothing that makes events.
    bool init(const uint8_t* desc, size_t len);
    // One whole report, with its ID byte if the descriptor uses them.
    void report(const uint8_t* data, size_t len, const EventSink& sink);
    // Lets go of everything still held, for a device that went away.
    void release(const EventSink& sink);

    bool keyboard() const { return keyboard_; }
    bool pointer() const { return pointer_; }
    const ReportMap& map() const { return map_; }

private:
    // One finger or pen: value indices, ~0 where the device has none.
    struct Contact {
        uint8_t  id;                            // report ID
        uint32_t collection;
        uint32_t tip, range, contact, barrel, x, y;
    };

    bool add_contact_value(const ReportField& f, uint32_t usage, uint32_t value);
    uint32_t contact_collection(const ReportField& f) const;
    void motion(const ReportField& f, const EventSink& sink);
    void field(const ReportField& f, const EventSink& sink);
    void contacts(uint8_t id, const EventSink& sink);
    void lift(const EventSink& sink);
    void change(uint32_t usage, bool down, const EventSink& sink);
    void key(uint16_t code, uint8_t ascii, bool down, const EventSink& sink);
    void pointer_event(abi::InputEvType type, uint16_t code, int32_t value, const EventSink& sink);
    void move_to(uint32_t x, uint32_t y, const EventSink& sink);
    const ReportField* field_of(uint32_t value) const;

    ReportMap          map_;
    usr::Vec<int32_t>  last_, now_;             // values of all fields
    usr::Vec<Contact>  contacts_;
    uint32_t count_value_ = ~0u;                // Contact Count
    uint32_t pending_ = 0;                      // contacts of the current frame still to come
    bool     touching_ = false, barrel_ = false;
    bool     frame_tip_ = false, frame_seen_ = false; // the current frame has a touch, has the one followed
    bool     wait_lift_ = false;                // all fingers have to leave before the next touch counts
    int32_t  touch_id_ = 0;
    int32_t  abs_[2] = {-1, -1};
    uint8_t  mod_keys_ = 0;                     // Left Control .. Right GUI
    bool     caps_ = false, num_ = true;
    bool     keyboard_ = false, pointer_ = false;
};

} // namespace hid
