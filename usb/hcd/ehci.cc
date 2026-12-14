// USB 2.0 EHCI host controller driver (control, interrupt, bulk)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb.h"

// Native EHCI 1.0 USB 2.0 Host Controller Driver (PCI cls=0C:03 prog_if=0x20, BAR0 MMIO).
// Supports QEMU usb-ehci / ich9-usb-ehci1 and bare-metal NVIDIA nForce3 (10de:00e8).
// Endian-clean (little-endian MMIO & descriptors).

namespace usb {
namespace {

constexpr uintptr_t kEhciOpCmd        = 0x00;
constexpr uintptr_t kEhciOpSts        = 0x04;
constexpr uintptr_t kEhciOpIntr       = 0x08;
constexpr uintptr_t kEhciOpFrIndex    = 0x0C;
constexpr uintptr_t kEhciOpCtrlDsSeg  = 0x10;
constexpr uintptr_t kEhciOpAsyncAddr  = 0x18;
constexpr uintptr_t kEhciOpCfgFlag    = 0x40;
constexpr uintptr_t kEhciOpPortSc     = 0x44;

constexpr uint32_t kEhciCmdRs    = 1u << 0;
constexpr uint32_t kEhciCmdReset = 1u << 1;
constexpr uint32_t kEhciCmdAse   = 1u << 5;
constexpr uint32_t kEhciCmdIaad  = 1u << 6;

constexpr uint32_t kEhciStsIaa   = 1u << 5;
constexpr uint32_t kEhciStsHch   = 1u << 12;

struct alignas(32) EhciQtd {
    uint32_t next_qtd;
    uint32_t alt_next_qtd;
    uint32_t token;
    uint32_t buf[5];
};
static_assert(sizeof(EhciQtd) == 32);

struct alignas(32) EhciQh {
    uint32_t horiz_link;
    uint32_t ep_chars;
    uint32_t ep_caps;
    uint32_t cur_qtd;
    uint32_t next_qtd;
    uint32_t alt_next_qtd;
    uint32_t token;
    uint32_t buf[5];
    uint32_t pad[4];
};
static_assert(sizeof(EhciQh) == 64);

constexpr size_t kEhciMaxQtds = 16;

struct EhciDmaPage {
    EhciQh  qh_head;              // 0x000..0x03F (64 B, permanent H=1 head)
    EhciQh  qh_work;              // 0x040..0x07F (64 B, active transfer QH)
    EhciQtd qtds[kEhciMaxQtds];   // 0x080..0x27F (16 * 32 = 512 B)
    uint8_t setup_buf[8];         // 0x280..0x287
    uint8_t pad[56];              // 0x288..0x2BF
    uint8_t data_buf[512];        // 0x2C0..0x4BF
    uint8_t intr_buf[64];         // 0x4C0..0x4FF
};
static_assert(sizeof(EhciDmaPage) <= 4096);

struct EhciDev {
    UsbHcd       base;
    uintptr_t    mmio = 0;
    uintptr_t    op = 0;
    EhciDmaPage* dma = nullptr;
    uint32_t     dma_pa = 0;
};

EhciDev g_ehci{};

inline uintptr_t ehci_dma_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x00000010001D8000ULL;
#else
    return 0x101D8000U;
#endif
}

inline uint8_t r8(uintptr_t base, uintptr_t off) {
    return *reinterpret_cast<volatile uint8_t*>(base + off);
}
inline uint32_t r32(uintptr_t base, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(base + off));
}
inline void w32(uintptr_t base, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_le32(v);
    usb_mb();
}

inline uint32_t dma_off(const EhciDev* d, const void* ptr) {
    return d->dma_pa + static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(ptr) - reinterpret_cast<uintptr_t>(d->dma));
}

