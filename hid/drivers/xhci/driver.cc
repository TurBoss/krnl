#include "drivers/hid_drv.h"

namespace hid {
namespace {

struct XhciTrb {
    uint64_t param;
    uint32_t status;
    uint32_t control;
};
static_assert(sizeof(XhciTrb) == 16, "xHCI TRB must be 16 bytes");

struct XhciErstEntry {
    uint64_t ring_base;
    uint32_t ring_size;
    uint32_t reserved;
};

constexpr uint32_t kRingTrbs = 64;

struct XhciDev {
    HidDev base;
    HidDev* ps2_fallback = nullptr;
    uintptr_t mmio = 0;
    uintptr_t op_base = 0;
    uintptr_t db_base = 0;
    uintptr_t rt_base = 0;

    uintptr_t dcbaa_va = 0, cmd_va = 0, evt_va = 0, ctx_va = 0;
    uint64_t  dcbaa_pa = 0, cmd_pa = 0, evt_pa = 0, ctx_pa = 0;

    uint32_t  cmd_enq = 0;
    uint32_t  cmd_pcs = 1;
    uint32_t  evt_deq = 0;
    uint32_t  evt_ccs = 1;
    uint32_t  ep0_enq = 0;
    uint32_t  ep0_pcs = 1;
    uint32_t  ep1_enq = 0;
    uint32_t  ep1_pcs = 1;
    uint8_t   kbd_slot = 0;
    uint8_t   prev_keys[6]{};
};

XhciDev g_xhci{};

inline uintptr_t xhci_dma_va_base() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000120000ULL;
#else
    return 0x10120000U;
#endif
}

inline void xhci_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint32_t x_r32(uintptr_t addr) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(addr));
}

inline void x_w32(uintptr_t addr, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(v);
}

inline void x_w64(uintptr_t addr, uint64_t v) {
    x_w32(addr, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    x_w32(addr + 4, static_cast<uint32_t>(v >> 32));
}

bool xhci_alloc_dma(abi::IoRing& ring, uintptr_t va, uint64_t* pa_out) {
    uint64_t pa = 0;
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, 4096, 0, 140);
    sq.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    if (usr::ring_call(ring, sq) != 0 || pa == 0) return false;
    auto* p = reinterpret_cast<volatile uint8_t*>(va);
    for (size_t i = 0; i < 4096; ++i) p[i] = 0;
    *pa_out = pa;
    return true;
}

void write_trb(volatile XhciTrb* dst, uint64_t param, uint32_t status, uint32_t control) {
    auto* w = reinterpret_cast<volatile uint32_t*>(dst);
    w[0] = abi::cpu_to_le32(static_cast<uint32_t>(param & 0xFFFFFFFFu));
    w[1] = abi::cpu_to_le32(static_cast<uint32_t>(param >> 32));
    w[2] = abi::cpu_to_le32(status);
    xhci_mb();
    w[3] = abi::cpu_to_le32(control);
}

bool pop_event(XhciDev* d, XhciTrb* out) {
    auto* evt = reinterpret_cast<volatile XhciTrb*>(d->evt_va);
    auto* w = reinterpret_cast<const volatile uint32_t*>(&evt[d->evt_deq]);
    xhci_mb();
    const uint32_t ctrl = abi::le32_to_cpu(w[3]);
    if ((ctrl & 1u) != d->evt_ccs) return false;
    const uint64_t p_lo = abi::le32_to_cpu(w[0]);
    const uint64_t p_hi = abi::le32_to_cpu(w[1]);
    out->param   = p_lo | (p_hi << 32);
    out->status  = abi::le32_to_cpu(w[2]);
    out->control = ctrl;

    d->evt_deq = (d->evt_deq + 1u) % kRingTrbs;
    if (d->evt_deq == 0) d->evt_ccs ^= 1u;
    const uint64_t erdp = d->evt_pa + static_cast<uint64_t>(d->evt_deq) * sizeof(XhciTrb);
    x_w64(d->rt_base + 0x20u + 0x18u, erdp | (1ULL << 3)); // EHB=1
    return true;
}

