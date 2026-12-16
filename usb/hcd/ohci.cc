// USB 1.1 OHCI host controller driver (control, interrupt, bulk)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb.h"

// Native OHCI 1.0a USB 1.1 Host Controller Driver (PCI cls=0C:03 prog_if=0x10).
// Supports Apple PowerMac Mac99 KeyLargo (106b:0019/003f), QEMU pci-ohci, and NVIDIA nForce3 (10de:00e7).
// Endian-clean (little-endian MMIO & descriptors on both LE x86/ARM/RISC-V and BE PowerPC).

namespace usb {
namespace {

constexpr uintptr_t kOhciRevision     = 0x00;
constexpr uintptr_t kOhciControl      = 0x04;
constexpr uintptr_t kOhciCmdStatus    = 0x08;
constexpr uintptr_t kOhciIntrStatus   = 0x0C;
constexpr uintptr_t kOhciIntrDisable  = 0x14;
constexpr uintptr_t kOhciHcca         = 0x18;
constexpr uintptr_t kOhciCtrlHeadEd   = 0x20;
constexpr uintptr_t kOhciCtrlCurEd    = 0x24;
constexpr uintptr_t kOhciBulkHeadEd   = 0x28;
constexpr uintptr_t kOhciFmInterval   = 0x34;
constexpr uintptr_t kOhciPeriodicSt   = 0x40;
constexpr uintptr_t kOhciRhDescA      = 0x48;
constexpr uintptr_t kOhciRhStatus     = 0x50;
constexpr uintptr_t kOhciRhPortStatus = 0x54;

constexpr uint32_t kOhciCtrlPle  = 1u << 2;
constexpr uint32_t kOhciCtrlIe   = 1u << 3;
constexpr uint32_t kOhciCtrlCle  = 1u << 4;
constexpr uint32_t kOhciCtrlOper = 2u << 6;
constexpr uint32_t kOhciCtrlIr   = 1u << 8;

constexpr uint32_t kOhciCmdHcr   = 1u << 0;
constexpr uint32_t kOhciCmdClf   = 1u << 1;
constexpr uint32_t kOhciCmdOcr   = 1u << 3;

constexpr uint32_t kOhciIntrSf   = 1u << 2;

struct [[gnu::packed]] OhciHcca {
    uint32_t int_table[32];
    uint16_t frame_num;
    uint16_t pad1;
    uint32_t done_head;
    uint8_t  reserved[120];
};
static_assert(sizeof(OhciHcca) == 256);

struct [[gnu::packed]] OhciEd {
    uint32_t flags;
    uint32_t tail_p;
    uint32_t head_p;
    uint32_t next_ed;
};
static_assert(sizeof(OhciEd) == 16);

struct [[gnu::packed]] OhciTd {
    uint32_t flags;
    uint32_t cbp;
    uint32_t next_td;
    uint32_t be;
};
static_assert(sizeof(OhciTd) == 16);

struct [[gnu::packed]] OhciIsoTd {
    uint32_t flags;
    uint32_t bp0;
    uint32_t next_td;
    uint32_t be;
    uint16_t offset_psw[8];
};
static_assert(sizeof(OhciIsoTd) == 32);

constexpr size_t kOhciMaxCtrlTds = 40;

struct OhciDmaPage {
    OhciHcca  hcca;                     // 0x000..0x0FF (256-byte aligned)
    OhciEd    ctrl_ed;                  // 0x100..0x10F
    OhciEd    intr_ed;                  // 0x110..0x11F
    OhciTd    dummy_td;                 // 0x120..0x12F
    OhciTd    intr_dummy_td;            // 0x130..0x13F
    OhciTd    ctrl_tds[kOhciMaxCtrlTds];// 0x140..0x3BF (40 * 16 = 640 B)
    OhciTd    intr_td;                  // 0x3C0..0x3CF
    OhciEd    isoc_ed;                  // 0x3D0..0x3DF
    uint8_t   pad[32];                  // 0x3E0..0x3FF (32-byte align IsoTD)
    OhciIsoTd isoc_td;                  // 0x400..0x41F
    OhciIsoTd isoc_dummy_td;            // 0x420..0x43F
    uint8_t   setup_buf[8];             // 0x440..0x447
    uint8_t   pad2[56];                 // 0x448..0x47F
    uint8_t   data_buf[512];            // 0x480..0x67F
    uint8_t   intr_buf[64];             // 0x680..0x6BF
    uint8_t   isoc_buf[512];            // 0x6C0..0x8BF
};
static_assert(sizeof(OhciDmaPage) <= 4096);

struct OhciDev {
    UsbHcd       base;
    uintptr_t    mmio = 0;
    OhciDmaPage* dma = nullptr;
    uint32_t     dma_pa = 0;
};

inline uint32_t r32(uintptr_t base, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(base + off));
}
inline void w32(uintptr_t base, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_le32(v);
    usb_mb();
}

inline uint32_t dma_off(const OhciDev* d, const void* ptr) {
    return d->dma_pa + static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(ptr) - reinterpret_cast<uintptr_t>(d->dma));
}

