// VirtIO-Input PCI keyboard and mouse driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/hid_drv.h"

namespace hid {
namespace {

constexpr uint16_t kVringDescFWrite = 2;

struct VirtqDesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct VirtqUsedElem {
    uint32_t id;
    uint32_t len;
};

struct VirtioInputEvent {
    uint16_t type;  // EV_SYN=0, EV_KEY=1, EV_REL=2
    uint16_t code;
    uint32_t value;
};

constexpr char kEvdevNormal[64] = {
    0,  27, '1','2','3','4','5','6','7','8','9','0','-','=','\b','\t',
    'q','w','e','r','t','y','u','i','o','p','[',']','\n', 0, 'a','s',
    'd','f','g','h','j','k','l',';','\'','`', 0, '\\','z','x','c','v',
    'b','n','m',',','.','/', 0, '*', 0, ' ', 0,  0,  0,  0,  0,  0,
};

constexpr char kEvdevShift[64] = {
    0,  27, '!','@','#','$','%','^','&','*','(',')','_','+','\b','\t',
    'Q','W','E','R','T','Y','U','I','O','P','{','}','\n', 0, 'A','S',
    'D','F','G','H','J','K','L',':','"','~', 0, '|','Z','X','C','V',
    'B','N','M','<','>','?', 0, '*', 0, ' ', 0,  0,  0,  0,  0,  0,
};

inline uint8_t r8(uintptr_t a) { return *reinterpret_cast<volatile uint8_t*>(a); }
inline void w8(uintptr_t a, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(a) = v; }
inline uint16_t r16(uintptr_t a) { return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(a)); }
inline void w16(uintptr_t a, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(a) = abi::cpu_to_le16(v); }
inline void w32(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = abi::cpu_to_le32(v); }
inline void mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

uintptr_t hid_dma_va_base() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return 0x0000001000110000ULL;
#else
    return 0x10110000U;
#endif
}

struct VirtioInputDev {
    HidDev base;
    uintptr_t cfg = 0;
    uintptr_t notify = 0;
    uintptr_t isr = 0;
    uintptr_t dma_va = 0;
    uint64_t  dma_pa = 0;
    uint16_t  qsz = 8;
    uint32_t  avail_off = 0x100;
    uint32_t  used_off = 0x200;
    uint32_t  ev_off = 0x400;
    uint16_t  avail_idx = 0;
    uint16_t  last_used_idx = 0;
    uint8_t   mods = 0;
    uint8_t   mouse_pkt[3]{};
    uint8_t   mouse_idx = 0;
    uint8_t   mouse_btns = 0;
};

VirtioInputDev g_vinp{};

void translate_evdev(VirtioInputDev* d, uint16_t type, uint16_t code, int32_t val, const EventSink& sink) {
    if (type == 1u) { // EV_KEY
        if (code == 0x2Au || code == 0x36u) {
            if (val == 0) d->mods &= static_cast<uint8_t>(~abi::kModShift);
            else d->mods |= abi::kModShift;
        } else if (code == 0x1Du) {
            if (val == 0) d->mods &= static_cast<uint8_t>(~abi::kModCtrl);
            else d->mods |= abi::kModCtrl;
        } else if (code == 0x38u) {
            if (val == 0) d->mods &= static_cast<uint8_t>(~abi::kModAlt);
            else d->mods |= abi::kModAlt;
        }
        if (code >= 0x110u && code <= 0x112u) { // BTN_LEFT/RIGHT/MIDDLE
            if (sink.push_mouse) {
                sink.push_mouse(sink.ctx, abi::InputEvent{
                    static_cast<uint16_t>(abi::InputEvType::kBtn),
                    static_cast<uint16_t>(code - 0x110u), val ? 1 : 0, 0, 0, 0
                });
            }
            return;
        }
        const char ch = (code < 64u) ? ((d->mods & abi::kModShift) ? kEvdevShift[code] : kEvdevNormal[code]) : 0;
        if (sink.push_kbd) {
            sink.push_kbd(sink.ctx, abi::InputEvent{
                static_cast<uint16_t>(abi::InputEvType::kKey),
                code, val ? 1 : 0, static_cast<uint8_t>(ch), d->mods, 0
            });
        }
    } else if (type == 2u && code <= 2u && val != 0) { // EV_REL (X=0, Y=1, Wheel=2)
        if (sink.push_mouse) {
            sink.push_mouse(sink.ctx, abi::InputEvent{
                static_cast<uint16_t>(abi::InputEvType::kRel), code, val, 0, 0, 0
            });
        }
    }
}