void ehci_unlink_work_qh(EhciDev* d) {
    const uint32_t head_pa = dma_off(d, &d->dma->qh_head);
    d->dma->qh_head.horiz_link = abi::cpu_to_le32(head_pa | 2u);
    usb_mb();
    // Ring Async Advance Doorbell so HC drops any cached reference to qh_work.
    w32(d->op, kEhciOpSts, kEhciStsIaa);
    w32(d->op, kEhciOpCmd, r32(d->op, kEhciOpCmd) | kEhciCmdIaad);
    for (uint32_t spin = 0; spin < 100000u; ++spin) {
        if ((r32(d->op, kEhciOpSts) & kEhciStsIaa) != 0u) {
            w32(d->op, kEhciOpSts, kEhciStsIaa);
            break;
        }
    }
}

bool ehci_port_reset(UsbHcd* hcd, uint8_t port, UsbSpeed* out_speed) {
    auto* d = reinterpret_cast<EhciDev*>(hcd);
    if (port >= d->base.num_ports) return false;
    const uintptr_t psc = kEhciOpPortSc + static_cast<uintptr_t>(port) * 4u;

    uint32_t st = r32(d->op, psc);
    if ((st & (1u << 12)) == 0u) {
        w32(d->op, psc, (st & ~0x2Au) | (1u << 12)); // Power port
        for (uint32_t i = 0; i < 10000u; ++i) {
            st = r32(d->op, psc);
            if ((st & 1u) != 0u) break;
        }
    }
    if ((r32(d->op, psc) & 1u) == 0u) return false; // No device connected

    // Assert Port Reset (bit 8) and clear Port Enable (bit 2)
    st = r32(d->op, psc);
    w32(d->op, psc, (st & ~0x2Eu) | (1u << 8));
    // Wait ~10 ms using FRINDEX (8 microframes = 1 ms -> 80 microframes)
    uint32_t start_fr = r32(d->op, kEhciOpFrIndex) & 0x3FFFu;
    for (uint32_t spin = 0; spin < 500000u; ++spin) {
        const uint32_t cur_fr = r32(d->op, kEhciOpFrIndex) & 0x3FFFu;
        if (((cur_fr - start_fr) & 0x3FFFu) >= 80u) break;
    }
    // Clear Port Reset
    st = r32(d->op, psc);
    w32(d->op, psc, st & ~((1u << 8) | 0x2Au));
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        st = r32(d->op, psc);
        if ((st & (1u << 8)) == 0u) break;
    }

    st = r32(d->op, psc);
    if ((st & 1u) == 0u || (st & 4u) == 0u) return false; // Not enabled (e.g. owned by companion)
    if (out_speed) *out_speed = UsbSpeed::kHigh;
    return true;
}

inline uint32_t ehci_eps(UsbSpeed s) {
    if (s == UsbSpeed::kHigh) return 2u;
    if (s == UsbSpeed::kLow)  return 1u;
    return 0u;
}

