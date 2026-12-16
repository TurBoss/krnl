// Input events from HID reports: keyboards, pointers, touch screens and pens
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/hid_input.h"

namespace hid {
namespace {

constexpr uint32_t kNone = ~0u;

constexpr uint32_t kPointer = usage(kPageDesktop, 0x01), kMouse = usage(kPageDesktop, 0x02);
constexpr uint32_t kX = usage(kPageDesktop, 0x30), kY = usage(kPageDesktop, 0x31), kWheel = usage(kPageDesktop, 0x38);
constexpr uint32_t kPan = usage(kPageConsumer, 0x238);
constexpr uint32_t kDigitizer = usage(kPageDigitizer, 0x01), kPen = usage(kPageDigitizer, 0x02), kTouchScreen = usage(kPageDigitizer, 0x04),
                   kTouchPad = usage(kPageDigitizer, 0x05), kStylus = usage(kPageDigitizer, 0x20), kFinger = usage(kPageDigitizer, 0x22);
constexpr uint32_t kInRange = usage(kPageDigitizer, 0x32), kTip = usage(kPageDigitizer, 0x42), kBarrel = usage(kPageDigitizer, 0x44),
                   kContactId = usage(kPageDigitizer, 0x51), kContactCount = usage(kPageDigitizer, 0x54);
constexpr uint32_t kErrorRollOver = usage(kPageKeyboard, 0x01), kCapsLock = usage(kPageKeyboard, 0x39), kNumLock = usage(kPageKeyboard, 0x53);
constexpr uint32_t kFirstMod = usage(kPageKeyboard, 0xE0);

// Keyboard usages 0x00..0x94 as Set-1 scancodes, others as Linux key codes. Navigation keys have the keypad's codes.
constexpr uint8_t kKeyCode[] = {
    0,  0,  0,  0,  30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38,   // a..l
    50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44, 2,  3,    // m..z 1 2
    4,  5,  6,  7,  8,  9,  10, 11, 28, 1,  14, 15, 57, 12, 13, 26,   // 3..0 Enter Esc Backspace Tab Space - = [
    27, 43, 43, 39, 40, 41, 51, 52, 53, 58, 59, 60, 61, 62, 63, 64,   // ] \ # ; ' ` , . / Caps F1..F6
    65, 66, 67, 68, 87, 88, 99, 70, 119, 82, 71, 73, 83, 79, 81, 77,  // F7..F12 Print Scroll Pause Ins Home PgUp Del End PgDn Right
    75, 80, 72, 69, 98, 55, 74, 78, 96, 79, 80, 81, 75, 76, 77, 71,   // Left Down Up Num, keypad / * - + Enter 1..7
    72, 73, 82, 83, 86, 127, 116, 117, 183, 184, 185, 186, 187, 188, 189, 190, // 8 9 0 . <> Menu Power = F13..F20
    191, 192, 193, 194, 134, 138, 130, 132, 128, 129, 131, 137, 133, 135, 136, 113, // F21..F24, editing keys, mute
    115, 114, 0,  0,  0,  121, 0,  89, 93, 124, 92, 94, 95, 0,  0,  0,  // volume, keypad comma, international
    122, 123, 90, 91, 85,                                             // languages
};
static_assert(sizeof(kKeyCode) == 0x95);
constexpr uint8_t kModCode[8] = {29, 42, 56, 125, 97, 54, 100, 126};

// Usages 0x1E..0x38 and the keypad 0x54..0x63
constexpr char kSigns[]      = "1234567890\n\x1b\b\t -=[]\\\\;'`,./";
constexpr char kSignsShift[] = "!@#$%^&*()\n\x1b\b\t _+{}||:\"~<>?";
constexpr char kKeypad[]     = "/*-+\n1234567890.";
static_assert(sizeof(kSigns) == 0x38 - 0x1E + 2 && sizeof(kSignsShift) == sizeof(kSigns) && sizeof(kKeypad) == 0x63 - 0x54 + 2);

struct KeyOf {
    uint16_t usage, code;
};
constexpr KeyOf kConsumerKeys[] = {
    {0x30, 116}, {0x32, 142}, {0x40, 139}, {0x6F, 225}, {0x70, 224}, {0xB0, 207}, {0xB1, 119}, {0xB3, 208}, {0xB4, 168},
    {0xB5, 163}, {0xB6, 165}, {0xB7, 166}, {0xB8, 161}, {0xCD, 164}, {0xE2, 113}, {0xE9, 115}, {0xEA, 114}, {0x183, 171},
    {0x18A, 155}, {0x192, 140}, {0x194, 150}, {0x221, 217}, {0x223, 172}, {0x224, 158}, {0x225, 159}, {0x227, 173}, {0x22A, 156},
};
constexpr KeyOf kSystemKeys[] = {{0x81, 116}, {0x82, 142}, {0x83, 143}};

template <size_t N> uint16_t find_key(const KeyOf (&keys)[N], uint32_t id) {
    for (const KeyOf& k : keys) if (k.usage == id) return k.code;
    return 0;
}

uint8_t ascii_of(uint32_t id, bool shift, bool caps, bool num) {
    if (id >= 0x04 && id <= 0x1D) return static_cast<uint8_t>((shift != caps ? 'A' : 'a') + (id - 0x04));
    if (id >= 0x1E && id <= 0x38) return static_cast<uint8_t>((shift ? kSignsShift : kSigns)[id - 0x1E]);
    if (id == 0x64) return shift ? '|' : '\\';
    if (id >= 0x54 && id <= 0x63 && (id <= 0x58 || num)) return static_cast<uint8_t>(kKeypad[id - 0x54]);
    return 0;
}

bool is_key(uint32_t u) {
    return u >> 16 == kPageKeyboard || (u >> 16 == kPageConsumer && find_key(kConsumerKeys, u & 0xFFFFu)) ||
           (u >> 16 == kPageDesktop && find_key(kSystemKeys, u & 0xFFFFu));
}

// Absolute axis position on a scale of 0..65535; false outside the logical range, which means no position.
bool scale_axis(const ReportField& f, int32_t v, int32_t* out) {
    if (f.log_max <= f.log_min || v < f.log_min || v > f.log_max) return false;
    const uint32_t span = static_cast<uint32_t>(f.log_max) - static_cast<uint32_t>(f.log_min);
    const uint32_t at = static_cast<uint32_t>(v) - static_cast<uint32_t>(f.log_min);
    *out = static_cast<int32_t>(static_cast<uint64_t>(at) * 65535u / span);
    return true;
}

// Array value that selects nothing.
int32_t idle(const ReportField& f) { return f.log_max < INT32_MAX ? f.log_max + 1 : f.log_min > INT32_MIN ? f.log_min - 1 : 0; }

bool is_mouse(uint32_t application) { return application == kMouse || application == kPointer; }

} // namespace

const ReportField* Input::field_of(uint32_t value) const {
    for (const ReportField& f : map_.fields) if (value >= f.value && value - f.value < f.count) return &f;
    return nullptr;
}

// Collection of the finger or pen a field belongs to, kNone outside of touch screens and pens.
uint32_t Input::contact_collection(const ReportField& f) const {
    const uint32_t app = map_.application(f);
    if (app != kDigitizer && app != kPen && app != kTouchScreen) return kNone;
    for (uint32_t c = f.collection;; c = map_.collections[c].parent) {
        const Collection& k = map_.collections[c];
        if (k.usage == kFinger || k.usage == kStylus || k.parent == c || k.type == 1u) return c;
    }
}

bool Input::add_contact_value(const ReportField& f, uint32_t u, uint32_t value) {
    if (u != kTip && u != kInRange && u != kContactId && u != kBarrel && u != kX && u != kY) return true;
    const uint32_t col = contact_collection(f);
    Contact* c = nullptr;
    for (Contact& x : contacts_) if (x.id == f.id && x.collection == col) c = &x;
    if (!c) {
        if (!contacts_.push({f.id, col, kNone, kNone, kNone, kNone, kNone, kNone})) return false;
        c = &contacts_.back();
    }
    uint32_t& at = u == kTip ? c->tip : u == kInRange ? c->range : u == kContactId ? c->contact : u == kBarrel ? c->barrel : u == kX ? c->x : c->y;
    if (at == kNone) at = value;
    return true;
}

bool Input::init(const uint8_t* desc, size_t len) {
    *this = Input{};
    if (!map_.parse(desc, len) || !last_.resize(map_.values) || !now_.resize(map_.values)) return false;
    for (const ReportField& f : map_.fields) {
        const uint32_t app = map_.application(f);
        if (app == kTouchPad) continue; // it works as a mouse until told otherwise
        for (uint32_t n = 0; f.array && n < f.count; ++n) last_[f.value + n] = idle(f);
        const bool contact = contact_collection(f) != kNone;
        // Values beyond the listed usages repeat the last one.
        for (uint32_t n = 0; n < f.count; ++n) {
            const uint32_t u = map_.usage_at(f, n);
            if (!contact) pointer_ |= is_mouse(app) && (u == kX || u == kY);
            else if (u == kContactCount) count_value_ = f.value + n;
            else if (!f.array && !add_contact_value(f, u, f.value + n)) return false;
            keyboard_ |= u >> 16 == kPageKeyboard;
            if (f.array) break;
        }
        for (uint32_t i = 0; f.array && i < f.ranges; ++i) keyboard_ |= map_.usages[f.range_at + i].min >> 16 == kPageKeyboard;
    }
    for (size_t i = 0; i < contacts_.size();) {
        const Contact c = contacts_[i];
        if (c.tip != kNone && c.x != kNone && c.y != kNone) {
            pointer_ = true;
            ++i;
            continue;
        }
        contacts_[i] = contacts_.back();
        contacts_.pop();
    }
    bool keys = keyboard_;
    for (const UsageRange& r : map_.usages) {
        for (const KeyOf& k : kConsumerKeys) keys |= r.min <= usage(kPageConsumer, k.usage) && r.max >= usage(kPageConsumer, k.usage);
        for (const KeyOf& k : kSystemKeys) keys |= r.min <= usage(kPageDesktop, k.usage) && r.max >= usage(kPageDesktop, k.usage);
    }
    return keys || pointer_;
}

void Input::key(uint16_t code, uint8_t ascii, bool down, const EventSink& sink) {
    if (!code || !sink.push_kbd) return;
    abi::InputEvent ev{};
    ev.type  = static_cast<uint16_t>(abi::InputEvType::kKey);
    ev.code  = code;
    ev.value = down ? 1 : 0;
    ev.ascii = ascii;
    if (mod_keys_ & 0x22u) ev.mods |= abi::kModShift;
    if (mod_keys_ & 0x11u) ev.mods |= abi::kModCtrl;
    if (mod_keys_ & 0x44u) ev.mods |= abi::kModAlt;
    sink.push_kbd(sink.ctx, ev);
}

void Input::pointer_event(abi::InputEvType type, uint16_t code, int32_t value, const EventSink& sink) {
    if (!sink.push_mouse) return;
    abi::InputEvent ev{};
    ev.type  = static_cast<uint16_t>(type);
    ev.code  = code;
    ev.value = value;
    sink.push_mouse(sink.ctx, ev);
}

void Input::change(uint32_t u, bool down, const EventSink& sink) {
    const uint32_t page = u >> 16, id = u & 0xFFFFu;
    if (page == kPageButton && id) {
        pointer_event(abi::InputEvType::kBtn, static_cast<uint16_t>(id - 1u), down, sink);
    } else if (page == kPageConsumer) {
        key(find_key(kConsumerKeys, id), 0, down, sink);
    } else if (page == kPageDesktop) {
        key(find_key(kSystemKeys, id), 0, down, sink);
    } else if (u >= kFirstMod && u < kFirstMod + 8u) {
        const uint8_t bit = static_cast<uint8_t>(1u << (u - kFirstMod));
        mod_keys_ = static_cast<uint8_t>(down ? mod_keys_ | bit : mod_keys_ & ~bit);
        key(kModCode[u - kFirstMod], 0, down, sink);
    } else if (page == kPageKeyboard) {
        if (down && u == kCapsLock) caps_ = !caps_;
        if (down && u == kNumLock) num_ = !num_;
        key(id < sizeof(kKeyCode) ? kKeyCode[id] : 0, ascii_of(id, (mod_keys_ & 0x22u) != 0, caps_, num_), down, sink);
    }
}

void Input::move_to(uint32_t x, uint32_t y, const EventSink& sink) {
    const uint32_t at[2] = {x, y};
    for (uint16_t i = 0; i < 2; ++i) {
        const ReportField* f = field_of(at[i]);
        int32_t v = 0;
        if (!f || !scale_axis(*f, now_[at[i]], &v) || v == abs_[i]) continue;
        abs_[i] = v;
        pointer_event(abi::InputEvType::kAbs, i, v, sink);
    }
}

// Keys and buttons that differ from the last report.
void Input::field(const ReportField& f, const EventSink& sink) {
    const bool mouse = is_mouse(map_.application(f));
    auto wanted = [&](uint32_t u) { return is_key(u) || (mouse && u >> 16 == kPageButton); };
    if (!f.array) {
        if (f.size != 1u) return;
        for (uint32_t n = 0; n < f.count; ++n) {
            const bool was = last_[f.value + n] != 0, is = now_[f.value + n] != 0;
            const uint32_t u = was != is ? map_.usage_at(f, n) : 0;
            if (u && wanted(u)) change(u, is, sink);
        }
        return;
    }
    auto usage_of = [&](int32_t v) {
        return v < f.log_min || v > f.log_max ? 0u : map_.usage_at(f, static_cast<uint32_t>(v) - static_cast<uint32_t>(f.log_min));
    };
    int32_t* now = &now_[f.value];
    int32_t* last = &last_[f.value];
    bool overflow = false;
    for (uint32_t n = 0; n < f.count; ++n) overflow |= usage_of(now[n]) == kErrorRollOver;
    if (overflow) { // too many keys: the report does not say which
        for (uint32_t n = 0; n < f.count; ++n) now[n] = last[n];
        return;
    }
    auto only_in = [&](const int32_t* a, const int32_t* b, bool down) {
        for (uint32_t n = 0; n < f.count; ++n) {
            bool both = false;
            for (uint32_t k = 0; k < f.count && !both; ++k) both = a[n] == b[k];
            for (uint32_t k = 0; k < n && !both; ++k) both = a[n] == a[k];
            const uint32_t u = both ? 0 : usage_of(a[n]);
            if (u && wanted(u)) change(u, down, sink);
        }
    };
    only_in(last, now, false);
    only_in(now, last, true);
}

// Motion of a mouse or tablet.
void Input::motion(const ReportField& f, const EventSink& sink) {
    if (f.array || !is_mouse(map_.application(f))) return;
    for (uint32_t n = 0; n < f.count; ++n) {
        const uint32_t u = map_.usage_at(f, n);
        const int32_t v = now_[f.value + n];
        if (f.relative && v && (u == kX || u == kY || u == kWheel || u == kPan)) {
            pointer_event(abi::InputEvType::kRel, u == kX ? 0 : u == kY ? 1 : u == kWheel ? 2 : 3, v, sink);
        } else if (!f.relative && u == kX) {
            move_to(f.value + n, kNone, sink);
        } else if (!f.relative && u == kY) {
            move_to(kNone, f.value + n, sink);
        }
    }
}

// The first finger or the pen moves the pointer and holds the left button, the barrel switch is the right one.
void Input::contacts(uint8_t id, const EventSink& sink) {
    bool any = false;
    for (const Contact& c : contacts_) any |= c.id == id;
    if (!any) return;
    const ReportField* counter = count_value_ != kNone ? field_of(count_value_) : nullptr;
    const bool counted = counter && counter->id == id;
    // A frame with more fingers than a report holds goes on in reports with a count of 0.
    if (counted && now_[count_value_] > 0) pending_ = static_cast<uint32_t>(now_[count_value_]);
    for (const Contact& c : contacts_) {
        if (c.id != id) continue;
        if (counted) {
            if (!pending_) break;
            --pending_;
        }
        const bool tip = now_[c.tip] != 0;
        const int32_t who = c.contact != kNone ? now_[c.contact] : 0;
        frame_tip_ |= tip;
        frame_seen_ |= touching_ && who == touch_id_;
        if (touching_ && who == touch_id_) {
            if (tip) move_to(c.x, c.y, sink);
            else lift(sink);
        } else if (!touching_ && tip && !wait_lift_) {
            move_to(c.x, c.y, sink);
            touching_ = wait_lift_ = frame_seen_ = true;
            touch_id_ = who;
            pointer_event(abi::InputEvType::kBtn, 0, 1, sink);
        } else if (!touching_ && c.range != kNone && now_[c.range]) {
            move_to(c.x, c.y, sink);
        }
        const bool barrel = c.barrel != kNone && now_[c.barrel];
        if (c.barrel != kNone && barrel != barrel_) {
            barrel_ = barrel;
            pointer_event(abi::InputEvType::kBtn, 1, barrel, sink);
        }
    }
    if (!counted || !pending_) {
        // The finger may leave without a last report of its own.
        if (touching_ && !(counted ? frame_seen_ : frame_tip_)) lift(sink);
        if (!frame_tip_) wait_lift_ = false;
        frame_tip_ = frame_seen_ = false;
    }
}

void Input::lift(const EventSink& sink) {
    touching_ = false;
    pointer_event(abi::InputEvType::kBtn, 0, 0, sink);
}

void Input::report(const uint8_t* data, size_t len, const EventSink& sink) {
    uint8_t id = 0;
    if (map_.numbered) {
        if (!len) return;
        id = *data++;
        --len;
    }
    auto each = [&](auto&& visit) {
        for (const ReportField& f : map_.fields) if (f.id == id && map_.application(f) != kTouchPad) visit(f);
    };
    each([&](const ReportField& f) {
        for (uint32_t n = 0; n < f.count; ++n) {
            int32_t v = 0;
            // What a short report leaves out keeps its state, but nothing moves.
            if (!field_value(f, n, data, len, &v)) v = f.relative ? 0 : last_[f.value + n];
            now_[f.value + n] = v;
        }
    });
    each([&](const ReportField& f) { motion(f, sink); });
    each([&](const ReportField& f) { field(f, sink); });
    contacts(id, sink);
    each([&](const ReportField& f) {
        for (uint32_t n = 0; n < f.count; ++n) last_[f.value + n] = now_[f.value + n];
    });
}

void Input::release(const EventSink& sink) {
    for (const ReportField& f : map_.fields) {
        if (map_.application(f) == kTouchPad) continue;
        for (uint32_t n = 0; n < f.count; ++n) now_[f.value + n] = f.array ? idle(f) : 0;
        field(f, sink);
        for (uint32_t n = 0; n < f.count; ++n) last_[f.value + n] = now_[f.value + n];
    }
    if (touching_) lift(sink);
    if (barrel_) pointer_event(abi::InputEvType::kBtn, 1, 0, sink);
    barrel_ = wait_lift_ = frame_tip_ = frame_seen_ = false;
    pending_ = 0;
}

} // namespace hid