void vinp_poll_hw(HidDev* self, abi::IoRing& ring, const EventSink& sink) {
    auto* d = reinterpret_cast<VirtioInputDev*>(self);
    if (d->base.kbd_irq != 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, d->base.kbd_irq, 0, 0, 0, 125));
        (void)r8(d->isr);
    }
    auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(d->dma_va + d->used_off + 2);
    auto* used_ring = reinterpret_cast<volatile VirtqUsedElem*>(d->dma_va + d->used_off + 4);
    auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(d->dma_va + d->avail_off + 2);
    auto* avail_ring = reinterpret_cast<volatile uint16_t*>(d->dma_va + d->avail_off + 4);

    bool reposted = false;
    mb();
    while (*used_idx_ptr != d->last_used_idx) {
        const uint32_t slot = d->last_used_idx % d->qsz;
        const uint32_t id = used_ring[slot].id;
        ++d->last_used_idx;
        if (id < d->qsz) {
            const auto* ev = reinterpret_cast<const volatile VirtioInputEvent*>(
                d->dma_va + d->ev_off + static_cast<uintptr_t>(id) * sizeof(VirtioInputEvent));
            const uint16_t type = abi::le16_to_cpu(ev->type);
            const uint16_t code = abi::le16_to_cpu(ev->code);
            const int32_t val = static_cast<int32_t>(abi::le32_to_cpu(ev->value));
            translate_evdev(d, type, code, val, sink);
            avail_ring[d->avail_idx % d->qsz] = static_cast<uint16_t>(id);
            ++d->avail_idx;
            reposted = true;
        }
    }
    if (reposted) {
        mb();
        *avail_idx_ptr = d->avail_idx;
        mb();
        w16(d->notify, 0);
    }
}

void vinp_feed_scancode(HidDev* self, uint8_t sc, const EventSink& sink) {
    auto* d = reinterpret_cast<VirtioInputDev*>(self);
    if (sc == 0xE0u || sc == 0xE1u) return;
    translate_evdev(d, 1u, static_cast<uint16_t>(sc & 0x7Fu), (sc & 0x80u) ? 0 : 1, sink);
}

void vinp_feed_mouse_byte(HidDev* self, uint8_t b, const EventSink& sink) {
    auto* d = reinterpret_cast<VirtioInputDev*>(self);
    if (d->mouse_idx == 0 && (b & 0x08u) == 0) return;
    d->mouse_pkt[d->mouse_idx++] = b;
    if (d->mouse_idx < 3) return;
    d->mouse_idx = 0;
    const uint8_t flags = d->mouse_pkt[0];
    int32_t dx = static_cast<int32_t>(d->mouse_pkt[1]);
    int32_t dy = static_cast<int32_t>(d->mouse_pkt[2]);
    if (flags & 0x10u) dx -= 256;
    if (flags & 0x20u) dy -= 256;
    dy = -dy;
    if (dx != 0) translate_evdev(d, 2u, 0u, dx, sink);
    if (dy != 0) translate_evdev(d, 2u, 1u, dy, sink);
    const uint8_t btns = flags & 0x07u;
    const uint8_t chg = btns ^ d->mouse_btns;
    d->mouse_btns = btns;
    for (uint16_t bit = 0; bit < 3; ++bit) {
        if (chg & (1u << bit)) {
            translate_evdev(d, 1u, static_cast<uint16_t>(0x110u + bit), (btns & (1u << bit)) ? 1 : 0, sink);
        }
    }
}

} // namespace

