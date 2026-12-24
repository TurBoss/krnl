// vrtl: the BIOS: keyboard
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bios_data.h"
#include "dos.h"

namespace vrtl {

using namespace hw;

namespace {

// Characters of the keys with and without shift, by scan code
constexpr char kPlain[] = "\0\0331234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
constexpr char kShifted[] = "\0\033!@#$%^&*()_+\b\0QWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
constexpr uint8_t kScanCtrl = 0x1D, kScanShift = 0x2A, kScanRight = 0x36, kScanAlt = 0x38, kScanCaps = 0x3A, kScanF1 = 0x3B, kExtended = 0xE0;

} // namespace

void Bios::push_key(uint16_t code) {
    const uint16_t tail = bda<uint16_t>(kTail);
    uint16_t next = static_cast<uint16_t>(tail + 2u);
    if (next >= bda<uint16_t>(kKeysStop)) next = bda<uint16_t>(kKeysStart);
    if (next == bda<uint16_t>(kHead)) return; // full
    set_bda(tail, code);
    set_bda(kTail, next);
}

bool Bios::key(bool take, uint16_t& code) {
    const uint16_t head = bda<uint16_t>(kHead);
    if (head == bda<uint16_t>(kTail)) return false;
    code = bda<uint16_t>(head);
    if (take) set_bda(kHead, static_cast<uint16_t>(head + 2u < bda<uint16_t>(kKeysStop) ? head + 2u : bda<uint16_t>(kKeysStart)));
    return true;
}

void Bios::keyboard_irq() {
    uint8_t scan = 0;
    _machine->ps2().io(kPs2Data, true, scan);
    if (scan == kExtended) return; // the keys behind it have the codes of the number pad
    const uint8_t make = scan & 0x7Fu;
    uint8_t shift = bda<uint8_t>(kShift);
    const uint8_t bit = make == kScanShift ? kLeft : make == kScanRight ? kRight : make == kScanCtrl ? kCtrl : make == kScanAlt ? kAlt : 0;
    if (bit) shift = static_cast<uint8_t>(scan & 0x80u ? shift & ~bit : shift | bit);
    if (scan == kScanCaps) shift ^= kCaps;
    set_bda(kShift, shift);
    if (bit || scan & 0x80u || make == kScanCaps) return;
    uint8_t code = make, c = 0;
    const bool shifted = shift & (kLeft | kRight);
    if (make >= kScanF1 && make < kScanF1 + 10) {
        code = static_cast<uint8_t>(shift & kAlt ? make + 0x2D : shift & kCtrl ? make + 0x23 : shifted ? make + 0x19 : make);
    } else if (make < sizeof(kPlain) - 1u) {
        c = static_cast<uint8_t>((shifted ? kShifted : kPlain)[make]);
        if (shift & kCaps && ((c | 0x20) >= 'a' && (c | 0x20) <= 'z')) c ^= 0x20;
        if (make == 0x0F && shifted) c = 0; // back tab
        if (shift & kAlt) {
            if (make >= 0x02 && make <= 0x0D) code = static_cast<uint8_t>(make + 0x76);
            c = 0;
        } else if (shift & kCtrl) {
            const uint8_t letter = c | 0x20;
            if (letter >= 'a' && letter <= 'z') c = letter & 0x1F;
            else if (c == '[' || c == '\\' || c == ']') c &= 0x1F;
            else if (c == '\b') c = 0x7F;
            else if (c == '\r') c = '\n';
            else if (c != ' ' && c != 0x1B) return;
        }
    }
    push_key(static_cast<uint16_t>(code << 8 | c));
}

// A byte of the terminal becomes keys pressed and released.
// A person sees a full buffer, a paste does not. Programs with their own handler do not fill it.
bool Bios::room(Machine& machine) const {
    const uint32_t handler = static_cast<uint32_t>(kRom) << 16 | (kHandlers + kKeyboard * kHandler);
    const uint16_t start = bda<uint16_t>(kKeysStart), stop = bda<uint16_t>(kKeysStop);
    if (stop <= start) return false;
    const uint32_t bytes = stop - start;
    if (bytes < 2 || bytes > 0x1000) return false;
    const uint32_t used = _vm.get<uint32_t>(0x09 * 4u) == handler ? (bda<uint16_t>(kTail) + bytes - bda<uint16_t>(kHead)) % bytes / 2u : 0u;
    return (machine.ps2().keys() + 1u) / 2u + used + 1u < bytes / 2u; // make and release
}

void Bios::type(Machine& machine, uint8_t c) {
    Ps2& ps2 = machine.ps2();
    auto stroke = [&ps2](uint8_t scan, uint8_t with = 0) {
        if (with) ps2.key(with);
        ps2.key(scan), ps2.key(scan | 0x80u);
        if (with) ps2.key(with | 0x80u);
    };
    if (_escape.size() == 1 && c != '[' && c != 'O') _escape.clear(), stroke(1);
    if (!_escape.empty()) {
        _escape.push_back(c);
        if (_escape.size() == 2 || (c >= '0' && c <= '9') || c == ';') return;
        const std::string s(reinterpret_cast<const char*>(_escape.data()) + 2, _escape.size() - 2);
        _escape.clear();
        constexpr struct { const char* text; uint8_t scan; } kSequences[] = {
            {"A", 0x48}, {"B", 0x50}, {"C", 0x4D}, {"D", 0x4B}, {"H", 0x47}, {"F", 0x4F}, {"1~", 0x47}, {"2~", 0x52}, {"3~", 0x53}, {"4~", 0x4F}, {"5~", 0x49}, {"6~", 0x51},
            {"P", 0x3B}, {"Q", 0x3C}, {"R", 0x3D}, {"S", 0x3E}, {"11~", 0x3B}, {"12~", 0x3C}, {"13~", 0x3D}, {"14~", 0x3E}, {"15~", 0x3F}, {"17~", 0x40}, {"18~", 0x41}, {"19~", 0x42},
            {"20~", 0x43}, {"21~", 0x44}};
        for (const auto& k : kSequences)
            if (s == k.text) stroke(k.scan);
        return;
    }
    if (c == 0x1B) {
        _escape.push_back(c);
        if (_console.waits(20)) return; // a sequence follows
        _escape.clear();
    }
    if (c == 0x7F) c = '\b';
    if (c == '\n') c = '\r';
    for (uint8_t scan = 1; scan < sizeof(kPlain) - 1u; ++scan) {
        if (kPlain[scan] && static_cast<uint8_t>(kPlain[scan]) == c) return stroke(scan);
        if (kShifted[scan] && static_cast<uint8_t>(kShifted[scan]) == c) return stroke(scan, kScanShift);
    }
    if (c >= 0x20) return; // not on this keyboard
    for (uint8_t scan = 1; scan < sizeof(kPlain) - 1u; ++scan)
        if (kPlain[scan] >= '[' && (kPlain[scan] & 0x1F) == c) return stroke(scan, kScanCtrl);
}

} // namespace vrtl
