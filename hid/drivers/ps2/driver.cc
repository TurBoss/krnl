// i8042 PS/2 keyboard and mouse input driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/hid_drv.h"

namespace hid {
namespace {

// PS/2 Set-1 scancode to ASCII tables (unshifted / shifted).
constexpr char kSet1Normal[128] = {
    0,  27, '1','2','3','4','5','6','7','8','9','0','-','=','\b','\t',
    'q','w','e','r','t','y','u','i','o','p','[',']','\n', 0, 'a','s',
    'd','f','g','h','j','k','l',';','\'','`', 0, '\\','z','x','c','v',
    'b','n','m',',','.','/', 0, '*', 0, ' ', 0,  0,  0,  0,  0,  0,
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0, '-',  0,  0,  0, '+', 0,
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
};

constexpr char kSet1Shift[128] = {
    0,  27, '!','@','#','$','%','^','&','*','(',')','_','+','\b','\t',
    'Q','W','E','R','T','Y','U','I','O','P','{','}','\n', 0, 'A','S',
    'D','F','G','H','J','K','L',':','"','~', 0, '|','Z','X','C','V',
    'B','N','M','<','>','?', 0, '*', 0, ' ', 0,  0,  0,  0,  0,  0,
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0, '-',  0,  0,  0, '+', 0,
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
};

#if defined(__i386__) || defined(__x86_64__)
constexpr uint16_t kPs2Data = 0x60;
constexpr uint16_t kPs2Stat = 0x64;
constexpr uint16_t kPs2Cmd  = 0x64;

inline uint8_t inb(uint16_t port) {
    uint8_t v = 0;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

inline void outb(uint16_t port, uint8_t val) {
    asm volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

bool ps2_wait_in_clear() {
    for (int i = 0; i < 10000; ++i) {
        if ((inb(kPs2Stat) & 0x02u) == 0) return true;
    }
    return false;
}

bool ps2_wait_out_full() {
    for (int i = 0; i < 10000; ++i) {
        if ((inb(kPs2Stat) & 0x01u) != 0) return true;
    }
    return false;
}
#endif

struct Ps2Dev {
    HidDev base;
    uint8_t mods = 0;
    uint8_t mouse_pkt[3]{};
    uint8_t mouse_idx = 0;
    uint8_t mouse_btns = 0;
};

Ps2Dev g_ps2{};

void ps2_feed_scancode(HidDev* self, uint8_t sc, const EventSink& sink) {
    auto* d = reinterpret_cast<Ps2Dev*>(self);
    if (sc == 0xE0u || sc == 0xE1u) return; // Extended prefix
    const bool release = (sc & 0x80u) != 0;
    const uint8_t code = sc & 0x7Fu;
    // Track Shift / Ctrl / Alt modifiers.
    if (code == 0x2Au || code == 0x36u) {
        if (release) d->mods &= static_cast<uint8_t>(~abi::kModShift);
        else d->mods |= abi::kModShift;
    } else if (code == 0x1Du) {
        if (release) d->mods &= static_cast<uint8_t>(~abi::kModCtrl);
        else d->mods |= abi::kModCtrl;
    } else if (code == 0x38u) {
        if (release) d->mods &= static_cast<uint8_t>(~abi::kModAlt);
        else d->mods |= abi::kModAlt;
    }
    const char ch = (d->mods & abi::kModShift) ? kSet1Shift[code] : kSet1Normal[code];
    abi::InputEvent ev{};
    ev.type = static_cast<uint16_t>(abi::InputEvType::kKey);
    ev.code = code;
    ev.value = release ? 0 : 1;
    ev.ascii = static_cast<uint8_t>(ch);
    ev.mods = d->mods;
    if (sink.push_kbd) sink.push_kbd(sink.ctx, ev);
}

void ps2_feed_mouse_byte(HidDev* self, uint8_t b, const EventSink& sink) {
    auto* d = reinterpret_cast<Ps2Dev*>(self);
    // Byte 0 of a standard 3-byte PS/2 mouse packet always has bit 3 set.
    if (d->mouse_idx == 0 && (b & 0x08u) == 0) return;
    d->mouse_pkt[d->mouse_idx++] = b;
    if (d->mouse_idx < 3) return;
    d->mouse_idx = 0;

    const uint8_t flags = d->mouse_pkt[0];
    int32_t dx = static_cast<int32_t>(d->mouse_pkt[1]);
    int32_t dy = static_cast<int32_t>(d->mouse_pkt[2]);
    if ((flags & 0x10u) != 0) dx -= 256;
    if ((flags & 0x20u) != 0) dy -= 256;
    dy = -dy; // Convert PS/2 upward-Y to screen downward-Y

    if (dx != 0 && sink.push_mouse) {
        sink.push_mouse(sink.ctx, abi::InputEvent{
            static_cast<uint16_t>(abi::InputEvType::kRel), 0, dx, 0, 0, 0
        });
    }
    if (dy != 0 && sink.push_mouse) {
        sink.push_mouse(sink.ctx, abi::InputEvent{
            static_cast<uint16_t>(abi::InputEvType::kRel), 1, dy, 0, 0, 0
        });
    }
    const uint8_t btns = flags & 0x07u;
    const uint8_t changed = btns ^ d->mouse_btns;
    d->mouse_btns = btns;
    for (uint16_t bit = 0; bit < 3; ++bit) {
        if ((changed & (1u << bit)) != 0 && sink.push_mouse) {
            sink.push_mouse(sink.ctx, abi::InputEvent{
                static_cast<uint16_t>(abi::InputEvType::kBtn), bit,
                (btns & (1u << bit)) ? 1 : 0, 0, 0, 0
            });
        }
    }
}

void ps2_poll_hw(HidDev* self, abi::IoRing& ring, const EventSink& sink) {
#if defined(__i386__) || defined(__x86_64__)
    if (!self->hw_present) return;
    if (self->kbd_irq != 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, self->kbd_irq, 0, 0, 0, 121));
    }
    if (self->mouse_irq != 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, self->mouse_irq, 0, 0, 0, 122));
    }
    for (int limit = 0; limit < 32; ++limit) {
        const uint8_t st = inb(kPs2Stat);
        if (st == 0xFFu || (st & 0x01u) == 0) break;
        const uint8_t data = inb(kPs2Data);
        if ((st & 0xC0u) != 0) continue; // Discard parity/timeout error byte
        if ((st & 0x20u) != 0) {
            ps2_feed_mouse_byte(self, data, sink);
        } else {
            ps2_feed_scancode(self, data, sink);
        }
    }
#else
    (void)self; (void)ring; (void)sink;
#endif
}

} // namespace