int32_t ehci_control_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint16_t max_pkt,
                          const SetupPacket& setup, void* data, uint16_t len) {
    auto* d = reinterpret_cast<EhciDev*>(hcd);
    if (len > sizeof(d->dma->data_buf) || max_pkt == 0u) return -1;
    const bool dir_in = (setup.bmRequestType & 0x80u) != 0u;

    const auto* sp = reinterpret_cast<const uint8_t*>(&setup);
    for (size_t i = 0; i < 8u; ++i) d->dma->setup_buf[i] = sp[i];
    if (!dir_in && data && len > 0u) {
        const auto* src = static_cast<const uint8_t*>(data);
        for (uint16_t i = 0; i < len; ++i) d->dma->data_buf[i] = src[i];
    }

    auto set_qtd = [&](size_t idx, uint32_t next_pa, uint32_t pid, uint32_t dt, uint16_t nbytes, uint32_t buf_pa) {
        EhciQtd& q = d->dma->qtds[idx];
        q.next_qtd     = abi::cpu_to_le32(next_pa);
        q.alt_next_qtd = abi::cpu_to_le32(1u);
        const uint32_t tok = (dt << 31) | (static_cast<uint32_t>(nbytes) << 16) |
                             (3u << 10) | (pid << 8) | 0x80u; // Active=0x80, CERR=3
        q.token  = abi::cpu_to_le32(tok);
        q.buf[0] = abi::cpu_to_le32(buf_pa);
        q.buf[1] = q.buf[2] = q.buf[3] = q.buf[4] = 0u;
    };

    size_t n = 0;
    // 1. SETUP qTD (PID=2, dt=0, 8 bytes)
    set_qtd(n, dma_off(d, &d->dma->qtds[n + 1u]), 2u, 0u, 8u, dma_off(d, d->dma->setup_buf));
    ++n;

    // 2. Optional DATA qTD (EHCI handles multi-packet splits inside one qTD up to 16 KiB!)
    if (len > 0u) {
        set_qtd(n, dma_off(d, &d->dma->qtds[n + 1u]), dir_in ? 1u : 0u, 1u, len, dma_off(d, d->dma->data_buf));
        ++n;
    }

    // 3. STATUS qTD (dt=1, 0 bytes, opposite direction)
    const uint32_t st_pid = (len > 0u && dir_in) ? 0u : 1u;
    set_qtd(n, 1u, st_pid, 1u, 0u, 0u);
    const size_t last_idx = n++;

    const uint32_t head_pa = dma_off(d, &d->dma->qh_head);
    const uint32_t work_pa = dma_off(d, &d->dma->qh_work);
    const uint32_t c_flag  = (speed != UsbSpeed::kHigh) ? (1u << 27) : 0u;
    const uint32_t chars   = (static_cast<uint32_t>(addr) & 0x7Fu) |
                             (0u << 8) |
                             (ehci_eps(speed) << 12) |
                             (1u << 14) | // DTC = 1
                             ((static_cast<uint32_t>(max_pkt) & 0x7FFu) << 16) |
                             c_flag;
    EhciQh& w = d->dma->qh_work;
    w.horiz_link   = abi::cpu_to_le32(head_pa | 2u);
    w.ep_chars     = abi::cpu_to_le32(chars);
    w.ep_caps      = abi::cpu_to_le32(1u << 30); // Mult = 1
    w.cur_qtd      = 0u;
    w.next_qtd     = abi::cpu_to_le32(dma_off(d, &d->dma->qtds[0]));
    w.alt_next_qtd = abi::cpu_to_le32(1u);
    w.token        = 0u;
    w.buf[0] = w.buf[1] = w.buf[2] = w.buf[3] = w.buf[4] = 0u;
    usb_mb();

    d->dma->qh_head.horiz_link = abi::cpu_to_le32(work_pa | 2u);
    usb_mb();

    bool ok = false;
    const uint32_t start_fr = r32(d->op, kEhciOpFrIndex) & 0x3FFFu;
    for (uint32_t spin = 0; spin < 2000000u; ++spin) {
        const uint32_t ltok = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->qtds[last_idx].token));
        const uint32_t wtok = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->qh_work.token));
        if ((wtok & 0x40u) != 0u) break; // Halted
        if ((ltok & 0x80u) == 0u) {
            ok = ((ltok & 0x7Cu) == 0u);
            break;
        }
        const uint32_t cur_fr = r32(d->op, kEhciOpFrIndex) & 0x3FFFu;
        if (((cur_fr - start_fr) & 0x3FFFu) >= 400u) break; // ~50 ms timeout
    }

    ehci_unlink_work_qh(d);
    if (!ok) return -1;

    if (dir_in && data && len > 0u) {
        auto* dst = static_cast<uint8_t*>(data);
        for (uint16_t i = 0; i < len; ++i) dst[i] = d->dma->data_buf[i];
    }
    return static_cast<int32_t>(len);
}