bool ohci_port_connected(UsbHcd* hcd, uint8_t port) {
    const auto* d = reinterpret_cast<const OhciDev*>(hcd);
    return port < hcd->num_ports && (r32(d->mmio, kOhciRhPortStatus + static_cast<uintptr_t>(port) * 4u) & 1u) != 0u;
}

bool ohci_port_reset(UsbHcd* hcd, uint8_t port, UsbSpeed* out_speed) {
    auto* d = reinterpret_cast<OhciDev*>(hcd);
    if (port >= d->base.num_ports) return false;
    const uintptr_t reg = kOhciRhPortStatus + static_cast<uintptr_t>(port) * 4u;

    // Power port and check CCS (bit 0)
    w32(d->mmio, reg, 1u << 8); // SetPortPower
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(d->mmio, reg) & 1u) != 0u) break;
    }
    if ((r32(d->mmio, reg) & 1u) == 0u) return false;

    // Clear CSC, issue Port Reset (PRS = bit 4)
    w32(d->mmio, reg, 1u << 16);
    w32(d->mmio, reg, 1u << 4);
    for (uint32_t spin = 0; spin < 500000u; ++spin) {
        const uint32_t st = r32(d->mmio, reg);
        if ((st & (1u << 20)) != 0u || (st & (1u << 4)) == 0u) break;
    }
    w32(d->mmio, reg, (1u << 20) | (1u << 16)); // Clear PRSC & CSC
    w32(d->mmio, reg, 1u << 1);                 // SetPortEnable

    const uint32_t st = r32(d->mmio, reg);
    if ((st & 1u) == 0u || (st & 2u) == 0u) return false;
    if (out_speed) *out_speed = ((st & (1u << 9)) != 0u) ? UsbSpeed::kLow : UsbSpeed::kFull;
    return true;
}

