// vrtl: the BIOS of real-mode programs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dos.h"

#include "libc/string.h"
#include "libc/time.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

namespace {

constexpr uint16_t kRom = 0xF000;
constexpr uint32_t kStub = 8, kVectors = 256, kHandlers = 0x900, kHandler = 16, kTimer = 0, kKeyboard = 1, kMasterEoi = 2, kSlaveEoi = 3, kFpu = 4;
constexpr uint32_t kText = 0xB8000, kColumns = 80, kRows = 25, kGraphics = 0xA0000;

// Data area
constexpr uint32_t kEquipment = 0x10, kMemory = 0x13, kShift = 0x17, kHead = 0x1A, kTail = 0x1C, kKeys = 0x1E, kKeysEnd = 0x3E, kMode = 0x49, kWidth = 0x4A, kPageBytes = 0x4C,
                   kCursor = 0x50, kCursorShape = 0x60, kPage = 0x62, kCrtc = 0x63, kTicks = 0x6C, kKeysStart = 0x80, kKeysStop = 0x82, kLastRow = 0x84, kCharHeight = 0x85;
constexpr uint8_t kRight = 1, kLeft = 2, kCtrl = 4, kAlt = 8, kCaps = 0x40;
constexpr uint64_t kTicksPerDay = 0x1800B0;

// Characters of the keys with and without shift, by scan code
constexpr char kPlain[] = "\0\0331234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
constexpr char kShifted[] = "\0\033!@#$%^&*()_+\b\0QWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
constexpr uint8_t kScanCtrl = 0x1D, kScanShift = 0x2A, kScanRight = 0x36, kScanAlt = 0x38, kScanCaps = 0x3A, kScanF1 = 0x3B, kExtended = 0xE0;

uint8_t bcd(int n) { return static_cast<uint8_t>(n / 10 << 4 | n % 10); }

} // namespace

void Bios::install(Machine& machine) {
    for (uint32_t v = 0; v < kVectors; ++v) {
        const uint8_t stub[kStub] = {0xE6, kFirmwarePort, 0xCF, 0xFB, 0xF4, 0xEB, 0xF9, 0x90}; // OUT; IRET; and to wait: STI; HLT; JMP to the OUT
        vm_.put(linear(kRom, v * kStub), stub);
        const bool master = v >= 0x08 && v < 0x10, slave = v >= 0x70 && v < 0x78;
        const uint32_t handler = v == 0x08 ? kTimer : v == 0x09 ? kKeyboard : v == 0x75 ? kFpu : master ? kMasterEoi : kSlaveEoi;
        const uint16_t to[2] = {static_cast<uint16_t>(master || slave ? kHandlers + handler * kHandler : v * kStub), kRom};
        vm_.put(v * 4u, to);
    }
    const uint8_t handlers[][kHandler] = {
        {0xE6, kFirmwarePort, 0xCD, 0x1C, 0x50, 0xB0, 0x20, 0xE6, 0x20, 0x58, 0xCF}, // OUT; INT 1Ch; PUSH AX; MOV AL,20h; OUT 20h,AL; POP AX; IRET
        {0xE6, kFirmwarePort, 0x50, 0xB0, 0x20, 0xE6, 0x20, 0x58, 0xCF},
        {0x50, 0xB0, 0x20, 0xE6, 0x20, 0x58, 0xCF},
        {0x50, 0xB0, 0x20, 0xE6, 0xA0, 0xE6, 0x20, 0x58, 0xCF},
        {0x50, 0xB0, 0x20, 0xE6, 0xF0, 0xE6, 0xA0, 0xE6, 0x20, 0x58, 0xCD, 0x02, 0xCF}, // as an NMI
    };
    vm_.put(linear(kRom, kHandlers), handlers);
    vm_.put(linear(kRom, 0xFFF5), "01/01/92"); // its zero falls onto the byte before the model
    vm_.put(linear(kRom, 0xFFFE), static_cast<uint8_t>(0xFC)); // AT

    set_bda(kEquipment, static_cast<uint16_t>(0x0022)); // 80 columns, a coprocessor
    set_bda(kMemory, static_cast<uint16_t>(640));
    set_bda(kHead, static_cast<uint16_t>(kKeys)), set_bda(kTail, static_cast<uint16_t>(kKeys));
    set_bda(kKeysStart, static_cast<uint16_t>(kKeys)), set_bda(kKeysStop, static_cast<uint16_t>(kKeysEnd));
    set_bda(kTicks, static_cast<uint32_t>(static_cast<uint64_t>(time(nullptr)) % 86400u * kTicksPerDay / 86400u));
    set_mode(3);
    machine.start_devices();
}

void Bios::set_flag(uint64_t flag, bool on) {
    const uint32_t at = linear(g_->ss.selector, g_->rsp + 4u); // behind the return address
    const uint16_t f = vm_.get<uint16_t>(at);
    vm_.put(at, static_cast<uint16_t>(on ? f | flag : f & ~flag));
}