HidDev* probe_ps2(abi::IoRing& ring) {
    g_ps2 = Ps2Dev{};
    g_ps2.base.name = "ps2-i8042";
    g_ps2.base.poll_hw = ps2_poll_hw;
    g_ps2.base.feed_scancode = ps2_feed_scancode;
    g_ps2.base.feed_mouse_byte = ps2_feed_mouse_byte;

#if defined(__i386__) || defined(__x86_64__)
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, 5, 119)) != 0) {
        g_ps2.base.hw_present = false;
        return &g_ps2.base;
    }
    // Flush any stale bytes from i8042 output buffer.
    for (int i = 0; i < 16 && (inb(kPs2Stat) & 0x01u) != 0; ++i) {
        (void)inb(kPs2Data);
    }
    // Enable auxiliary (mouse) PS/2 device and IRQ 1 + IRQ 12 in i8042 config byte.
    if (ps2_wait_in_clear()) {
        outb(kPs2Cmd, 0xA8); // Enable aux port
    }
    if (ps2_wait_in_clear()) {
        outb(kPs2Cmd, 0x20); // Read Controller Configuration Byte
        if (ps2_wait_out_full()) {
            uint8_t cfg = inb(kPs2Data);
            cfg |= 0x03u;              // Enable IRQ 1 (kbd) and IRQ 12 (mouse)
            cfg &= static_cast<uint8_t>(~0x30u); // Clear clock disable bits
            if (ps2_wait_in_clear()) {
                outb(kPs2Cmd, 0x60);   // Write Controller Configuration Byte
                if (ps2_wait_in_clear()) outb(kPs2Data, cfg);
            }
        }
    }
    // Send 0xF4 (Enable Data Reporting) to PS/2 mouse.
    if (ps2_wait_in_clear()) {
        outb(kPs2Cmd, 0xD4);
        if (ps2_wait_in_clear()) outb(kPs2Data, 0xF4);
        if (ps2_wait_out_full()) (void)inb(kPs2Data); // ACK 0xFA
    }
    g_ps2.base.hw_present = true;
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, 1, 0, 0, 0, 120)) == 0) {
        g_ps2.base.kbd_irq = 1;
    }
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, 12, 0, 0, 0, 121)) == 0) {
        g_ps2.base.mouse_irq = 12;
    }
#else
    (void)ring;
    g_ps2.base.hw_present = false;
#endif
    return &g_ps2.base;
}

} // namespace hid