int32_t ohci_control_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint16_t max_pkt,
                          const SetupPacket& setup, void* data, uint16_t len) {
    auto* d = reinterpret_cast<OhciDev*>(hcd);
    if (len > sizeof(d->dma->data_buf) || max_pkt == 0u) return -1;
    const bool dir_in = (setup.bmRequestType & 0x80u) != 0u;
    const size_t data_tds = (len > 0u) ? ((len + max_pkt - 1u) / max_pkt) : 0u;
    if (data_tds + 2u > kOhciMaxCtrlTds) return -1;

    // Copy SETUP packet and optional OUT data into DMA page
    const auto* sp = reinterpret_cast<const uint8_t*>(&setup);
    for (size_t i = 0; i < 8u; ++i) d->dma->setup_buf[i] = sp[i];
    if (!dir_in && data && len > 0u) {
        const auto* src = static_cast<const uint8_t*>(data);
        for (uint16_t i = 0; i < len; ++i) d->dma->data_buf[i] = src[i];
    }

    auto set_td = [&](size_t idx, uint32_t dp, uint32_t toggle, uint32_t cbp, uint32_t be, uint32_t next_pa) {
        OhciTd& td = d->dma->ctrl_tds[idx];
        const uint32_t flags = (0xFu << 28) | ((2u | (toggle & 1u)) << 24) |
                               (7u << 21) | (dp << 19) | (1u << 18); // R=1, DI=7, CC=NotAccessed
        td.flags   = abi::cpu_to_le32(flags);
        td.cbp     = abi::cpu_to_le32(cbp);
        td.next_td = abi::cpu_to_le32(next_pa);
        td.be      = abi::cpu_to_le32(be);
    };

    const uint32_t dummy_pa = dma_off(d, &d->dma->dummy_td);
    const uint32_t setup_pa = dma_off(d, d->dma->setup_buf);
    const uint32_t data_pa  = dma_off(d, d->dma->data_buf);
    size_t n = 0;

    // 1. SETUP TD (DATA0, DP=0)
    set_td(n, 0u, 0u, setup_pa, setup_pa + 7u, dma_off(d, &d->dma->ctrl_tds[n + 1u]));
    ++n;

    // 2. DATA TDs (DATA1, DATA0, ...)
    uint32_t tog = 1u;
    uint16_t rem = len, off = 0;
    while (rem > 0u) {
        const uint16_t chunk = (rem > max_pkt) ? max_pkt : rem;
        set_td(n, dir_in ? 2u : 1u, tog, data_pa + off, data_pa + off + chunk - 1u,
               dma_off(d, &d->dma->ctrl_tds[n + 1u]));
        tog ^= 1u;
        off = static_cast<uint16_t>(off + chunk);
        rem = static_cast<uint16_t>(rem - chunk);
        ++n;
    }

    // 3. STATUS TD (DATA1, opposite direction, 0 bytes)
    const uint32_t status_dp = (len > 0u && dir_in) ? 1u : 2u;
    set_td(n, status_dp, 1u, 0u, 0u, dummy_pa);
    const size_t last_idx = n++;

    // Configure Control ED
    const uint32_t ed_flags = (static_cast<uint32_t>(addr) & 0x7Fu) |
                              (0u << 7) |
                              (0u << 11) |
                              ((speed == UsbSpeed::kLow ? 1u : 0u) << 13) |
                              ((static_cast<uint32_t>(max_pkt) & 0x7FFu) << 16);
    d->dma->ctrl_ed.flags   = abi::cpu_to_le32(ed_flags | (1u << 14)); // sKip=1 while linking
    d->dma->ctrl_ed.tail_p  = abi::cpu_to_le32(dummy_pa);
    d->dma->ctrl_ed.head_p  = abi::cpu_to_le32(dma_off(d, &d->dma->ctrl_tds[0]));
    d->dma->ctrl_ed.next_ed = 0u;
    usb_mb();
    d->dma->ctrl_ed.flags   = abi::cpu_to_le32(ed_flags); // Clear sKip
    usb_mb();

    w32(d->mmio, kOhciCtrlHeadEd, dma_off(d, &d->dma->ctrl_ed));
    w32(d->mmio, kOhciCtrlCurEd,  0u);
    w32(d->mmio, kOhciCmdStatus,  kOhciCmdClf);

    // Poll until HeadP == TailP or Halted (bit 0 of HeadP), bounded by ~50 SOF frames
    w32(d->mmio, kOhciIntrStatus, kOhciIntrSf);
    uint32_t frames = 0;
    bool ok = false;
    for (uint32_t spin = 0; spin < 2000000u; ++spin) {
        const uint32_t hp = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->ctrl_ed.head_p));
        if ((hp & 1u) != 0u) break; // Halted (error)
        if ((hp & ~0xFu) == dummy_pa) { ok = true; break; }
        if ((r32(d->mmio, kOhciIntrStatus) & kOhciIntrSf) != 0u) {
            w32(d->mmio, kOhciIntrStatus, kOhciIntrSf);
            if (++frames >= 50u) break;
        }
    }

    // Stop ED
    d->dma->ctrl_ed.flags = abi::cpu_to_le32(ed_flags | (1u << 14));
    usb_mb();

    if (!ok) return -1;
    const uint32_t st_cc = (abi::le32_to_cpu(d->dma->ctrl_tds[last_idx].flags) >> 28) & 0xFu;
    if (st_cc != 0u) return -1;

    if (dir_in && data && len > 0u) {
        auto* dst = static_cast<uint8_t*>(data);
        for (uint16_t i = 0; i < len; ++i) dst[i] = d->dma->data_buf[i];
    }
    return static_cast<int32_t>(len);
}