void Bios::service(Machine& machine, abi::VmRegs& regs) {
    if (regs.cs.selector != kRom) return;
    machine_ = &machine, g_ = &regs;
    const uint32_t at = static_cast<uint16_t>(regs.rip);
    if (at >= kHandlers) {
        if ((at - kHandlers) / kHandler == kKeyboard) return keyboard_irq();
        const uint32_t ticks = bda<uint32_t>(kTicks) + 1u;
        set_bda(kTicks, ticks < kTicksPerDay ? ticks : 0u);
        return;
    }
    const uint32_t vector = at / kStub;
    switch (vector) {
    case 0x10: return video();
    case 0x11: return set16(regs.rax, bda<uint16_t>(kEquipment));
    case 0x12: return set16(regs.rax, bda<uint16_t>(kMemory));
    case 0x13:
        set_high(regs.rax, 1); // no such disk
        return set_flag(kEflagsCf, true);
    case 0x14: return set_high(regs.rax, 0x80); // timeout
    case 0x15: return system();
    case 0x16: {
        uint16_t code = 0;
        switch (ah() & 0xEFu) {
        case 0x00: return key(true, code) ? set16(regs.rax, code) : again();
        case 0x01: {
            const bool any = key(false, code);
            if (any) set16(regs.rax, code);
            return set_flag(kEflagsZf, !any);
        }
        case 0x02: return set_low(regs.rax, bda<uint8_t>(kShift));
        case 0x05: return push_key(static_cast<uint16_t>(regs.rcx)), set_low(regs.rax, 0);
        default: return;
        }
    }
    case 0x17: return set_high(regs.rax, 0x01); // no printer
    case 0x19: return machine.stop(Machine::Stop::kReset);
    case 0x1A: return clock();
    default: return dos(vector);
    }
}

// --- Keyboard ---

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
    machine_->ps2().io(kPs2Data, true, scan);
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
    const uint32_t bytes = bda<uint16_t>(kKeysStop) - bda<uint16_t>(kKeysStart), used = vm_.get<uint32_t>(0x09 * 4u) == handler ? (bda<uint16_t>(kTail) + bytes - bda<uint16_t>(kHead)) % bytes / 2u : 0u;
    return (machine.ps2().keys() + 1u) / 2u + used + 1u < bytes / 2u; // make and release
}