int32_t ehci_intr_in(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num,
                     uint16_t max_pkt, uint8_t* toggle, void* buf, uint16_t len) {
    auto* d = reinterpret_cast<EhciDev*>(hcd);
    if (!buf || len == 0u || len > sizeof(d->dma->intr_buf)) return -1;
    if (len > max_pkt) len = max_pkt;

    const uint32_t dt = toggle ? (*toggle & 1u) : 0u;
    EhciQtd& q = d->dma->qtds[0];
    q.next_qtd     = abi::cpu_to_le32(1u);
    q.alt_next_qtd = abi::cpu_to_le32(1u);
    q.token        = abi::cpu_to_le32((dt << 31) | (static_cast<uint32_t>(len) << 16) | (3u << 10) | (1u << 8) | 0x80u);
    q.buf[0]       = abi::cpu_to_le32(dma_off(d, d->dma->intr_buf));
    q.buf[1] = q.buf[2] = q.buf[3] = q.buf[4] = 0u;

    const uint32_t head_pa = dma_off(d, &d->dma->qh_head);
    const uint32_t work_pa = dma_off(d, &d->dma->qh_work);
    const uint32_t chars   = (static_cast<uint32_t>(addr) & 0x7Fu) |
                             ((static_cast<uint32_t>(ep_num) & 0xFu) << 8) |
                             (ehci_eps(speed) << 12) |
                             (1u << 14) |
                             ((static_cast<uint32_t>(max_pkt) & 0x7FFu) << 16);
    EhciQh& w = d->dma->qh_work;
    w.horiz_link   = abi::cpu_to_le32(head_pa | 2u);
    w.ep_chars     = abi::cpu_to_le32(chars);
    w.ep_caps      = abi::cpu_to_le32(1u << 30);
    w.cur_qtd      = 0u;
    w.next_qtd     = abi::cpu_to_le32(dma_off(d, &d->dma->qtds[0]));
    w.alt_next_qtd = abi::cpu_to_le32(1u);
    w.token        = 0u;
    w.buf[0] = w.buf[1] = w.buf[2] = w.buf[3] = w.buf[4] = 0u;
    usb_mb();

    d->dma->qh_head.horiz_link = abi::cpu_to_le32(work_pa | 2u);
    usb_mb();

    // Poll up to ~3 ms (24 microframes) for Interrupt-IN data
    const uint32_t start_fr = r32(d->op, kEhciOpFrIndex) & 0x3FFFu;
    uint32_t final_tok = 0x80u;
    for (uint32_t spin = 0; spin < 500000u; ++spin) {
        final_tok = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->qtds[0].token));
        if ((final_tok & 0x80u) == 0u) break;
        const uint32_t cur_fr = r32(d->op, kEhciOpFrIndex) & 0x3FFFu;
        if (((cur_fr - start_fr) & 0x3FFFu) >= 24u) break;
    }

    ehci_unlink_work_qh(d);
    // Re-read token after IAA drain so a transfer completed right on the boundary is never lost.
    final_tok = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->qtds[0].token));

    if ((final_tok & 0x80u) != 0u) return 0; // NAK / idle
    if ((final_tok & 0x7Cu) != 0u) return -1; // Error

    if (toggle) *toggle ^= 1u;
    const uint16_t rem = static_cast<uint16_t>((final_tok >> 16) & 0x7FFFu);
    const uint16_t got = (rem <= len) ? static_cast<uint16_t>(len - rem) : 0u;
    auto* dst = static_cast<uint8_t*>(buf);
    const auto* src = reinterpret_cast<const volatile uint8_t*>(d->dma->intr_buf);
    for (uint16_t i = 0; i < got && i < len; ++i) dst[i] = src[i];
    return static_cast<int32_t>(got);
}