int32_t ohci_intr_in(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num,
                     uint16_t max_pkt, uint8_t* toggle, void* buf, uint16_t len) {
    auto* d = reinterpret_cast<OhciDev*>(hcd);
    if (!buf || len == 0u || len > sizeof(d->dma->intr_buf)) return -1;
    if (len > max_pkt) len = max_pkt;

    const uint32_t dummy_pa = dma_off(d, &d->dma->intr_dummy_td);
    const uint32_t td_pa    = dma_off(d, &d->dma->intr_td);
    const uint32_t buf_pa   = dma_off(d, d->dma->intr_buf);
    const uint32_t tog      = toggle ? (*toggle & 1u) : 0u;

    const uint32_t td_flags = (0xFu << 28) | ((2u | tog) << 24) | (7u << 21) | (2u << 19) | (1u << 18);
    d->dma->intr_td.flags   = abi::cpu_to_le32(td_flags);
    d->dma->intr_td.cbp     = abi::cpu_to_le32(buf_pa);
    d->dma->intr_td.next_td = abi::cpu_to_le32(dummy_pa);
    d->dma->intr_td.be      = abi::cpu_to_le32(buf_pa + len - 1u);

    const uint32_t ed_flags = (static_cast<uint32_t>(addr) & 0x7Fu) |
                              ((static_cast<uint32_t>(ep_num) & 0xFu) << 7) |
                              (2u << 11) | // D = IN
                              ((speed == UsbSpeed::kLow ? 1u : 0u) << 13) |
                              ((static_cast<uint32_t>(max_pkt) & 0x7FFu) << 16);
    d->dma->intr_ed.flags   = abi::cpu_to_le32(ed_flags | (1u << 14));
    d->dma->intr_ed.tail_p  = abi::cpu_to_le32(dummy_pa);
    d->dma->intr_ed.head_p  = abi::cpu_to_le32(td_pa);
    d->dma->intr_ed.next_ed = abi::cpu_to_le32(dma_off(d, &d->dma->isoc_ed));
    usb_mb();
    d->dma->intr_ed.flags   = abi::cpu_to_le32(ed_flags);
    usb_mb();

    // Wait up to 2 SOF frames (~2 ms) for Interrupt-IN data; if NAK, cancel cleanly and return 0.
    w32(d->mmio, kOhciIntrStatus, kOhciIntrSf);
    uint32_t frames = 0;
    bool done = false;
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        const uint32_t hp = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->intr_ed.head_p));
        if ((hp & ~0xFu) == dummy_pa || (hp & 1u) != 0u) {
            done = true;
            break;
        }
        if ((r32(d->mmio, kOhciIntrStatus) & kOhciIntrSf) != 0u) {
            w32(d->mmio, kOhciIntrStatus, kOhciIntrSf);
            if (++frames >= 2u) break;
        }
    }

    d->dma->intr_ed.flags  = abi::cpu_to_le32(ed_flags | (1u << 14));
    usb_mb();
    if (!done) {
        // The controller honours the skip bit from the next frame on; data may still arrive in this one.
        w32(d->mmio, kOhciIntrStatus, kOhciIntrSf);
        for (uint32_t spin = 0; spin < 200000u && (r32(d->mmio, kOhciIntrStatus) & kOhciIntrSf) == 0u; ++spin) {}
        const uint32_t hp = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->intr_ed.head_p));
        done = (hp & ~0xFu) == dummy_pa || (hp & 1u) != 0u;
    }
    d->dma->intr_ed.head_p = abi::cpu_to_le32(dummy_pa);
    usb_mb();

    if (!done) return 0; // NAK / no event
    const uint32_t final_flags = abi::le32_to_cpu(d->dma->intr_td.flags);
    const uint32_t cc = (final_flags >> 28) & 0xFu;
    if (cc != 0u && cc != 9u) return -1; // 0 = NoError, 9 = DataUnderrun (short packet)

    if (toggle) *toggle ^= 1u;
    const uint32_t final_cbp = abi::le32_to_cpu(d->dma->intr_td.cbp);
    const uint16_t got = (final_cbp == 0u) ? len : static_cast<uint16_t>(final_cbp - buf_pa);
    auto* dst = static_cast<uint8_t*>(buf);
    for (uint16_t i = 0; i < got && i < len; ++i) dst[i] = d->dma->intr_buf[i];
    return static_cast<int32_t>(got);
}