bool submit_cmd(XhciDev* d, abi::IoRing& ring, uint64_t param, uint32_t status, uint32_t type_flags,
                uint8_t* slot_out = nullptr) {
    auto* cmd = reinterpret_cast<volatile XhciTrb*>(d->cmd_va);
    if (d->cmd_enq == kRingTrbs - 1) {
        // Link TRB back to ring start (toggle cycle).
        write_trb(&cmd[d->cmd_enq], d->cmd_pa, 0, (6u << 10) | (1u << 1) | d->cmd_pcs);
        d->cmd_enq = 0;
        d->cmd_pcs ^= 1u;
    }
    write_trb(&cmd[d->cmd_enq], param, status, type_flags | d->cmd_pcs);
    ++d->cmd_enq;
    xhci_mb();
    x_w32(d->db_base, 0); // Host Controller Command Doorbell

    XhciTrb ev{};
    for (uint32_t spin = 0; spin < 500000u; ++spin) {
        if (pop_event(d, &ev)) {
            const uint32_t etype = (ev.control >> 10) & 0x3Fu;
            if (etype == 33u) { // Command Completion Event
                const uint32_t cc = (ev.status >> 24) & 0xFFu;
                if (slot_out) *slot_out = static_cast<uint8_t>((ev.control >> 24) & 0xFFu);
                return cc == 1u; // Success
            }
        }
        if ((spin & 0x3FFFu) == 0x3FFFu) {
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 141));
        }
    }
    return false;
}

void queue_kbd_in_trb(XhciDev* d) {
    if (d->kbd_slot == 0) return;
    // EP1 IN transfer ring lives at ctx_va + 0xC00 (32 TRBs), report buffer at ctx_va + 0xF00.
    auto* ep1 = reinterpret_cast<volatile XhciTrb*>(d->ctx_va + 0xC00);
    const uint64_t ep1_pa = d->ctx_pa + 0xC00;
    const uint64_t buf_pa = d->ctx_pa + 0xF00;
    if (d->ep1_enq == 31u) {
        write_trb(&ep1[31], ep1_pa, 0, (6u << 10) | (1u << 1) | d->ep1_pcs);
        d->ep1_enq = 0;
        d->ep1_pcs ^= 1u;
    }
    // Normal TRB (type=1), IOC=1 (bit 5), 8-byte boot keyboard report.
    write_trb(&ep1[d->ep1_enq], buf_pa, 8u, (1u << 10) | (1u << 5) | d->ep1_pcs);
    ++d->ep1_enq;
    xhci_mb();
    x_w32(d->db_base + static_cast<uintptr_t>(d->kbd_slot) * 4u, 3u); // DCI 3 = EP1 IN
}

uint8_t usb_hid_to_ascii(uint8_t usage, bool shift) {
    if (usage >= 0x04 && usage <= 0x1D) {
        return static_cast<uint8_t>((shift ? 'A' : 'a') + (usage - 0x04));
    }
    static constexpr char kNum[]  = "1234567890";
    static constexpr char kNumS[] = "!@#$%^&*()";
    if (usage >= 0x1E && usage <= 0x27) {
        return static_cast<uint8_t>((shift ? kNumS : kNum)[usage - 0x1E]);
    }
    switch (usage) {
        case 0x28: return '\n';
        case 0x2A: return '\b';
        case 0x2B: return '\t';
        case 0x2C: return ' ';
        case 0x2D: return shift ? '_' : '-';
        case 0x2E: return shift ? '+' : '=';
        case 0x37: return shift ? '>' : '.';
        case 0x38: return shift ? '?' : '/';
        default:   return 0;
    }
}