int32_t ehci_bulk_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num, bool is_in,
                       uint16_t max_pkt, uint8_t* toggle, void* buf, uint32_t len) {
    auto* d = reinterpret_cast<EhciDev*>(hcd);
    if (len > 0 && !buf) return -1;
    if (max_pkt == 0) max_pkt = 512u;
    const uint32_t max_chunk = (max_pkt < sizeof(d->dma->data_buf)) ? max_pkt : static_cast<uint32_t>(sizeof(d->dma->data_buf));
    const uint32_t pid_code = is_in ? 1u : 0u; // 1=IN, 0=OUT

    const uint32_t head_pa = dma_off(d, &d->dma->qh_head);
    const uint32_t work_pa = dma_off(d, &d->dma->qh_work);
    const uint32_t chars   = (static_cast<uint32_t>(addr) & 0x7Fu) |
                             ((static_cast<uint32_t>(ep_num) & 0xFu) << 8) |
                             (ehci_eps(speed) << 12) |
                             (1u << 14) |
                             ((static_cast<uint32_t>(max_pkt) & 0x7FFu) << 16);

    uint32_t done_bytes = 0;
    auto* user_p = static_cast<uint8_t*>(buf);
    while (done_bytes < len) {
        const uint32_t chunk = (len - done_bytes > max_chunk) ? max_chunk : (len - done_bytes);
        if (!is_in) {
            for (uint32_t i = 0; i < chunk; ++i) d->dma->data_buf[i] = user_p[done_bytes + i];
        }
        const uint32_t dt = toggle ? (*toggle & 1u) : 0u;
        EhciQtd& q = d->dma->qtds[0];
        q.next_qtd     = abi::cpu_to_le32(1u);
        q.alt_next_qtd = abi::cpu_to_le32(1u);
        q.token        = abi::cpu_to_le32((dt << 31) | (chunk << 16) | (3u << 10) | (pid_code << 8) | 0x80u);
        q.buf[0]       = abi::cpu_to_le32(dma_off(d, d->dma->data_buf));
        q.buf[1] = q.buf[2] = q.buf[3] = q.buf[4] = 0u;

        EhciQh& w = d->dma->qh_work;
        w.horiz_link   = abi::cpu_to_le32(head_pa | 2u);
        w.ep_chars     = abi::cpu_to_le32(chars);
        w.ep_caps      = abi::cpu_to_le32(1u << 30);
        w.cur_qtd      = 0u;
        w.next_qtd     = abi::cpu_to_le32(dma_off(d, &d->dma->qtds[0]));
        w.alt_next_qtd = abi::cpu_to_le32(1u);
        w.token        = 0u;
        w.buf[0] = w.buf[1] = w.buf[2] = w.buf[3] = w.buf[4] = 0u;
        usb_mb();

        d->dma->qh_head.horiz_link = abi::cpu_to_le32(work_pa | 2u);
        usb_mb();

        const uint32_t start_fr = r32(d->op, kEhciOpFrIndex) & 0x3FFFu;
        uint32_t final_tok = 0x80u;
        for (uint32_t spin = 0; spin < 2000000u; ++spin) {
            final_tok = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->qtds[0].token));
            if ((final_tok & 0x80u) == 0u) break;
            const uint32_t cur_fr = r32(d->op, kEhciOpFrIndex) & 0x3FFFu;
            if (((cur_fr - start_fr) & 0x3FFFu) >= 800u) break;
        }
        ehci_unlink_work_qh(d);
        final_tok = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(&d->dma->qtds[0].token));

        if ((final_tok & 0x80u) != 0u || (final_tok & 0x7Cu) != 0u) return -1;
        if (toggle) *toggle ^= 1u;

        const uint32_t rem = (final_tok >> 16) & 0x7FFFu;
        const uint32_t got = (rem <= chunk) ? (chunk - rem) : 0u;
        if (is_in) {
            const auto* src = reinterpret_cast<const volatile uint8_t*>(d->dma->data_buf);
            for (uint32_t i = 0; i < got && i < chunk; ++i) user_p[done_bytes + i] = src[i];
        }
        done_bytes += got;
        if (got < chunk) break;
    }
    return static_cast<int32_t>(done_bytes);
}

} // namespace