int32_t ohci_bulk_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num, bool is_in,
                       uint16_t max_pkt, uint8_t* toggle, void* buf, uint32_t len) {
    auto* d = reinterpret_cast<OhciDev*>(hcd);
    if (len > 0 && !buf) return -1;
    if (max_pkt == 0) max_pkt = 64u;
    const uint32_t max_chunk = (max_pkt < sizeof(d->dma->intr_buf)) ? max_pkt : static_cast<uint32_t>(sizeof(d->dma->intr_buf));
    const uint32_t dummy_pa = dma_off(d, &d->dma->intr_dummy_td);
    const uint32_t td_pa    = dma_off(d, &d->dma->intr_td);
    const uint32_t buf_pa   = dma_off(d, d->dma->intr_buf);
    const uint32_t dir_code = is_in ? 2u : 1u; // 2=IN, 1=OUT
    const uint32_t ed_flags = (static_cast<uint32_t>(addr) & 0x7Fu) |
                              ((static_cast<uint32_t>(ep_num) & 0xFu) << 7) |
                              (dir_code << 11) |
                              ((speed == UsbSpeed::kLow ? 1u : 0u) << 13) |
                              ((static_cast<uint32_t>(max_pkt) & 0x7FFu) << 16);

    uint32_t done_bytes = 0;
    auto* user_p = static_cast<uint8_t*>(buf);
    while (done_bytes < len) {
        const uint32_t chunk = (len - done_bytes > max_chunk) ? max_chunk : (len - done_bytes);
        if (!is_in) {
            for (uint32_t i = 0; i < chunk; ++i) d->dma->intr_buf[i] = user_p[done_bytes + i];
        }
        const uint32_t tog = toggle ? (*toggle & 1u) : 0u;
        const uint32_t td_flags = (0xFu << 28) | ((2u | tog) << 24) | (7u << 21) | (dir_code << 19) | (1u << 18);
        d->dma->intr_td.flags   = abi::cpu_to_le32(td_flags);
        d->dma->intr_td.cbp     = abi::cpu_to_le32(buf_pa);
        d->dma->intr_td.next_td = abi::cpu_to_le32(dummy_pa);
        d->dma->intr_td.be      = abi::cpu_to_le32(buf_pa + chunk - 1u);

        d->dma->intr_ed.flags   = abi::cpu_to_le32(ed_flags | (1u << 14));
        d->dma->intr_ed.tail_p  = abi::cpu_to_le32(dummy_pa);
        d->dma->intr_ed.head_p  = abi::cpu_to_le32(td_pa);
        d->dma->intr_ed.next_ed = abi::cpu_to_le32(dma_off(d, &d->dma->isoc_ed));
        usb_mb();
        d->dma->intr_ed.flags   = abi::cpu_to_le32(ed_flags);
        usb_mb();

        w32(d->mmio, kOhciIntrStatus, kOhciIntrSf);
        uint32_t frames = 0;
        bool ok = false;
        for (uint32_t spin = 0; spin < 2000000u; ++spin) {
            const uint32_t hp = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->intr_ed.head_p));
            if ((hp & ~0xFu) == dummy_pa || (hp & 1u) != 0u) { ok = true; break; }
            if ((r32(d->mmio, kOhciIntrStatus) & kOhciIntrSf) != 0u) {
                w32(d->mmio, kOhciIntrStatus, kOhciIntrSf);
                if (++frames >= 100u) break;
            }
        }
        d->dma->intr_ed.flags  = abi::cpu_to_le32(ed_flags | (1u << 14));
        d->dma->intr_ed.head_p = abi::cpu_to_le32(dummy_pa);
        usb_mb();
        if (!ok) return -1;

        const uint32_t cc = (abi::le32_to_cpu(d->dma->intr_td.flags) >> 28) & 0xFu;
        if (cc != 0u && cc != 9u) return -1;
        if (toggle) *toggle ^= 1u;

        const uint32_t final_cbp = abi::le32_to_cpu(d->dma->intr_td.cbp);
        const uint32_t got = (final_cbp == 0u) ? chunk : (final_cbp - buf_pa);
        if (is_in) {
            for (uint32_t i = 0; i < got && i < chunk; ++i) user_p[done_bytes + i] = d->dma->intr_buf[i];
        }
        done_bytes += got;
        if (got < chunk) break;
    }
    return static_cast<int32_t>(done_bytes);
}