void xhci_poll_hw(HidDev* self, abi::IoRing& /*ring*/, const EventSink& sink) {
    auto* d = reinterpret_cast<XhciDev*>(self);
    XhciTrb ev{};
    while (pop_event(d, &ev)) {
        const uint32_t etype = (ev.control >> 10) & 0x3Fu;
        const uint32_t dci   = (ev.control >> 16) & 0x1Fu;
        if (etype == 32u && dci == 3u) { // Transfer Event on EP1 IN
            const auto* rep = reinterpret_cast<const volatile uint8_t*>(d->ctx_va + 0xF00);
            const uint8_t mods = rep[0];
            const bool shift = (mods & 0x22u) != 0;
            for (int i = 0; i < 6; ++i) {
                const uint8_t k = rep[2 + i];
                if (k == 0) continue;
                bool was_down = false;
                for (int j = 0; j < 6; ++j) {
                    if (d->prev_keys[j] == k) { was_down = true; break; }
                }
                if (!was_down && sink.push_kbd) {
                    abi::InputEvent iev{};
                    iev.type  = static_cast<uint16_t>(abi::InputEvType::kKey);
                    iev.code  = k;
                    iev.value = 1;
                    iev.ascii = usb_hid_to_ascii(k, shift);
                    sink.push_kbd(sink.ctx, iev);
                }
            }
            for (int i = 0; i < 6; ++i) d->prev_keys[i] = rep[2 + i];
            queue_kbd_in_trb(d);
        }
    }
}

void xhci_feed_scancode(HidDev* self, uint8_t sc, const EventSink& sink) {
    auto* d = reinterpret_cast<XhciDev*>(self);
    if (d->ps2_fallback && d->ps2_fallback->feed_scancode) {
        d->ps2_fallback->feed_scancode(d->ps2_fallback, sc, sink);
    }
}

void xhci_feed_mouse_byte(HidDev* self, uint8_t b, const EventSink& sink) {
    auto* d = reinterpret_cast<XhciDev*>(self);
    if (d->ps2_fallback && d->ps2_fallback->feed_mouse_byte) {
        d->ps2_fallback->feed_mouse_byte(d->ps2_fallback, b, sink);
    }
}

} // namespace