HidDev* probe_virtio_input_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (!pinfo.virtio.valid || abi::pci_bar_va(pinfo, pinfo.virtio.bar_idx) == 0) return nullptr;
    VirtioInputDev& d = g_vinp;
    d = VirtioInputDev{};

    const uintptr_t bar_va = abi::pci_bar_va(pinfo, pinfo.virtio.bar_idx);
    d.cfg = bar_va + pinfo.virtio.common_off;
    d.isr = bar_va + pinfo.virtio.isr_off;
    d.dma_va = hid_dma_va_base();

    uint64_t pa = 0;
    abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, d.dma_va, 4096, 0, 124);
    dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    if (usr::ring_call(ring, dma_sqe) != 0 || pa == 0) return nullptr;
    d.dma_pa = pa;

    w8(d.cfg + 0x14, 0); // Reset
    mb();
    usr::pci_dma_on(ring, pinfo);
    w8(d.cfg + 0x14, 1u | 2u); // ACK | DRIVER
    w32(d.cfg + 0x08, 0); w32(d.cfg + 0x0C, 0);
    w32(d.cfg + 0x08, 1); w32(d.cfg + 0x0C, 1u); // VIRTIO_F_VERSION_1
    w8(d.cfg + 0x14, 1u | 2u | 8u); // FEATURES_OK
    if ((r8(d.cfg + 0x14) & 8u) == 0) return nullptr;

    w16(d.cfg + 0x16, 0); // queue_select = 0 (eventq)
    if (r16(d.cfg + 0x18) < 8) return nullptr;
    w16(d.cfg + 0x18, 8);
    const uint16_t noff = r16(d.cfg + 0x1E);
    d.notify = bar_va + pinfo.virtio.notify_off + static_cast<uintptr_t>(noff) * pinfo.virtio.notify_mult;

    const uint64_t desc_pa  = d.dma_pa + 0x000;
    const uint64_t avail_pa = d.dma_pa + d.avail_off;
    const uint64_t used_pa  = d.dma_pa + d.used_off;
    w32(d.cfg + 0x20, static_cast<uint32_t>(desc_pa));
    w32(d.cfg + 0x24, static_cast<uint32_t>(desc_pa >> 32));
    w32(d.cfg + 0x28, static_cast<uint32_t>(avail_pa));
    w32(d.cfg + 0x2C, static_cast<uint32_t>(avail_pa >> 32));
    w32(d.cfg + 0x30, static_cast<uint32_t>(used_pa));
    w32(d.cfg + 0x34, static_cast<uint32_t>(used_pa >> 32));
    w16(d.cfg + 0x1C, 1); // queue_enable = 1
    w8(d.cfg + 0x14, 1u | 2u | 8u | 4u); // DRIVER_OK

    auto* desc = reinterpret_cast<volatile VirtqDesc*>(d.dma_va);
    auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(d.dma_va + d.avail_off + 2);
    auto* avail_ring = reinterpret_cast<volatile uint16_t*>(d.dma_va + d.avail_off + 4);
    for (uint16_t i = 0; i < d.qsz; ++i) {
        desc[i].addr  = d.dma_pa + d.ev_off + static_cast<uint64_t>(i) * sizeof(VirtioInputEvent);
        desc[i].len   = sizeof(VirtioInputEvent);
        desc[i].flags = kVringDescFWrite;
        desc[i].next  = 0;
        avail_ring[d.avail_idx % d.qsz] = i;
        ++d.avail_idx;
    }
    mb();
    *avail_idx_ptr = d.avail_idx;
    mb();
    w16(d.notify, 0);

    d.base.name = "virtio-input";
    d.base.hw_present = true;
    d.base.poll_hw = vinp_poll_hw;
    d.base.feed_scancode = vinp_feed_scancode;
    d.base.feed_mouse_byte = vinp_feed_mouse_byte;
    if (pinfo.irq != 0 &&
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 126)) == 0) {
        d.base.kbd_irq = pinfo.irq;
    } else {
        d.base.poll_ms = 10;
    }
    return &d.base;
}

} // namespace hid