int32_t ohci_isoc_out(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num,
                      uint16_t max_pkt, const void* buf, uint16_t len) {
    auto* d = reinterpret_cast<OhciDev*>(hcd);
    if (!buf || len == 0u || len > sizeof(d->dma->isoc_buf) || speed == UsbSpeed::kLow) return -1;
    if (len > max_pkt) len = max_pkt;

    const auto* src = static_cast<const uint8_t*>(buf);
    for (uint16_t i = 0; i < len; ++i) d->dma->isoc_buf[i] = src[i];

    const uint32_t bp0      = dma_off(d, d->dma->isoc_buf);
    const uint32_t dummy_pa = dma_off(d, &d->dma->isoc_dummy_td);
    const uint32_t td_pa    = dma_off(d, &d->dma->isoc_td);
    const uint16_t cur_fn   = abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(&d->dma->hcca.frame_num));
    const uint16_t sf       = static_cast<uint16_t>(cur_fn + 2u);

    d->dma->isoc_td.flags         = abi::cpu_to_le32((0xFu << 28) | (0u << 24) | (7u << 21) | sf); // FC=0 (1 pkt)
    d->dma->isoc_td.bp0           = abi::cpu_to_le32(bp0 & ~0x0FFFu);
    d->dma->isoc_td.next_td       = abi::cpu_to_le32(dummy_pa);
    d->dma->isoc_td.be            = abi::cpu_to_le32(bp0 + len - 1u);
    d->dma->isoc_td.offset_psw[0] = abi::cpu_to_le16(static_cast<uint16_t>((0xEu << 12) | (bp0 & 0x0FFFu)));

    // Isochronous ED: F=1 (bit 15), D=1 (OUT, bits 12:11)
    const uint32_t ed_flags = (static_cast<uint32_t>(addr) & 0x7Fu) |
                              ((static_cast<uint32_t>(ep_num) & 0xFu) << 7) |
                              (1u << 11) | (1u << 15) |
                              ((static_cast<uint32_t>(max_pkt) & 0x7FFu) << 16);
    d->dma->isoc_ed.flags   = abi::cpu_to_le32(ed_flags | (1u << 14));
    d->dma->isoc_ed.tail_p  = abi::cpu_to_le32(dummy_pa);
    d->dma->isoc_ed.head_p  = abi::cpu_to_le32(td_pa);
    d->dma->isoc_ed.next_ed = 0u;
    usb_mb();
    d->dma->isoc_ed.flags   = abi::cpu_to_le32(ed_flags);
    usb_mb();

    // Wait up to 4 SOF frames (~4 ms) for the 1-frame Isochronous TD to retire
    w32(d->mmio, kOhciIntrStatus, kOhciIntrSf);
    uint32_t frames = 0;
    for (uint32_t spin = 0; spin < 400000u; ++spin) {
        const uint32_t hp = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->isoc_ed.head_p));
        if ((hp & ~0xFu) == dummy_pa || (hp & 1u) != 0u) break;
        if ((r32(d->mmio, kOhciIntrStatus) & kOhciIntrSf) != 0u) {
            w32(d->mmio, kOhciIntrStatus, kOhciIntrSf);
            if (++frames >= 4u) break;
        }
    }

    d->dma->isoc_ed.flags  = abi::cpu_to_le32(ed_flags | (1u << 14));
    d->dma->isoc_ed.head_p = abi::cpu_to_le32(dummy_pa);
    usb_mb();
    return static_cast<int32_t>(len);
}

void ohci_stop(UsbHcd* hcd) {
    auto* d = reinterpret_cast<OhciDev*>(hcd);
    w32(d->mmio, kOhciControl, 0u); // UsbReset: no list processing
    w32(d->mmio, kOhciCmdStatus, kOhciCmdHcr);
    usb_sleep_ms(*hcd->ring, 10u);
    usb_dma_free(reinterpret_cast<uintptr_t>(d->dma));
    usr::free(d);
}

} // namespace