void Bios::type(Machine& machine, uint8_t c) {
    Ps2& ps2 = machine.ps2();
    auto stroke = [&ps2](uint8_t scan, uint8_t with = 0) {
        if (with) ps2.key(with);
        ps2.key(scan), ps2.key(scan | 0x80u);
        if (with) ps2.key(with | 0x80u);
    };
    if (escape_.size() == 1 && c != '[' && c != 'O') escape_.clear(), stroke(1);
    if (!escape_.empty()) {
        escape_.push_back(c);
        if (escape_.size() == 2 || (c >= '0' && c <= '9') || c == ';') return;
        const std::string s(reinterpret_cast<const char*>(escape_.data()) + 2, escape_.size() - 2);
        escape_.clear();
        constexpr struct { const char* text; uint8_t scan; } kSequences[] = {
            {"A", 0x48}, {"B", 0x50}, {"C", 0x4D}, {"D", 0x4B}, {"H", 0x47}, {"F", 0x4F}, {"1~", 0x47}, {"2~", 0x52}, {"3~", 0x53}, {"4~", 0x4F}, {"5~", 0x49}, {"6~", 0x51},
            {"P", 0x3B}, {"Q", 0x3C}, {"R", 0x3D}, {"S", 0x3E}, {"11~", 0x3B}, {"12~", 0x3C}, {"13~", 0x3D}, {"14~", 0x3E}, {"15~", 0x3F}, {"17~", 0x40}, {"18~", 0x41}, {"19~", 0x42},
            {"20~", 0x43}, {"21~", 0x44}};
        for (const auto& k : kSequences)
            if (s == k.text) stroke(k.scan);
        return;
    }
    if (c == 0x1B) {
        escape_.push_back(c);
        if (console_.waits(20)) return; // a sequence follows
        escape_.clear();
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

// --- Screen ---

uint32_t Bios::cell(uint8_t page, uint8_t row, uint8_t column) const { return kText + page * bda<uint16_t>(kPageBytes) + (row * kColumns + column) * 2u; }

void Bios::set_mode(uint8_t mode) {
    const bool keep = mode & 0x80u;
    mode &= 0x7Fu;
    set_bda(kMode, mode);
    set_bda(kWidth, static_cast<uint16_t>(mode == 0x13 ? 40 : kColumns));
    set_bda(kPageBytes, static_cast<uint16_t>(0x1000));
    for (uint32_t page = 0; page < 8; ++page) set_bda(kCursor + page * 2u, static_cast<uint16_t>(0));
    set_bda(kCursorShape, static_cast<uint16_t>(0x0607));
    set_bda(kPage, static_cast<uint8_t>(0));
    set_bda(kCrtc, static_cast<uint16_t>(0x3D4));
    set_bda(kLastRow, static_cast<uint8_t>(kRows - 1u));
    set_bda(kCharHeight, static_cast<uint16_t>(mode == 0x13 ? 8 : 16));
    if (keep) return;
    if (mode == 0x13) memset(vm_.at(kGraphics, 0x10000), 0, 0x10000);
    else
        for (uint32_t i = 0; i < 0x4000; ++i) vm_.put(kText + i * 2u, static_cast<uint16_t>(0x0720));
}

void Bios::scroll(uint8_t lines, uint8_t attribute, uint8_t top, uint8_t left, uint8_t bottom, uint8_t right, bool down) {
    const uint8_t page = bda<uint8_t>(kPage);
    if (bottom >= kRows) bottom = kRows - 1u;
    if (right >= kColumns) right = kColumns - 1u;
    if (top > bottom || left > right) return;
    const int height = bottom - top + 1;
    if (lines == 0 || lines > height) lines = static_cast<uint8_t>(height);
    for (int i = 0; i < height; ++i) {
        const int to = down ? bottom - i : top + i, from = down ? to - lines : to + lines;
        const bool blank = from < top || from > bottom;
        for (uint32_t x = left; x <= right; ++x)
            vm_.put(cell(page, static_cast<uint8_t>(to), static_cast<uint8_t>(x)),
                    blank ? static_cast<uint16_t>(attribute << 8 | ' ') : vm_.get<uint16_t>(cell(page, static_cast<uint8_t>(from), static_cast<uint8_t>(x))));
    }
}

void Bios::teletype(uint8_t c) {
    const uint8_t page = bda<uint8_t>(kPage);
    const uint16_t at = bda<uint16_t>(kCursor + page * 2u);
    uint8_t column = static_cast<uint8_t>(at), row = static_cast<uint8_t>(at >> 8);
    if (c == '\b') column = column ? static_cast<uint8_t>(column - 1u) : 0;
    else if (c == '\r') column = 0;
    else if (c == '\n') ++row;
    else if (c != 7) {
        if (bda<uint8_t>(kMode) <= 3) vm_.put(cell(page, row, column), c);
        if (++column >= kColumns) column = 0, ++row;
    }
    if (row >= kRows) {
        row = kRows - 1u;
        if (bda<uint8_t>(kMode) <= 3) scroll(1, vm_.get<uint8_t>(cell(page, row, column) + 1u), 0, 0, kRows - 1u, kColumns - 1u, false);
    }
    set_bda(kCursor + page * 2u, static_cast<uint16_t>(row << 8 | column));
}

void Bios::put_char(uint8_t c) {
    teletype(c);
    console_.write(c);
}

void Bios::video() {
    const uint8_t page = static_cast<uint8_t>(g_->rbx >> 8) & 7u;
    const uint32_t cursor = kCursor + page * 2u;
    const uint16_t at = bda<uint16_t>(cursor), cx = static_cast<uint16_t>(g_->rcx), dx = static_cast<uint16_t>(g_->rdx);
    const uint8_t row = static_cast<uint8_t>(at >> 8), column = static_cast<uint8_t>(at);
    switch (ah()) {
    case 0x00: return set_mode(al());
    case 0x01: return set_bda(kCursorShape, cx);
    case 0x02: return set_bda(cursor, dx);
    case 0x03: return set16(g_->rcx, bda<uint16_t>(kCursorShape)), set16(g_->rdx, at);
    case 0x05: return set_bda(kPage, static_cast<uint8_t>(al() & 7u));
    case 0x06:
    case 0x07:
        return scroll(al(), static_cast<uint8_t>(g_->rbx >> 8), static_cast<uint8_t>(cx >> 8), static_cast<uint8_t>(cx), static_cast<uint8_t>(dx >> 8), static_cast<uint8_t>(dx), ah() == 0x07);
    case 0x08: return set16(g_->rax, vm_.get<uint16_t>(cell(page, row, column)));
    case 0x09:
    case 0x0A:
        for (uint32_t i = 0; i < cx && row * kColumns + column + i < kRows * kColumns; ++i) {
            const uint32_t to = cell(page, row, column) + i * 2u;
            vm_.put(to, al());
            if (ah() == 0x09) vm_.put(to + 1u, static_cast<uint8_t>(g_->rbx));
        }
        return;
    case 0x0E: return put_char(al());
    case 0x0F:
        set16(g_->rax, bda<uint16_t>(kWidth) << 8 | bda<uint8_t>(kMode));
        return set_high(g_->rbx, bda<uint8_t>(kPage));
    case 0x12:
        if (static_cast<uint8_t>(g_->rbx) == 0x10) set16(g_->rbx, 3), set16(g_->rcx, 9); // colour, 256 KiB
        return;
    case 0x13: {
        const bool attributes = al() & 2u;
        uint32_t from = linear(g_->es.selector, g_->rbp);
        set_bda(cursor, dx);
        for (uint32_t i = 0; i < cx; ++i) {
            const uint8_t c = vm_.get<uint8_t>(from++), a = attributes ? vm_.get<uint8_t>(from++) : static_cast<uint8_t>(g_->rbx);
            const uint16_t to = bda<uint16_t>(cursor);
            if (c >= ' ') vm_.put(cell(page, static_cast<uint8_t>(to >> 8), static_cast<uint8_t>(to)) + 1u, a);
            put_char(c);
        }
        if (!(al() & 1u)) set_bda(cursor, at);
        return;
    }
    case 0x1A:
        if (al() == 0) set_low(g_->rax, 0x1A), set16(g_->rbx, 0x0008); // VGA with a colour monitor
        return;
    default: return;
    }
}

// --- Clock and system ---

void Bios::clock() {
    const time_t now = time(nullptr);
    tm t{};
    localtime_r(&now, &t);
    set_flag(kEflagsCf, false);
    switch (ah()) {
    case 0x00: {
        const uint32_t ticks = bda<uint32_t>(kTicks);
        set16(g_->rcx, ticks >> 16), set16(g_->rdx, ticks);
        return set_low(g_->rax, 0);
    }
    case 0x01: return set_bda(kTicks, static_cast<uint32_t>(g_->rcx << 16) | static_cast<uint16_t>(g_->rdx));
    case 0x02: return set16(g_->rcx, static_cast<uint32_t>(bcd(t.tm_hour) << 8 | bcd(t.tm_min))), set16(g_->rdx, static_cast<uint32_t>(bcd(t.tm_sec) << 8));
    case 0x04: return set16(g_->rcx, static_cast<uint32_t>(bcd(19 + t.tm_year / 100) << 8 | bcd(t.tm_year % 100))), set16(g_->rdx, static_cast<uint32_t>(bcd(t.tm_mon + 1) << 8 | bcd(t.tm_mday)));
    default: return set_flag(kEflagsCf, true);
    }
}

// INT 15h, AH=87h: words between any addresses, by the descriptors at ES:SI
void Bios::move_block() {
    const uint32_t gdt = linear(g_->es.selector, g_->rsi), n = static_cast<uint16_t>(g_->rcx) * 2u;
    auto base = [&](uint32_t at) { return (vm_.get<uint32_t>(at + 2u) & 0xFFFFFFu) | static_cast<uint32_t>(vm_.get<uint8_t>(at + 7u)) << 24; };
    const uint8_t* from = vm_.at(base(gdt + 0x10u), n);
    uint8_t* to = vm_.at(base(gdt + 0x18u), n);
    if (from && to) memmove(to, from, n);
    set_high(g_->rax, from && to ? 0 : 1);
    set_flag(kEflagsCf, !from || !to);
}

void Bios::system() {
    const uint64_t above = vm_.ram_size() > 0x100000u ? (vm_.ram_size() - 0x100000u) >> 10 : 0; // KiB
    switch (ah()) {
    case 0x24: // A20 is always open
        if (al() == 2) set_low(g_->rax, 1);
        if (al() == 3) set16(g_->rbx, 3);
        set_high(g_->rax, 0);
        return set_flag(kEflagsCf, false);
    case 0x86: {
        const uint64_t now = now_ns();
        if (!wait_until_) wait_until_ = now + ((g_->rcx & 0xFFFFu) << 16 | (g_->rdx & 0xFFFFu)) * 1000u;
        if (now < wait_until_) return again();
        wait_until_ = 0;
        return set_flag(kEflagsCf, false);
    }
    case 0x87: return move_block();
    case 0x88: return set16(g_->rax, static_cast<uint32_t>(above < 0xFC00u ? above : 0xFC00u)), set_flag(kEflagsCf, false);
    case 0xE8:
        if (al() == 0x01) {
            const uint32_t low = static_cast<uint32_t>(above < 0x3C00u ? above : 0x3C00u), high = static_cast<uint32_t>((above - low) >> 6); // up to 16 MiB in KiB, the rest in 64 KiB
            set16(g_->rax, low), set16(g_->rcx, low), set16(g_->rbx, high), set16(g_->rdx, high);
            return set_flag(kEflagsCf, false);
        }
        [[fallthrough]];
    default:
        set_high(g_->rax, 0x86); // no such function
        return set_flag(kEflagsCf, true);
    }
}

} // namespace vrtl
