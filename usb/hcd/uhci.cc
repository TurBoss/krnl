// USB 1.1 UHCI host controller driver (control, interrupt, bulk)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb.h"

// Native UHCI 1.1 USB 1.1 Host Controller Driver (PCI cls=0C:03 prog_if=0x00, BAR4 I/O ports).
// Supports Intel PIIX3 / PIIX4 / ICH9 (QEMU piix3-usb-uhci, ich9-usb-uhci1).

namespace usb {

#if defined(__x86_64__) || defined(__i386__)
namespace {

constexpr uint16_t kUhciCmd     = 0x00;
constexpr uint16_t kUhciSts     = 0x02;
constexpr uint16_t kUhciIntr    = 0x04;
constexpr uint16_t kUhciFrNum   = 0x06;
constexpr uint16_t kUhciFrBase  = 0x08;
constexpr uint16_t kUhciSofMod  = 0x0C;
constexpr uint16_t kUhciPortSc1 = 0x10;

constexpr uint8_t kPidSetup = 0x2Du;
constexpr uint8_t kPidIn    = 0x69u;
constexpr uint8_t kPidOut   = 0xE1u;

struct alignas(16) UhciTd {
    uint32_t link;
    uint32_t ctrl_sts;
    uint32_t token;
    uint32_t buffer;
};
static_assert(sizeof(UhciTd) == 16);

struct alignas(16) UhciQh {
    uint32_t head;
    uint32_t elem;
    uint32_t pad[2];
};
static_assert(sizeof(UhciQh) == 16);

constexpr size_t kUhciMaxTds = 40;

// 2 contiguous 4 KiB pages (8 KiB total): Page 0 = 1024-entry Frame List, Page 1 = QH + TDs + buffers
struct UhciDmaMem {
    uint32_t frame_list[1024];     // Page 0: 0x0000..0x0FFF (4 KiB aligned)
    UhciQh   qh;                   // Page 1: 0x1000..0x100F
    UhciTd   tds[kUhciMaxTds];     // 0x1010..0x128F (40 * 16 = 640 B)
    UhciTd   intr_td;              // 0x1290..0x129F
    uint8_t  pad[96];              // 0x12A0..0x12FF
    uint8_t  setup_buf[8];         // 0x1300..0x1307
    uint8_t  pad2[56];             // 0x1308..0x133F
    uint8_t  data_buf[512];        // 0x1340..0x153F
    uint8_t  intr_buf[64];         // 0x1540..0x157F
    uint8_t  isoc_buf[512];        // 0x1580..0x177F
};
static_assert(sizeof(UhciDmaMem) <= 8192);

struct UhciDev {
    UsbHcd      base;
    uint16_t    io_base = 0;
    UhciDmaMem* dma = nullptr;
    uint32_t    dma_pa = 0;
};

inline uint16_t inw(uint16_t port) {
    uint16_t v = 0;
    asm volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline void outw(uint16_t port, uint16_t v) {
    asm volatile("outw %0, %1" : : "a"(v), "Nd"(port));
}
inline void outb(uint16_t port, uint8_t v) {
    asm volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
inline void outl(uint16_t port, uint32_t v) {
    asm volatile("outl %0, %1" : : "a"(v), "Nd"(port));
}

inline uint32_t dma_off(const UhciDev* d, const void* ptr) {
    return d->dma_pa + static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(ptr) - reinterpret_cast<uintptr_t>(d->dma));
}

inline void uhci_wait_frames(uint16_t io, uint32_t count) {
    uint16_t prev = inw(static_cast<uint16_t>(io + kUhciFrNum)) & 0x03FFu;
    uint32_t seen = 0;
    for (uint32_t spin = 0; spin < 500000u && seen < count; ++spin) {
        const uint16_t cur = inw(static_cast<uint16_t>(io + kUhciFrNum)) & 0x03FFu;
        if (cur != prev) { prev = cur; ++seen; }
    }
}

bool uhci_port_connected(UsbHcd* hcd, uint8_t port) {
    const auto* d = reinterpret_cast<const UhciDev*>(hcd);
    return port < hcd->num_ports && (inw(static_cast<uint16_t>(d->io_base + kUhciPortSc1 + port * 2u)) & 1u) != 0u;
}

bool uhci_port_reset(UsbHcd* hcd, uint8_t port, UsbSpeed* out_speed) {
    auto* d = reinterpret_cast<UhciDev*>(hcd);
    if (port >= d->base.num_ports) return false;
    const uint16_t psc = static_cast<uint16_t>(d->io_base + kUhciPortSc1 + port * 2u);

    if ((inw(psc) & 1u) == 0u) return false; // No device connected

    // Assert Port Reset (bit 9) for ~10 ms
    outw(psc, 0x0200u);
    uhci_wait_frames(d->io_base, 12u);
    // Clear Port Reset
    outw(psc, inw(psc) & static_cast<uint16_t>(~0x0200u));
    uhci_wait_frames(d->io_base, 2u);

    // Enable port (bit 2) and clear status-change bits (CSC=bit1, PEC=bit3)
    for (uint32_t tries = 0; tries < 20u; ++tries) {
        outw(psc, 0x000Eu);
        uhci_wait_frames(d->io_base, 1u);
        const uint16_t st = inw(psc);
        if ((st & 1u) == 0u) return false;
        if ((st & 4u) != 0u) {
            if (out_speed) *out_speed = ((st & 0x0100u) != 0u) ? UsbSpeed::kLow : UsbSpeed::kFull;
            return true;
        }
    }
    return false;
}

inline uint32_t uhci_token(uint8_t pid, uint8_t addr, uint8_t ep, uint32_t toggle, uint16_t len) {
    const uint32_t ml = (len == 0u) ? 0x7FFu : static_cast<uint32_t>((len - 1u) & 0x7FFu);
    return static_cast<uint32_t>(pid) |
           ((static_cast<uint32_t>(addr) & 0x7Fu) << 8) |
           ((static_cast<uint32_t>(ep) & 0x0Fu) << 15) |
           ((toggle & 1u) << 19) |
           (ml << 21);
}

int32_t uhci_control_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint16_t max_pkt,
                          const SetupPacket& setup, void* data, uint16_t len) {
    auto* d = reinterpret_cast<UhciDev*>(hcd);
    if (len > sizeof(d->dma->data_buf) || max_pkt == 0u) return -1;
    const bool dir_in = (setup.bmRequestType & 0x80u) != 0u;
    const size_t data_tds = (len > 0u) ? ((len + max_pkt - 1u) / max_pkt) : 0u;
    if (data_tds + 2u > kUhciMaxTds) return -1;

    const auto* sp = reinterpret_cast<const uint8_t*>(&setup);
    for (size_t i = 0; i < 8u; ++i) d->dma->setup_buf[i] = sp[i];
    if (!dir_in && data && len > 0u) {
        const auto* src = static_cast<const uint8_t*>(data);
        for (uint16_t i = 0; i < len; ++i) d->dma->data_buf[i] = src[i];
    }

    const uint32_t base_cs = (3u << 27) | (1u << 23) | ((speed == UsbSpeed::kLow) ? (1u << 26) : 0u);
    const uint32_t setup_pa = dma_off(d, d->dma->setup_buf);
    const uint32_t data_pa  = dma_off(d, d->dma->data_buf);
    size_t n = 0;

    // 1. SETUP TD
    d->dma->tds[n].link     = dma_off(d, &d->dma->tds[n + 1u]) | 4u; // depth-first
    d->dma->tds[n].ctrl_sts = base_cs;
    d->dma->tds[n].token    = uhci_token(kPidSetup, addr, 0u, 0u, 8u);
    d->dma->tds[n].buffer   = setup_pa;
    ++n;

    // 2. DATA TDs
    uint32_t tog = 1u;
    uint16_t rem = len, off = 0;
    while (rem > 0u) {
        const uint16_t chunk = (rem > max_pkt) ? max_pkt : rem;
        d->dma->tds[n].link     = dma_off(d, &d->dma->tds[n + 1u]) | 4u;
        d->dma->tds[n].ctrl_sts = base_cs | (dir_in ? (1u << 29) : 0u); // SPD on IN
        d->dma->tds[n].token    = uhci_token(dir_in ? kPidIn : kPidOut, addr, 0u, tog, chunk);
        d->dma->tds[n].buffer   = data_pa + off;
        tog ^= 1u;
        off = static_cast<uint16_t>(off + chunk);
        rem = static_cast<uint16_t>(rem - chunk);
        ++n;
    }

    // 3. STATUS TD
    const uint8_t st_pid = (len > 0u && dir_in) ? kPidOut : kPidIn;
    d->dma->tds[n].link     = 1u; // Terminate
    d->dma->tds[n].ctrl_sts = base_cs;
    d->dma->tds[n].token    = uhci_token(st_pid, addr, 0u, 1u, 0u);
    d->dma->tds[n].buffer   = 0u;
    const size_t last_idx = n++;

    // Link into QH
    usb_mb();
    d->dma->qh.elem = dma_off(d, &d->dma->tds[0]);
    usb_mb();

    bool ok = false;
    uint16_t prev_fr = inw(static_cast<uint16_t>(d->io_base + kUhciFrNum)) & 0x03FFu;
    uint32_t frames = 0;
    for (uint32_t spin = 0; spin < 2000000u; ++spin) {
        const uint32_t qel = *reinterpret_cast<volatile uint32_t*>(&d->dma->qh.elem);
        const uint32_t lcs = *reinterpret_cast<volatile uint32_t*>(&d->dma->tds[last_idx].ctrl_sts);
        if ((lcs & (1u << 23)) == 0u) {
            ok = ((lcs & 0x00760000u) == 0u);
            break;
        }
        if ((qel & 1u) != 0u) {
            ok = ((lcs & (1u << 23)) == 0u && (lcs & 0x00760000u) == 0u);
            break;
        }
        const uint16_t cur_fr = inw(static_cast<uint16_t>(d->io_base + kUhciFrNum)) & 0x03FFu;
        if (cur_fr != prev_fr) {
            prev_fr = cur_fr;
            if (++frames >= 50u) break;
        }
    }

    d->dma->qh.elem = 1u; // Unlink
    usb_mb();

    if (!ok) return -1;
    if (dir_in && data && len > 0u) {
        auto* dst = static_cast<uint8_t*>(data);
        for (uint16_t i = 0; i < len; ++i) dst[i] = d->dma->data_buf[i];
    }
    return static_cast<int32_t>(len);
}

int32_t uhci_intr_in(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num,
                     uint16_t max_pkt, uint8_t* toggle, void* buf, uint16_t len) {
    auto* d = reinterpret_cast<UhciDev*>(hcd);
    if (!buf || len == 0u || len > sizeof(d->dma->intr_buf)) return -1;
    if (len > max_pkt) len = max_pkt;

    const uint32_t tog = toggle ? (*toggle & 1u) : 0u;
    const uint32_t cs = (3u << 27) | (1u << 29) | (1u << 23) | ((speed == UsbSpeed::kLow) ? (1u << 26) : 0u);
    d->dma->intr_td.link     = 1u;
    d->dma->intr_td.ctrl_sts = cs;
    d->dma->intr_td.token    = uhci_token(kPidIn, addr, ep_num, tog, len);
    d->dma->intr_td.buffer   = dma_off(d, d->dma->intr_buf);
    usb_mb();

    d->dma->qh.elem = dma_off(d, &d->dma->intr_td);
    usb_mb();

    uint16_t prev_fr = inw(static_cast<uint16_t>(d->io_base + kUhciFrNum)) & 0x03FFu;
    uint32_t frames = 0;
    uint32_t final_cs = cs;
    for (uint32_t spin = 0; spin < 500000u; ++spin) {
        final_cs = *reinterpret_cast<volatile uint32_t*>(&d->dma->intr_td.ctrl_sts);
        if ((final_cs & (1u << 23)) == 0u) break;
        const uint16_t cur_fr = inw(static_cast<uint16_t>(d->io_base + kUhciFrNum)) & 0x03FFu;
        if (cur_fr != prev_fr) {
            prev_fr = cur_fr;
            if (++frames >= 3u) break;
        }
    }

    d->dma->qh.elem = 1u;
    usb_mb();
    if ((final_cs & (1u << 23)) != 0u) {
        uhci_wait_frames(d->io_base, 1u); // data may still arrive in the current frame
        final_cs = *reinterpret_cast<volatile uint32_t*>(&d->dma->intr_td.ctrl_sts);
    }

    if ((final_cs & (1u << 23)) != 0u) return 0; // NAK / idle
    if ((final_cs & 0x00760000u) != 0u) return -1; // Fatal error (ignore NAK bit 19)

    if (toggle) *toggle ^= 1u;
    const uint32_t al = final_cs & 0x7FFu;
    const uint16_t got = (al == 0x7FFu) ? 0u : static_cast<uint16_t>(al + 1u);
    auto* dst = static_cast<uint8_t*>(buf);
    for (uint16_t i = 0; i < got && i < len; ++i) dst[i] = d->dma->intr_buf[i];
    return static_cast<int32_t>(got);
}

int32_t uhci_isoc_out(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num,
                      uint16_t max_pkt, const void* buf, uint16_t len) {
    auto* d = reinterpret_cast<UhciDev*>(hcd);
    if (!buf || len == 0u || len > sizeof(d->dma->isoc_buf) || speed == UsbSpeed::kLow) return -1;
    if (len > max_pkt) len = max_pkt;

    const auto* src = static_cast<const uint8_t*>(buf);
    for (uint16_t i = 0; i < len; ++i) d->dma->isoc_buf[i] = src[i];

    const uint32_t qh_ptr = dma_off(d, &d->dma->qh) | 2u;
    d->dma->intr_td.link     = qh_ptr;
    d->dma->intr_td.ctrl_sts = (1u << 25) | (1u << 23); // IOS=1 | Active=1
    d->dma->intr_td.token    = uhci_token(kPidOut, addr, ep_num, 0u, len);
    d->dma->intr_td.buffer   = dma_off(d, d->dma->isoc_buf);
    usb_mb();

    const uint16_t slot = static_cast<uint16_t>((inw(static_cast<uint16_t>(d->io_base + kUhciFrNum)) + 2u) & 0x03FFu);
    d->dma->frame_list[slot] = dma_off(d, &d->dma->intr_td);
    usb_mb();

    uhci_wait_frames(d->io_base, 3u);
    d->dma->frame_list[slot] = qh_ptr;
    usb_mb();
    return static_cast<int32_t>(len);
}

int32_t uhci_bulk_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num, bool is_in,
                       uint16_t max_pkt, uint8_t* toggle, void* buf, uint32_t len) {
    auto* d = reinterpret_cast<UhciDev*>(hcd);
    if (len > 0 && !buf) return -1;
    if (max_pkt == 0) max_pkt = 64u;
    const uint32_t max_chunk = (max_pkt < sizeof(d->dma->intr_buf)) ? max_pkt : static_cast<uint32_t>(sizeof(d->dma->intr_buf));
    const uint8_t pid = is_in ? kPidIn : kPidOut;

    uint32_t done_bytes = 0;
    auto* user_p = static_cast<uint8_t*>(buf);
    while (done_bytes < len) {
        const uint32_t chunk = (len - done_bytes > max_chunk) ? max_chunk : (len - done_bytes);
        if (!is_in) {
            for (uint32_t i = 0; i < chunk; ++i) d->dma->intr_buf[i] = user_p[done_bytes + i];
        }
        const uint32_t tog = toggle ? (*toggle & 1u) : 0u;
        const uint32_t cs = (3u << 27) | (1u << 29) | (1u << 23) | ((speed == UsbSpeed::kLow) ? (1u << 26) : 0u);
        d->dma->intr_td.link     = 1u;
        d->dma->intr_td.ctrl_sts = cs;
        d->dma->intr_td.token    = uhci_token(pid, addr, ep_num, tog, static_cast<uint16_t>(chunk));
        d->dma->intr_td.buffer   = dma_off(d, d->dma->intr_buf);
        usb_mb();

        d->dma->qh.elem = dma_off(d, &d->dma->intr_td);
        usb_mb();

        uint16_t prev_fr = inw(static_cast<uint16_t>(d->io_base + kUhciFrNum)) & 0x03FFu;
        uint32_t frames = 0;
        uint32_t final_cs = cs;
        for (uint32_t spin = 0; spin < 2000000u; ++spin) {
            final_cs = *reinterpret_cast<volatile uint32_t*>(&d->dma->intr_td.ctrl_sts);
            if ((final_cs & (1u << 23)) == 0u) break;
            const uint16_t cur_fr = inw(static_cast<uint16_t>(d->io_base + kUhciFrNum)) & 0x03FFu;
            if (cur_fr != prev_fr) {
                prev_fr = cur_fr;
                if (++frames >= 100u) break;
            }
        }
        d->dma->qh.elem = 1u;
        usb_mb();

        if ((final_cs & (1u << 23)) != 0u || (final_cs & 0x00760000u) != 0u) return -1;
        if (toggle) *toggle ^= 1u;

        const uint32_t al = final_cs & 0x7FFu;
        const uint32_t got = (al == 0x7FFu) ? 0u : (al + 1u);
        if (is_in) {
            for (uint32_t i = 0; i < got && i < chunk; ++i) user_p[done_bytes + i] = d->dma->intr_buf[i];
        }
        done_bytes += got;
        if (got < chunk) break;
    }
    return static_cast<int32_t>(done_bytes);
}

void uhci_stop(UsbHcd* hcd) {
    auto* d = reinterpret_cast<UhciDev*>(hcd);
    outw(static_cast<uint16_t>(d->io_base + kUhciCmd), 0x0000u);
    usb_sleep_ms(*hcd->ring, 10u);
    outw(static_cast<uint16_t>(d->io_base + kUhciCmd), 0x0002u); // HCRESET
    usb_dma_free(reinterpret_cast<uintptr_t>(d->dma));
    usr::free(d);
}

} // namespace