UsbHcd* probe_ohci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (abi::pci_bar_va(pinfo, 0) == 0 || pinfo.prog_if != kProgIfOhci) return nullptr;

    usr::init_heap(&ring);
    auto* dev = static_cast<OhciDev*>(usr::malloc(sizeof(OhciDev)));
    if (!dev) return nullptr;
    OhciDev& d = *dev;
    d = OhciDev{};
    d.base.ring = &ring;
    d.mmio = abi::pci_bar_va(pinfo, 0);

    // Check OHCI revision (low byte should be 0x10)
    const uint32_t rev = r32(d.mmio, kOhciRevision);
    if ((rev & 0xFFu) != 0x10u) {
        usr::free(&d);
        return nullptr;
    }

    // Allocate 4 KiB contiguous <4 GiB DMA page for HCCA + EDs + TDs + buffers
    uint64_t pa = 0;
    const uintptr_t va = usb_dma_alloc(ring, 4096u, &pa, d.base.dma_limit);
    if (!va) {
        usr::free(&d);
        return nullptr;
    }

    d.dma    = reinterpret_cast<OhciDmaPage*>(va);
    d.dma_pa = static_cast<uint32_t>(pa);

    // Request ownership from SMM if IR bit is set
    if ((r32(d.mmio, kOhciControl) & kOhciCtrlIr) != 0u) {
        w32(d.mmio, kOhciCmdStatus, kOhciCmdOcr);
        for (uint32_t spin = 0; spin < 200000u; ++spin) {
            if ((r32(d.mmio, kOhciControl) & kOhciCtrlIr) == 0u) break;
        }
    }

    // Software reset OHCI controller
    w32(d.mmio, kOhciIntrDisable, 0xFFFFFFFFu);
    w32(d.mmio, kOhciCmdStatus,   kOhciCmdHcr);
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((r32(d.mmio, kOhciCmdStatus) & kOhciCmdHcr) == 0u) break;
    }

    // Link Periodic Interrupt Table (all 32 slots -> intr_ed -> isoc_ed, both sKip=1)
    d.dma->isoc_ed.flags   = abi::cpu_to_le32(1u << 14); // sKip=1
    d.dma->isoc_ed.next_ed = 0u;
    d.dma->intr_ed.flags   = abi::cpu_to_le32(1u << 14); // sKip=1
    d.dma->intr_ed.next_ed = abi::cpu_to_le32(dma_off(&d, &d.dma->isoc_ed));
    const uint32_t intr_ed_pa = dma_off(&d, &d.dma->intr_ed);
    for (size_t i = 0; i < 32u; ++i) d.dma->hcca.int_table[i] = abi::cpu_to_le32(intr_ed_pa);
    usb_mb();

    w32(d.mmio, kOhciHcca,       d.dma_pa);
    w32(d.mmio, kOhciCtrlHeadEd, 0u);
    w32(d.mmio, kOhciBulkHeadEd, 0u);
    w32(d.mmio, kOhciFmInterval, (0x2778u << 16) | 0x2EDFu);
    w32(d.mmio, kOhciPeriodicSt, 0x2A2Fu);
    w32(d.mmio, kOhciControl,    kOhciCtrlOper | kOhciCtrlCle | kOhciCtrlPle | kOhciCtrlIe);

    // Global power on root hub ports
    const uint8_t ndp = static_cast<uint8_t>(r32(d.mmio, kOhciRhDescA) & 0xFFu);
    w32(d.mmio, kOhciRhStatus, 1u << 16); // LPSC = SetGlobalPower
    usb_delay(ring, 4u);

    d.base.name         = "ohci-usb";
    d.base.num_ports    = (ndp > 0u && ndp <= 15u) ? ndp : 2u;
    d.base.port_connected = ohci_port_connected;
    d.base.port_reset   = ohci_port_reset;
    d.base.control_xfer = ohci_control_xfer;
    d.base.intr_in      = ohci_intr_in;
    d.base.isoc_out     = ohci_isoc_out;
    d.base.stop         = ohci_stop;
    d.base.bulk_xfer    = ohci_bulk_xfer;
    return &d.base;
}

} // namespace usb