HidDev* probe_xhci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (!pinfo.present || pinfo.mmio_va == 0) return nullptr;
    auto& d = g_xhci;
    d = XhciDev{};
    d.mmio = static_cast<uintptr_t>(pinfo.mmio_va);

    const uint32_t cap0 = x_r32(d.mmio + 0x00);
    const uint8_t caplen = static_cast<uint8_t>(cap0 & 0xFFu);
    if (caplen < 0x20 || caplen > 0x80) return nullptr;

    const uint32_t hcsparams1 = x_r32(d.mmio + 0x04);
    const uint32_t max_slots  = hcsparams1 & 0xFFu;
    const uint32_t max_ports  = (hcsparams1 >> 24) & 0xFFu;
    const uint32_t dboff      = x_r32(d.mmio + 0x14) & ~3u;
    const uint32_t rtsoff     = x_r32(d.mmio + 0x18) & ~0x1Fu;
    if (max_slots == 0 || max_ports == 0 || dboff >= 0x4000 || rtsoff >= 0x4000) return nullptr;

    d.op_base = d.mmio + caplen;
    d.db_base = d.mmio + dboff;
    d.rt_base = d.mmio + rtsoff;

    // 1. Halt and reset xHCI controller.
    x_w32(d.op_base + 0x00, x_r32(d.op_base + 0x00) & ~1u);
    for (uint32_t i = 0; i < 200000u && (x_r32(d.op_base + 0x04) & 1u) == 0; ++i) {}
    x_w32(d.op_base + 0x00, (1u << 1)); // HCRST
    for (uint32_t i = 0; i < 500000u &&
         ((x_r32(d.op_base + 0x00) & (1u << 1)) != 0 || (x_r32(d.op_base + 0x04) & (1u << 11)) != 0); ++i) {}
    if ((x_r32(d.op_base + 0x04) & (1u << 11)) != 0) return nullptr;

    // 2. Allocate DMA pages: DCBAA+ERST, Command Ring, Event Ring, Device/Input/EP rings.
    const uintptr_t base = xhci_dma_va_base();
    d.dcbaa_va = base + 0x0000;
    d.cmd_va   = base + 0x1000;
    d.evt_va   = base + 0x2000;
    d.ctx_va   = base + 0x3000;
    if (!xhci_alloc_dma(ring, d.dcbaa_va, &d.dcbaa_pa) ||
        !xhci_alloc_dma(ring, d.cmd_va,   &d.cmd_pa)   ||
        !xhci_alloc_dma(ring, d.evt_va,   &d.evt_pa)   ||
        !xhci_alloc_dma(ring, d.ctx_va,   &d.ctx_pa)) {
        return nullptr;
    }

    // 3. Program CONFIG, DCBAAP, CRCR, Interrupter 0 ERST/ERDP/ERSTBA, then Run.
    const uint32_t slots = (max_slots > 32u) ? 32u : max_slots;
    x_w32(d.op_base + 0x38, slots);
    x_w64(d.op_base + 0x30, d.dcbaa_pa);
    x_w64(d.op_base + 0x18, d.cmd_pa | 1ULL); // RCS=1

    auto* erst = reinterpret_cast<volatile XhciErstEntry*>(d.dcbaa_va + 0x800);
    erst->ring_base = abi::cpu_to_le64(d.evt_pa);
    erst->ring_size = abi::cpu_to_le32(kRingTrbs);
    erst->reserved  = 0;
    const uintptr_t ir0 = d.rt_base + 0x20u;
    x_w32(ir0 + 0x08, 1u);                        // ERSTSZ = 1
    x_w64(ir0 + 0x18, d.evt_pa);                  // ERDP
    x_w64(ir0 + 0x10, d.dcbaa_pa + 0x800u);       // ERSTBA
    x_w32(ir0 + 0x00, 2u);                        // IMAN.IE = 1

    x_w32(d.op_base + 0x00, (1u << 0) | (1u << 2)); // RS | INTE
    for (uint32_t i = 0; i < 200000u && (x_r32(d.op_base + 0x04) & 1u) != 0; ++i) {}
    if ((x_r32(d.op_base + 0x04) & 1u) != 0) return nullptr;

    // 4. Scan root hub ports for a connected USB device (e.g. usb-kbd) and enable + address it.
    for (uint32_t port = 0; port < max_ports && port < 16; ++port) {
        const uintptr_t portsc_addr = d.op_base + 0x400u + port * 0x10u;
        const uint32_t ps = x_r32(portsc_addr);
        if ((ps & 1u) == 0) continue; // Not connected (CCS=0)

        // Reset port (PR=1, preserve PP=bit9, clear RW1C status bits).
        x_w32(portsc_addr, (ps & 0x0E01C3E0u) | (1u << 4));
        for (uint32_t i = 0; i < 200000u && (x_r32(portsc_addr) & (1u << 1)) == 0; ++i) {}
        const uint32_t ps2 = x_r32(portsc_addr);
        if ((ps2 & (1u << 1)) == 0) continue; // PED=0
        const uint32_t speed = (ps2 >> 10) & 0xFu;

        uint8_t slot_id = 0;
        if (!submit_cmd(&d, ring, 0, 0, (9u << 10), &slot_id) || slot_id == 0) continue;

        // Layout inside ctx_va (4 KiB):
        // +0x000: Device Context (32B * 32 = 1024B)
        // +0x400: Input Context  (32B * 33 = 1056B)
        // +0x900: EP0 Transfer Ring (32 * 16B = 512B)
        // +0xC00: EP1 IN Transfer Ring (32 * 16B = 512B)
        // +0xF00: 8-byte HID Boot Keyboard Report
        auto* dcbaa = reinterpret_cast<volatile uint64_t*>(d.dcbaa_va);
        dcbaa[slot_id] = abi::cpu_to_le64(d.ctx_pa);

        auto* in_ctx = reinterpret_cast<volatile uint32_t*>(d.ctx_va + 0x400);
        // Input Control Context: Add Slot (bit 0) + EP0 (bit 1).
        in_ctx[1] = abi::cpu_to_le32((1u << 0) | (1u << 1));
        // Slot Context (offset +32B = dword 8): Context Entries=1, Speed, Root Hub Port (1-based).
        in_ctx[8] = abi::cpu_to_le32((1u << 27) | (speed << 20));
        in_ctx[9] = abi::cpu_to_le32((port + 1u) << 16);
        // EP0 Context (offset +64B = dword 16): CErr=3, EPType=4 (Control), MaxPacketSize, TR Dequeue Ptr.
        const uint32_t mps0 = (speed == 4u) ? 512u : ((speed == 3u) ? 64u : 8u);
        in_ctx[17] = abi::cpu_to_le32((3u << 1) | (4u << 3) | (mps0 << 16));
        const uint64_t ep0_pa = d.ctx_pa + 0x900u;
        in_ctx[18] = abi::cpu_to_le32(static_cast<uint32_t>((ep0_pa | 1ULL) & 0xFFFFFFFFu));
        in_ctx[19] = abi::cpu_to_le32(static_cast<uint32_t>(ep0_pa >> 32));
        in_ctx[20] = abi::cpu_to_le32(8u); // Average TRB length

        if (!submit_cmd(&d, ring, d.ctx_pa + 0x400u, 0,
                        (11u << 10) | (static_cast<uint32_t>(slot_id) << 24))) {
            continue;
        }

        // Configure Endpoint 1 IN (DCI=3, Interrupt IN, MaxPacketSize=8, Interval=4).
        in_ctx[1] = abi::cpu_to_le32((1u << 0) | (1u << 3)); // Add Slot + EP1 IN (DCI 3)
        in_ctx[8] = abi::cpu_to_le32((3u << 27) | (speed << 20)); // Context Entries = 3
        // DCI 3 context is at Input Context offset 4 * 32B = 128B = dword 32.
        in_ctx[32] = abi::cpu_to_le32(4u << 16); // Interval = 4
        in_ctx[33] = abi::cpu_to_le32((3u << 1) | (7u << 3) | (8u << 16)); // CErr=3, Interrupt IN (7), MPS=8
        const uint64_t ep1_pa = d.ctx_pa + 0xC00u;
        in_ctx[34] = abi::cpu_to_le32(static_cast<uint32_t>((ep1_pa | 1ULL) & 0xFFFFFFFFu));
        in_ctx[35] = abi::cpu_to_le32(static_cast<uint32_t>(ep1_pa >> 32));
        in_ctx[36] = abi::cpu_to_le32((8u << 16) | 8u); // Max ESIT Payload=8, Avg TRB len=8

        if (submit_cmd(&d, ring, d.ctx_pa + 0x400u, 0,
                       (12u << 10) | (static_cast<uint32_t>(slot_id) << 24))) {
            // Send SET_CONFIGURATION(1) on EP0 (Setup Stage + Status Stage).
            auto* ep0 = reinterpret_cast<volatile XhciTrb*>(d.ctx_va + 0x900u);
            // Setup packet: bmRequestType=0x00, bRequest=0x09 (SET_CONFIGURATION), wValue=1, wIndex=0, wLength=0.
            write_trb(&ep0[0], 0x0000000000010900ULL, 8u, (2u << 10) | (1u << 6) | 1u); // Setup + IDT + PCS
            write_trb(&ep0[1], 0ULL, 0u, (4u << 10) | (1u << 16) | (1u << 5) | 1u);     // Status IN + IOC + PCS
            d.ep0_enq = 2;
            xhci_mb();
            x_w32(d.db_base + static_cast<uintptr_t>(slot_id) * 4u, 1u); // DCI 1 = EP0
            d.kbd_slot = slot_id;
            queue_kbd_in_trb(&d);
            break;
        }
    }

    d.ps2_fallback = probe_ps2(ring);
    d.base.name = "xhci-usb";
    d.base.hw_present = true;
    d.base.kbd_irq = pinfo.irq;
    d.base.poll_hw = xhci_poll_hw;
    d.base.feed_scancode = xhci_feed_scancode;
    d.base.feed_mouse_byte = xhci_feed_mouse_byte;
    return &d.base;
}

} // namespace hid