UsbHcd* probe_uhci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.prog_if != kProgIfUhci || abi::pci_bar_port(pinfo, 4) == 0) {
        return nullptr;
    }

    usr::init_heap(&ring);
    auto* dev = static_cast<UhciDev*>(usr::malloc(sizeof(UhciDev)));
    if (!dev) return nullptr;
    UhciDev& d = *dev;
    d = UhciDev{};
    d.base.ring = &ring;
    d.io_base = static_cast<uint16_t>(abi::pci_bar_port(pinfo, 4) & 0xFFFEu);

    // Allocate 8 KiB contiguous <4 GiB DMA memory (Page 0 = Frame List, Page 1 = QH/TDs/buffers)
    uint64_t pa = 0;
    const uintptr_t va = usb_dma_alloc(ring, 8192u, &pa, d.base.dma_limit);
    if (!va) {
        usr::free(&d);
        return nullptr;
    }

    d.dma    = reinterpret_cast<UhciDmaMem*>(va);
    d.dma_pa = static_cast<uint32_t>(pa);

    // Global Reset, then Host Controller Reset
    outw(static_cast<uint16_t>(d.io_base + kUhciCmd), 0x0004u); // GRESET
    usb_delay(ring, 4u);
    outw(static_cast<uint16_t>(d.io_base + kUhciCmd), 0x0000u);
    outw(static_cast<uint16_t>(d.io_base + kUhciCmd), 0x0002u); // HCRESET
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((inw(static_cast<uint16_t>(d.io_base + kUhciCmd)) & 0x0002u) == 0u) break;
    }

    // Initialize QH and point all 1024 Frame List entries to it
    d.dma->qh.head = 1u; // Terminate
    d.dma->qh.elem = 1u; // Terminate
    const uint32_t qh_ptr = dma_off(&d, &d.dma->qh) | 2u; // QH select bit
    for (size_t i = 0; i < 1024u; ++i) d.dma->frame_list[i] = qh_ptr;
    usb_mb();

    outw(static_cast<uint16_t>(d.io_base + kUhciIntr),   0x0000u);
    outw(static_cast<uint16_t>(d.io_base + kUhciFrNum),  0x0000u);
    outl(static_cast<uint16_t>(d.io_base + kUhciFrBase), d.dma_pa);
    outb(static_cast<uint16_t>(d.io_base + kUhciSofMod), 64u);
    outw(static_cast<uint16_t>(d.io_base + kUhciSts),    0xFFFFu);
    outw(static_cast<uint16_t>(d.io_base + kUhciCmd),    0x00C1u); // MAXP=64 | CF | RS

    d.base.name         = "uhci-usb";
    d.base.num_ports    = 2u;
    d.base.port_connected = uhci_port_connected;
    d.base.port_reset   = uhci_port_reset;
    d.base.control_xfer = uhci_control_xfer;
    d.base.intr_in      = uhci_intr_in;
    d.base.isoc_out     = uhci_isoc_out;
    d.base.stop         = uhci_stop;
    d.base.bulk_xfer    = uhci_bulk_xfer;
    return &d.base;
}
#else
UsbHcd* probe_uhci_pci(abi::IoRing& /*ring*/, const abi::PciDevInfo& /*pinfo*/) {
    return nullptr;
}
#endif

} // namespace usb