UsbHcd* probe_ehci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (abi::pci_bar_va(pinfo, 0) == 0 || pinfo.prog_if != kProgIfEhci) return nullptr;

    EhciDev& d = g_ehci;
    d = EhciDev{};
    d.mmio = abi::pci_bar_va(pinfo, 0);
    const uint8_t caplen = r8(d.mmio, 0x00u);
    if (caplen < 0x10u || caplen > 0x80u) return nullptr;
    d.op = d.mmio + caplen;

    const uint8_t n_ports = static_cast<uint8_t>(r32(d.mmio, 0x04u) & 0x0Fu);
    if (n_ports == 0u) return nullptr;

    // Allocate 4 KiB contiguous <4 GiB DMA page
    uint64_t pa = 0;
    const uintptr_t va = ehci_dma_va();
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, 4096u, 0, 212);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    if (usr::ring_call(ring, sqe) != 0 || pa == 0 || pa + 4096u > 0xFFFFFFFFULL) return nullptr;

    d.dma    = reinterpret_cast<EhciDmaPage*>(va);
    d.dma_pa = static_cast<uint32_t>(pa);
    auto* raw = reinterpret_cast<uint8_t*>(va);
    for (size_t i = 0; i < 4096u; ++i) raw[i] = 0u;

    // Perform EHCI USBLEGSUP BIOS-to-OS handoff via PCI config space before HCRESET.
    const uint32_t hccparams = r32(d.mmio, 0x08u);
    const uint8_t eecp = static_cast<uint8_t>((hccparams >> 8) & 0xFFu);
    if (eecp >= 0x40u) {
        abi::Sqe hsq = usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, abi::kDevMapEhciHandoff, 213);
        hsq.aux[0] = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
        hsq.aux[1] = eecp;
        (void)usr::ring_call(ring, hsq);
    }

    // Halt controller, then issue HCRESET
    w32(d.op, kEhciOpCmd, r32(d.op, kEhciOpCmd) & ~kEhciCmdRs);
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((r32(d.op, kEhciOpSts) & kEhciStsHch) != 0u) break;
    }
    w32(d.op, kEhciOpCmd, kEhciCmdReset);
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((r32(d.op, kEhciOpCmd) & kEhciCmdReset) == 0u) break;
    }

    // Initialize permanent reclamation head QH (H=1, self-looping, Halted)
    const uint32_t head_pa = dma_off(&d, &d.dma->qh_head);
    d.dma->qh_head.horiz_link   = abi::cpu_to_le32(head_pa | 2u);
    d.dma->qh_head.ep_chars     = abi::cpu_to_le32((1u << 15) | (2u << 12) | (64u << 16)); // H=1, HS, MPS=64
    d.dma->qh_head.ep_caps      = abi::cpu_to_le32(1u << 30);
    d.dma->qh_head.next_qtd     = abi::cpu_to_le32(1u);
    d.dma->qh_head.alt_next_qtd = abi::cpu_to_le32(1u);
    d.dma->qh_head.token        = abi::cpu_to_le32(0x40u); // Halted
    usb_mb();

    w32(d.op, kEhciOpIntr,      0u);
    w32(d.op, kEhciOpCtrlDsSeg, 0u);
    w32(d.op, kEhciOpSts,       0x3Fu);
    w32(d.op, kEhciOpAsyncAddr, head_pa);
    w32(d.op, kEhciOpCmd,       (0x08u << 16) | kEhciCmdAse | kEhciCmdRs);
    w32(d.op, kEhciOpCfgFlag,   1u); // Route all ports to EHCI
    usb_delay(ring, 4u);

    d.base.name         = "ehci-usb";
    d.base.num_ports    = (n_ports <= 15u) ? n_ports : 15u;
    d.base.port_reset   = ehci_port_reset;
    d.base.control_xfer = ehci_control_xfer;
    d.base.intr_in      = ehci_intr_in;
    d.base.bulk_xfer    = ehci_bulk_xfer;
    return &d.base;
}

} // namespace usb
