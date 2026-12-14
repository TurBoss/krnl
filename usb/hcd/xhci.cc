// USB 3.0 xHCI host controller driver (control, interrupt, bulk, hubs, MSI-X)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb.h"
#include "abi/endian.h"
#include "abi/pci.h"

namespace usb {
namespace {

inline uint8_t  mm8(uintptr_t a)  { return *reinterpret_cast<volatile uint8_t*>(a); }
inline uint32_t mm32(uintptr_t a) { return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(a)); }
inline void     w32(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = abi::cpu_to_le32(v); usb_mb(); }
inline void     w64(uintptr_t a, uint64_t v) {
    w32(a, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    w32(a + 4u, static_cast<uint32_t>(v >> 32));
}

// xHCI TRB (16 bytes)
struct alignas(16) XhciTrb {
    uint64_t param;
    uint32_t status;
    uint32_t ctrl;
};
static_assert(sizeof(XhciTrb) == 16);

// xHCI Event Ring Segment Table Entry (16 bytes)
struct alignas(16) XhciErstEntry {
    uint64_t base;
    uint32_t size;
    uint32_t rsvd;
};

constexpr uint32_t kTrbNormal       = 1u;
constexpr uint32_t kTrbSetup        = 2u;
constexpr uint32_t kTrbData         = 3u;
constexpr uint32_t kTrbStatus       = 4u;
constexpr uint32_t kTrbLink         = 6u;
constexpr uint32_t kTrbEnableSlot   = 9u;
constexpr uint32_t kTrbAddrDev      = 11u;
constexpr uint32_t kTrbCfgEp        = 12u;
constexpr uint32_t kTrbXferEvent    = 32u;
constexpr uint32_t kTrbCmdCompEvent = 33u;

constexpr size_t kRingTrbs = 32;
constexpr size_t kMaxXhciSlots = 4;

struct XhciSlot {
    bool     active = false;
    uint8_t  slot_id = 0;
    uint8_t  port = 0;      // 1-based root hub port
    uint8_t  usb_addr = 0;  // logical address assigned by usb_core
    uint8_t  speed_id = 1;  // xHCI PSI: 1=Full, 2=Low, 3=High, 4=Super
    uint8_t  ep0_enq = 0;
    uint8_t  ep0_cycle = 1;
    bool     intr_cfg = false;
    uint8_t  intr_dci = 0;
    uint8_t  intr_enq = 0;
    uint8_t  intr_cycle = 1;
    bool     intr_pending = false;
    uint16_t intr_len = 0;
    bool     bulk_cfg[2]{};     // [0]=OUT, [1]=IN
    uint8_t  bulk_dci[2]{};
    uint8_t  bulk_enq[2]{};
    uint8_t  bulk_cycle[2]{1, 1};
};

struct XhciHcd {
    UsbHcd       base{};
    abi::IoRing* ring = nullptr;
    uintptr_t    mmio = 0;
    uintptr_t    op_base = 0;
    uintptr_t    rt_base = 0;
    uintptr_t    db_base = 0;
    bool         csz64 = false;
    uint8_t      max_slots = 0;
    uint32_t     irq_id = 0;

    uintptr_t    dma_va = 0;
    uint64_t     dma_pa = 0;

    uint32_t     cmd_enq = 0;
    uint32_t     cmd_cycle = 1;
    uint32_t     evt_deq = 0;
    uint32_t     evt_cycle = 1;

    XhciSlot     slots[kMaxXhciSlots]{};
    int32_t      last_reset_slot = -1;

    // 16 KiB DMA layout:
    // 0x0000: DCBAA (256B)
    // 0x0100: ERST (64B)
    // 0x0200: Command Ring (32 * 16B = 512B)
    // 0x0400: Event Ring (32 * 16B = 512B)
    // 0x0600: Data bounce buffer (512B)
    // 0x0800: Input Context (2048B, covers 64B CSZ)
    // 0x1000..0x2FFF: Per-slot Device Context (4 * 2048B = 8 KiB)
    // 0x3000..0x37FF: Per-slot EP0 Transfer Ring (4 * 512B = 2 KiB)
    // 0x3800..0x3FFF: Per-slot Intr-IN Transfer Ring (4 * 512B = 2 KiB)
    static constexpr size_t kOffDcbaa  = 0x0000u;
    static constexpr size_t kOffErst   = 0x0100u;
    static constexpr size_t kOffCmd    = 0x0200u;
    static constexpr size_t kOffEvt    = 0x0400u;
    static constexpr size_t kOffData   = 0x0600u;
    static constexpr size_t kOffInCtx  = 0x0800u;
    static constexpr size_t kOffDevCtx = 0x1000u;
    static constexpr size_t kOffEp0    = 0x3000u;
    static constexpr size_t kOffIntr   = 0x3800u;

    void ring_doorbell(uint8_t slot_id, uint32_t target) {
        w32(db_base + static_cast<uintptr_t>(slot_id) * 4u, target);
    }

    XhciTrb* cmd_ring() { return reinterpret_cast<XhciTrb*>(dma_va + kOffCmd); }
    XhciTrb* evt_ring() { return reinterpret_cast<XhciTrb*>(dma_va + kOffEvt); }

    bool wait_event(uint32_t want_type, uint8_t want_slot, uint32_t* out_cc, uint32_t* out_rem,
                    uint8_t* out_slot_id, uint32_t max_polls = 20000u) {
        XhciTrb* ev = evt_ring();
        for (uint32_t p = 0; p < max_polls; ++p) {
            usb_mb();
            const uint32_t ctrl = abi::le32_to_cpu(ev[evt_deq].ctrl);
            if ((ctrl & 1u) == evt_cycle) {
                const uint32_t type = (ctrl >> 10) & 0x3Fu;
                const uint32_t status = abi::le32_to_cpu(ev[evt_deq].status);
                const uint32_t cc = (status >> 24) & 0xFFu;
                const uint32_t rem = status & 0xFFFFFFu;
                const uint8_t sid = static_cast<uint8_t>((ctrl >> 24) & 0xFFu);

                evt_deq = (evt_deq + 1u) % kRingTrbs;
                if (evt_deq == 0) evt_cycle ^= 1u;
                w64(rt_base + 0x38u, (dma_pa + kOffEvt + static_cast<uint64_t>(evt_deq) * 16u) | (1ULL << 3));
                w32(rt_base + 0x20u, mm32(rt_base + 0x20u) | 1u); // Clear IMAN.IP
                if (irq_id != 0 && ring) {
                    usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kIrqPoll, irq_id, 0, 0, 0, 212));
                }

                if (type == want_type && (want_slot == 0 || sid == want_slot)) {
                    if (out_cc) *out_cc = cc;
                    if (out_rem) *out_rem = rem;
                    if (out_slot_id) *out_slot_id = sid;
                    return true;
                }
            }
            if ((p & 63u) == 63u && ring) {
                if (irq_id != 0) (void)usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kIrqPoll, irq_id, 0, 0, 0, 213));
                usb_delay(*ring, 1);
            }
        }
        return false;
    }

    bool submit_cmd(uint64_t param, uint32_t status, uint32_t type, uint32_t extra_ctrl,
                    uint8_t* out_slot_id, uint32_t* out_cc) {
        XhciTrb* cr = cmd_ring();
        if (cmd_enq == kRingTrbs - 1u) {
            cr[cmd_enq].param = abi::cpu_to_le64(dma_pa + kOffCmd);
            cr[cmd_enq].status = 0;
            cr[cmd_enq].ctrl = abi::cpu_to_le32((kTrbLink << 10) | (1u << 1) | cmd_cycle);
            cmd_enq = 0;
            cmd_cycle ^= 1u;
        }
        cr[cmd_enq].param = abi::cpu_to_le64(param);
        cr[cmd_enq].status = abi::cpu_to_le32(status);
        cr[cmd_enq].ctrl = abi::cpu_to_le32((type << 10) | extra_ctrl | cmd_cycle);
        ++cmd_enq;
        usb_mb();
        ring_doorbell(0, 0);
        uint32_t cc = 0;
        const bool ok = wait_event(kTrbCmdCompEvent, 0, &cc, nullptr, out_slot_id);
        if (out_cc) *out_cc = cc;
        return ok && cc == 1u;
    }

    XhciSlot* find_slot_by_addr(uint8_t addr) {
        if (addr == 0 && last_reset_slot >= 0 && last_reset_slot < static_cast<int32_t>(kMaxXhciSlots)) {
            return &slots[last_reset_slot];
        }
        for (size_t i = 0; i < kMaxXhciSlots; ++i) {
            if (slots[i].active && slots[i].usb_addr == addr) return &slots[i];
        }
        if (last_reset_slot >= 0 && last_reset_slot < static_cast<int32_t>(kMaxXhciSlots)) {
            return &slots[last_reset_slot];
        }
        return nullptr;
    }

    void push_ep0_trb(size_t idx, uint64_t param, uint32_t status, uint32_t ctrl_no_c) {
        XhciSlot& sl = slots[idx];
        auto* tr = reinterpret_cast<XhciTrb*>(dma_va + kOffEp0 + idx * 512u);
        if (sl.ep0_enq == kRingTrbs - 1u) {
            tr[sl.ep0_enq].param = abi::cpu_to_le64(dma_pa + kOffEp0 + idx * 512u);
            tr[sl.ep0_enq].status = 0;
            tr[sl.ep0_enq].ctrl = abi::cpu_to_le32((kTrbLink << 10) | (1u << 1) | sl.ep0_cycle);
            sl.ep0_enq = 0;
            sl.ep0_cycle ^= 1u;
        }
        tr[sl.ep0_enq].param = abi::cpu_to_le64(param);
        tr[sl.ep0_enq].status = abi::cpu_to_le32(status);
        tr[sl.ep0_enq].ctrl = abi::cpu_to_le32(ctrl_no_c | sl.ep0_cycle);
        ++sl.ep0_enq;
    }
};

static XhciHcd g_xhci{};

bool xhci_port_reset(UsbHcd* hcd, uint8_t port, UsbSpeed* out_speed) {
    auto* x = reinterpret_cast<XhciHcd*>(hcd);
    if (port >= x->base.num_ports) return false;
    const uintptr_t portsc = x->op_base + 0x400u + static_cast<uintptr_t>(port) * 0x10u;
    uint32_t st = mm32(portsc);
    if ((st & 1u) == 0) return false; // CCS = 0 (no device attached)

    // If not already enabled (USB 2.0 ports), issue Port Reset (PR = bit 4)
    if ((st & 2u) == 0) {
        const uint32_t wr = (st & 0x0E00C3E0u) | (1u << 4);
        w32(portsc, wr);
        for (int t = 0; t < 200; ++t) {
            st = mm32(portsc);
            if ((st & (1u << 4)) == 0 && (st & 2u) != 0) break;
            usb_delay(*x->ring, 2);
        }
        // Clear PRC (bit 21)
        w32(portsc, (mm32(portsc) & 0x0E00C3E0u) | (1u << 21));
        st = mm32(portsc);
    }
    if ((st & 2u) == 0) return false;

    const uint8_t speed_id = static_cast<uint8_t>((st >> 10) & 0xFu);
    if (out_speed) {
        if (speed_id == 2u) *out_speed = UsbSpeed::kLow;
        else if (speed_id == 3u || speed_id == 4u) *out_speed = UsbSpeed::kHigh;
        else *out_speed = UsbSpeed::kFull;
    }

    // Allocate local slot tracking entry
    size_t idx = kMaxXhciSlots;
    for (size_t i = 0; i < kMaxXhciSlots; ++i) {
        if (!x->slots[i].active) { idx = i; break; }
    }
    if (idx >= kMaxXhciSlots) return false;

    uint8_t sid = 0;
    uint32_t cc = 0;
    if (!x->submit_cmd(0, 0, kTrbEnableSlot, 0, &sid, &cc) || sid == 0 || sid > x->max_slots) {
        return false;
    }

    // Zero Device Context & EP0 Ring & Input Context
    auto* dev_ctx = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffDevCtx + idx * 2048u);
    auto* ep0_rng = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffEp0 + idx * 512u);
    auto* in_ctx  = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffInCtx);
    for (size_t i = 0; i < 2048u; ++i) { dev_ctx[i] = 0; in_ctx[i] = 0; }
    for (size_t i = 0; i < 512u; ++i) ep0_rng[i] = 0;

    // Install Device Context pointer in DCBAA[sid]
    auto* dcbaa = reinterpret_cast<uint64_t*>(x->dma_va + XhciHcd::kOffDcbaa);
    dcbaa[sid] = abi::cpu_to_le64(x->dma_pa + XhciHcd::kOffDevCtx + idx * 2048u);

    const size_t csz = x->csz64 ? 64u : 32u;
    auto* icc = reinterpret_cast<uint32_t*>(in_ctx);
    icc[1] = abi::cpu_to_le32((1u << 0) | (1u << 1)); // Add Slot + EP0

    // Slot Context (index 1 in Input Context)
    auto* sc = reinterpret_cast<uint32_t*>(in_ctx + csz);
    sc[0] = abi::cpu_to_le32((1u << 27) | (static_cast<uint32_t>(speed_id) << 20)); // Context Entries=1, Speed
    sc[1] = abi::cpu_to_le32(static_cast<uint32_t>(port + 1u) << 16); // Root Hub Port Number (1-based)

    // EP0 Context (index 2 in Input Context)
    const uint16_t mps = (speed_id == 4u) ? 512u : ((speed_id == 3u) ? 64u : 8u);
    auto* ep0 = reinterpret_cast<uint32_t*>(in_ctx + csz * 2u);
    ep0[1] = abi::cpu_to_le32((3u << 1) | (4u << 3) | (static_cast<uint32_t>(mps) << 16)); // CErr=3, Control=4, MPS
    const uint64_t ep0_pa = (x->dma_pa + XhciHcd::kOffEp0 + idx * 512u) | 1ULL; // DCS=1
    ep0[2] = abi::cpu_to_le32(static_cast<uint32_t>(ep0_pa & 0xFFFFFFFFu));
    ep0[3] = abi::cpu_to_le32(static_cast<uint32_t>(ep0_pa >> 32));
    ep0[4] = abi::cpu_to_le32(8u); // Average TRB length

    usb_mb();
    if (!x->submit_cmd(x->dma_pa + XhciHcd::kOffInCtx, 0, kTrbAddrDev,
                       static_cast<uint32_t>(sid) << 24, nullptr, &cc)) {
        return false;
    }

    x->slots[idx] = XhciSlot{};
    x->slots[idx].active = true;
    x->slots[idx].slot_id = sid;
    x->slots[idx].port = static_cast<uint8_t>(port + 1u);
    x->slots[idx].usb_addr = 0;
    x->slots[idx].speed_id = speed_id;
    x->slots[idx].ep0_cycle = 1;
    x->slots[idx].intr_cycle = 1;
    x->last_reset_slot = static_cast<int32_t>(idx);
    return true;
}

int32_t xhci_control_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed /*speed*/, uint16_t /*max_pkt*/,
                          const SetupPacket& setup, void* data, uint16_t len) {
    auto* x = reinterpret_cast<XhciHcd*>(hcd);
    XhciSlot* sl = x->find_slot_by_addr(addr);
    if (!sl) return -1;
    const size_t idx = static_cast<size_t>(sl - x->slots);

    // xHCI Address Device already assigned the hardware address; record usb_core's logical address!
    if (setup.bmRequestType == 0x00u && setup.bRequest == kReqSetAddress) {
        sl->usb_addr = static_cast<uint8_t>(setup.wValue & 0x7Fu);
        return 0;
    }

    const bool is_in = (setup.bmRequestType & 0x80u) != 0;
    uint8_t* bounce = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffData);
    if (len > 512u) len = 512u;
    if (len > 0 && !is_in && data) {
        const auto* s = reinterpret_cast<const uint8_t*>(data);
        for (uint16_t i = 0; i < len; ++i) bounce[i] = s[i];
    }

    // 1. Setup Stage TRB (IDT = bit 6)
    uint64_t setup_u64 = 0;
    const auto* sb = reinterpret_cast<const uint8_t*>(&setup);
    for (size_t i = 0; i < 8; ++i) setup_u64 |= static_cast<uint64_t>(sb[i]) << (i * 8u);
    const uint32_t trt = (len == 0) ? 0u : (is_in ? 3u : 2u);
    x->push_ep0_trb(idx, setup_u64, 8u, (kTrbSetup << 10) | (1u << 6) | (trt << 16));

    // 2. Optional Data Stage TRB
    if (len > 0) {
        const uint32_t dir = is_in ? (1u << 16) : 0u;
        x->push_ep0_trb(idx, x->dma_pa + XhciHcd::kOffData, len, (kTrbData << 10) | dir);
    }

    // 3. Status Stage TRB (IOC = bit 5)
    const uint32_t sdir = (len > 0 && is_in) ? 0u : (1u << 16);
    x->push_ep0_trb(idx, 0, 0, (kTrbStatus << 10) | (1u << 5) | sdir);

    usb_mb();
    x->ring_doorbell(sl->slot_id, 1u); // DCI 1 = EP0

    uint32_t cc = 0, rem = 0;
    if (!x->wait_event(kTrbXferEvent, sl->slot_id, &cc, &rem, nullptr)) return -1;
    if (cc != 1u && cc != 13u) return -1; // 1=Success, 13=Short Packet

    if (len > 0 && is_in && data) {
        auto* d = reinterpret_cast<uint8_t*>(data);
        for (uint16_t i = 0; i < len; ++i) d[i] = bounce[i];
    }
    return static_cast<int32_t>(len);
}

int32_t xhci_intr_in(UsbHcd* hcd, uint8_t addr, UsbSpeed /*speed*/, uint8_t ep_num,
                     uint16_t max_pkt, uint8_t* /*toggle*/, void* buf, uint16_t len) {
    auto* x = reinterpret_cast<XhciHcd*>(hcd);
    XhciSlot* sl = x->find_slot_by_addr(addr);
    if (!sl || ep_num == 0 || ep_num > 15) return -1;
    const size_t idx = static_cast<size_t>(sl - x->slots);
    const uint8_t dci = static_cast<uint8_t>(ep_num * 2u + 1u); // IN endpoint DCI

    if (!sl->intr_cfg) {
        const size_t csz = x->csz64 ? 64u : 32u;
        if ((static_cast<size_t>(dci) + 2u) * csz > 2048u) return -1;
        auto* in_ctx = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffInCtx);
        auto* intr_r = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffIntr + idx * 512u);
        for (size_t i = 0; i < 2048u; ++i) in_ctx[i] = 0;
        for (size_t i = 0; i < 512u; ++i) intr_r[i] = 0;

        auto* icc = reinterpret_cast<uint32_t*>(in_ctx);
        icc[1] = abi::cpu_to_le32((1u << 0) | (1u << dci));

        auto* sc = reinterpret_cast<uint32_t*>(in_ctx + csz);
        sc[0] = abi::cpu_to_le32((static_cast<uint32_t>(dci) << 27) | (static_cast<uint32_t>(sl->speed_id) << 20));
        sc[1] = abi::cpu_to_le32(static_cast<uint32_t>(sl->port) << 16);

        auto* ep = reinterpret_cast<uint32_t*>(in_ctx + csz * (static_cast<size_t>(dci) + 1u));
        ep[0] = abi::cpu_to_le32(6u << 16); // Interval = 6
        ep[1] = abi::cpu_to_le32((3u << 1) | (7u << 3) | (static_cast<uint32_t>(max_pkt) << 16)); // Interrupt IN = 7
        const uint64_t rpa = (x->dma_pa + XhciHcd::kOffIntr + idx * 512u) | 1ULL;
        ep[2] = abi::cpu_to_le32(static_cast<uint32_t>(rpa & 0xFFFFFFFFu));
        ep[3] = abi::cpu_to_le32(static_cast<uint32_t>(rpa >> 32));
        ep[4] = abi::cpu_to_le32(static_cast<uint32_t>(max_pkt));

        uint32_t cc = 0;
        if (!x->submit_cmd(x->dma_pa + XhciHcd::kOffInCtx, 0, kTrbCfgEp,
                           static_cast<uint32_t>(sl->slot_id) << 24, nullptr, &cc)) {
            return -1;
        }
        sl->intr_cfg = true;
        sl->intr_dci = dci;
    }

    if (len > 64u) len = 64u;
    const uint64_t buf_pa = x->dma_pa + XhciHcd::kOffData + 256u + idx * 64u;
    auto* buf_va = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffData + 256u + idx * 64u);

    if (!sl->intr_pending) {
        auto* tr = reinterpret_cast<XhciTrb*>(x->dma_va + XhciHcd::kOffIntr + idx * 512u);
        if (sl->intr_enq == kRingTrbs - 1u) {
            tr[sl->intr_enq].param = abi::cpu_to_le64(x->dma_pa + XhciHcd::kOffIntr + idx * 512u);
            tr[sl->intr_enq].status = 0;
            tr[sl->intr_enq].ctrl = abi::cpu_to_le32((kTrbLink << 10) | (1u << 1) | sl->intr_cycle);
            sl->intr_enq = 0;
            sl->intr_cycle ^= 1u;
        }
        tr[sl->intr_enq].param = abi::cpu_to_le64(buf_pa);
        tr[sl->intr_enq].status = abi::cpu_to_le32(len);
        tr[sl->intr_enq].ctrl = abi::cpu_to_le32((kTrbNormal << 10) | (1u << 5) | (1u << 2) | sl->intr_cycle);
        ++sl->intr_enq;
        sl->intr_pending = true;
        sl->intr_len = len;
        usb_mb();
        x->ring_doorbell(sl->slot_id, dci);
    }

    uint32_t cc = 0, rem = 0;
    if (!x->wait_event(kTrbXferEvent, sl->slot_id, &cc, &rem, nullptr, 32u)) {
        return 0; // No report yet (non-blocking)
    }
    sl->intr_pending = false;
    if (cc != 1u && cc != 13u) return 0;
    uint16_t got = (rem < sl->intr_len) ? static_cast<uint16_t>(sl->intr_len - rem) : 0u;
    if (got > len) got = len;
    if (buf) {
        auto* dst = reinterpret_cast<uint8_t*>(buf);
        for (uint16_t i = 0; i < got; ++i) dst[i] = buf_va[i];
    }
    return static_cast<int32_t>(got);
}

int32_t xhci_bulk_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed /*speed*/, uint8_t ep_num, bool is_in,
                       uint16_t max_pkt, uint8_t* /*toggle*/, void* buf, uint32_t len) {
    auto* x = reinterpret_cast<XhciHcd*>(hcd);
    XhciSlot* sl = x->find_slot_by_addr(addr);
    if (!sl || ep_num == 0 || ep_num > 15 || (len > 0 && !buf)) return -1;
    const size_t idx = static_cast<size_t>(sl - x->slots);
    const size_t dir = is_in ? 1u : 0u;
    const uint8_t dci = static_cast<uint8_t>(ep_num * 2u + dir);
    // Reuse Intr ring area for Bulk rings on MSC slots (256B = 16 TRBs per direction)
    const size_t ring_off = XhciHcd::kOffIntr + idx * 512u + dir * 256u;

    if (!sl->bulk_cfg[dir]) {
        const size_t csz = x->csz64 ? 64u : 32u;
        if ((static_cast<size_t>(dci) + 2u) * csz > 2048u) return -1;
        auto* in_ctx = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffInCtx);
        auto* rng    = reinterpret_cast<uint8_t*>(x->dma_va + ring_off);
        for (size_t i = 0; i < 2048u; ++i) in_ctx[i] = 0;
        for (size_t i = 0; i < 256u; ++i) rng[i] = 0;

        auto* icc = reinterpret_cast<uint32_t*>(in_ctx);
        icc[1] = abi::cpu_to_le32((1u << 0) | (1u << dci));

        uint8_t max_dci = dci;
        if (sl->bulk_dci[dir ^ 1u] > max_dci) max_dci = sl->bulk_dci[dir ^ 1u];
        auto* sc = reinterpret_cast<uint32_t*>(in_ctx + csz);
        sc[0] = abi::cpu_to_le32((static_cast<uint32_t>(max_dci) << 27) | (static_cast<uint32_t>(sl->speed_id) << 20));
        sc[1] = abi::cpu_to_le32(static_cast<uint32_t>(sl->port) << 16);

        const uint32_t ep_type = is_in ? 6u : 2u; // 6=Bulk IN, 2=Bulk OUT
        auto* ep = reinterpret_cast<uint32_t*>(in_ctx + csz * (static_cast<size_t>(dci) + 1u));
        ep[1] = abi::cpu_to_le32((3u << 1) | (ep_type << 3) | (static_cast<uint32_t>(max_pkt) << 16));
        const uint64_t rpa = (x->dma_pa + ring_off) | 1ULL;
        ep[2] = abi::cpu_to_le32(static_cast<uint32_t>(rpa & 0xFFFFFFFFu));
        ep[3] = abi::cpu_to_le32(static_cast<uint32_t>(rpa >> 32));
        ep[4] = abi::cpu_to_le32(static_cast<uint32_t>(max_pkt));

        uint32_t cc = 0;
        if (!x->submit_cmd(x->dma_pa + XhciHcd::kOffInCtx, 0, kTrbCfgEp,
                           static_cast<uint32_t>(sl->slot_id) << 24, nullptr, &cc)) {
            return -1;
        }
        sl->bulk_cfg[dir] = true;
        sl->bulk_dci[dir] = dci;
        sl->bulk_enq[dir] = 0;
        sl->bulk_cycle[dir] = 1;
    }

    uint32_t done = 0;
    auto* user_p = reinterpret_cast<uint8_t*>(buf);
    auto* bounce = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffData);
    while (done < len) {
        const uint32_t chunk = (len - done > 512u) ? 512u : (len - done);
        if (!is_in) {
            for (uint32_t i = 0; i < chunk; ++i) bounce[i] = user_p[done + i];
        }
        auto* tr = reinterpret_cast<XhciTrb*>(x->dma_va + ring_off);
        if (sl->bulk_enq[dir] == 15u) {
            tr[15].param = abi::cpu_to_le64(x->dma_pa + ring_off);
            tr[15].status = 0;
            tr[15].ctrl = abi::cpu_to_le32((kTrbLink << 10) | (1u << 1) | sl->bulk_cycle[dir]);
            sl->bulk_enq[dir] = 0;
            sl->bulk_cycle[dir] ^= 1u;
        }
        const uint8_t e = sl->bulk_enq[dir]++;
        tr[e].param = abi::cpu_to_le64(x->dma_pa + XhciHcd::kOffData);
        tr[e].status = abi::cpu_to_le32(chunk);
        tr[e].ctrl = abi::cpu_to_le32((kTrbNormal << 10) | (1u << 5) | (is_in ? (1u << 2) : 0u) | sl->bulk_cycle[dir]);
        usb_mb();
        x->ring_doorbell(sl->slot_id, dci);

        uint32_t cc = 0, rem = 0;
        if (!x->wait_event(kTrbXferEvent, sl->slot_id, &cc, &rem, nullptr)) return -1;
        if (cc != 1u && cc != 13u) return -1;
        const uint32_t got = (rem <= chunk) ? (chunk - rem) : 0u;
        if (is_in) {
            for (uint32_t i = 0; i < got; ++i) user_p[done + i] = bounce[i];
        }
        done += got;
        if (got < chunk) break;
    }
    return static_cast<int32_t>(done);
}

bool xhci_hub_child_attach(UsbHcd* hcd, uint8_t hub_addr, uint8_t hub_port,
                           uint8_t hub_nports, UsbSpeed child_speed) {
    auto* x = reinterpret_cast<XhciHcd*>(hcd);
    XhciSlot* parent = x->find_slot_by_addr(hub_addr);
    if (!parent || hub_port == 0 || hub_port > 15u) return false;

    size_t idx = kMaxXhciSlots;
    for (size_t i = 0; i < kMaxXhciSlots; ++i) {
        if (!x->slots[i].active) { idx = i; break; }
    }
    if (idx >= kMaxXhciSlots) return false;

    // Mark parent hub Slot Context with Hub=1 & Number of Ports via Configure Endpoint
    const size_t csz = x->csz64 ? 64u : 32u;
    auto* in_ctx = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffInCtx);
    for (size_t i = 0; i < 2048u; ++i) in_ctx[i] = 0;
    auto* icc = reinterpret_cast<uint32_t*>(in_ctx);
    icc[1] = abi::cpu_to_le32(1u << 0); // Slot Context only
    auto* psc = reinterpret_cast<uint32_t*>(in_ctx + csz);
    psc[0] = abi::cpu_to_le32((1u << 27) | (1u << 26) | (static_cast<uint32_t>(parent->speed_id) << 20)); // Hub=1
    psc[1] = abi::cpu_to_le32((static_cast<uint32_t>(hub_nports) << 24) | (static_cast<uint32_t>(parent->port) << 16));
    uint32_t cc = 0;
    (void)x->submit_cmd(x->dma_pa + XhciHcd::kOffInCtx, 0, kTrbCfgEp,
                        static_cast<uint32_t>(parent->slot_id) << 24, nullptr, &cc);

    // Enable Slot + Address Device for the downstream hub child
    uint8_t sid = 0;
    if (!x->submit_cmd(0, 0, kTrbEnableSlot, 0, &sid, &cc) || sid == 0 || sid > x->max_slots) {
        return false;
    }

    auto* dev_ctx = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffDevCtx + idx * 2048u);
    auto* ep0_rng = reinterpret_cast<uint8_t*>(x->dma_va + XhciHcd::kOffEp0 + idx * 512u);
    for (size_t i = 0; i < 2048u; ++i) { dev_ctx[i] = 0; in_ctx[i] = 0; }
    for (size_t i = 0; i < 512u; ++i) ep0_rng[i] = 0;

    auto* dcbaa = reinterpret_cast<uint64_t*>(x->dma_va + XhciHcd::kOffDcbaa);
    dcbaa[sid] = abi::cpu_to_le64(x->dma_pa + XhciHcd::kOffDevCtx + idx * 2048u);

    const uint8_t spd_id = (child_speed == UsbSpeed::kLow) ? 2u
                         : ((child_speed == UsbSpeed::kHigh) ? 3u : 1u);
    const uint16_t mps = (spd_id == 3u) ? 64u : 8u;

    icc[1] = abi::cpu_to_le32((1u << 0) | (1u << 1));
    auto* sc = reinterpret_cast<uint32_t*>(in_ctx + csz);
    sc[0] = abi::cpu_to_le32((1u << 27) | (static_cast<uint32_t>(spd_id) << 20) | (hub_port & 0xFu));
    sc[1] = abi::cpu_to_le32(static_cast<uint32_t>(parent->port) << 16);
    if (parent->speed_id == 3u && (spd_id == 1u || spd_id == 2u)) {
        // High-Speed hub TT fields (Parent Hub Slot ID + Parent Port Number)
        sc[2] = abi::cpu_to_le32(static_cast<uint32_t>(parent->slot_id) | (static_cast<uint32_t>(hub_port) << 8));
    }

    auto* ep0 = reinterpret_cast<uint32_t*>(in_ctx + csz * 2u);
    ep0[1] = abi::cpu_to_le32((3u << 1) | (4u << 3) | (static_cast<uint32_t>(mps) << 16));
    const uint64_t ep0_pa = (x->dma_pa + XhciHcd::kOffEp0 + idx * 512u) | 1ULL;
    ep0[2] = abi::cpu_to_le32(static_cast<uint32_t>(ep0_pa & 0xFFFFFFFFu));
    ep0[3] = abi::cpu_to_le32(static_cast<uint32_t>(ep0_pa >> 32));
    ep0[4] = abi::cpu_to_le32(8u);

    usb_mb();
    if (!x->submit_cmd(x->dma_pa + XhciHcd::kOffInCtx, 0, kTrbAddrDev,
                       static_cast<uint32_t>(sid) << 24, nullptr, &cc)) {
        return false;
    }

    x->slots[idx] = XhciSlot{};
    x->slots[idx].active = true;
    x->slots[idx].slot_id = sid;
    x->slots[idx].port = parent->port;
    x->slots[idx].usb_addr = 0;
    x->slots[idx].speed_id = spd_id;
    x->slots[idx].ep0_cycle = 1;
    x->slots[idx].intr_cycle = 1;
    x->last_reset_slot = static_cast<int32_t>(idx);
    return true;
}

} // namespace

UsbHcd* probe_xhci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.mmio_va == 0 || pinfo.prog_if != kProgIfXhci) return nullptr;

    const uintptr_t mmio_va = static_cast<uintptr_t>(pinfo.mmio_va);
    uintptr_t dma_va =
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
        0x00000010002A0000ULL;
#else
        0x102A0000U;
#endif

    uint64_t dma_pa = 0;
    abi::Sqe dsq = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, dma_va, 16384u, 0, 211);
    dsq.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
    if (usr::ring_call(ring, dsq) != 0 || dma_pa == 0) return nullptr;

    auto* z = reinterpret_cast<uint8_t*>(dma_va);
    for (size_t i = 0; i < 16384u; ++i) z[i] = 0;

    g_xhci = XhciHcd{};
    g_xhci.ring = &ring;
    g_xhci.mmio = mmio_va;
    g_xhci.dma_va = dma_va;
    g_xhci.dma_pa = dma_pa;

    const uint8_t caplen = mm8(mmio_va + 0x00u);
    const uint32_t hcsparams1 = mm32(mmio_va + 0x04u);
    const uint32_t hccparams1 = mm32(mmio_va + 0x10u);
    const uint32_t dboff = mm32(mmio_va + 0x14u) & ~0x3u;
    const uint32_t rtsoff = mm32(mmio_va + 0x18u) & ~0x1Fu;
    if (caplen < 0x20u || dboff < caplen || dboff > 0x3F00u ||
        rtsoff < caplen || rtsoff > 0x3F00u) {
        return nullptr;
    }

    g_xhci.op_base = mmio_va + caplen;
    g_xhci.db_base = mmio_va + dboff;
    g_xhci.rt_base = mmio_va + rtsoff;
    g_xhci.csz64 = ((hccparams1 >> 2) & 1u) != 0;
    g_xhci.max_slots = static_cast<uint8_t>(hcsparams1 & 0xFFu);
    if (g_xhci.max_slots == 0u) return nullptr;
    if (g_xhci.max_slots > 16u) g_xhci.max_slots = 16u;
    const uint8_t nports = static_cast<uint8_t>((hcsparams1 >> 24) & 0xFFu);

    // Perform xHCI USBLEGSUP BIOS-to-OS handoff before touching USBCMD/HCRST,
    // otherwise resetting an SMM-owned controller can fire a system-wide SMI freeze.
    {
        constexpr uint32_t kMaxStride = (sizeof(void*) == 8) ? 0x10000u : 0x8000u;
        const uint32_t mapped_limit = (pinfo.bar0_size == 0u) ? 0x4000u
            : ((pinfo.bar0_size < kMaxStride) ? pinfo.bar0_size : kMaxStride);
        uint32_t ext_off = ((hccparams1 >> 16) & 0xFFFFu) << 2;
        for (uint32_t step = 0; step < 64u && ext_off >= caplen && ext_off + 8u <= mapped_limit; ++step) {
            const uint32_t cap = mm32(mmio_va + ext_off);
            if (cap == 0xFFFFFFFFu) break;
            const uint8_t cap_id = static_cast<uint8_t>(cap & 0xFFu);
            if (cap_id == 1u) { // USB Legacy Support Capability (USBLEGSUP)
                if ((cap & (1u << 16)) != 0u) {
                    w32(mmio_va + ext_off, cap | (1u << 24)); // Request OS ownership
                    for (int i = 0; i < 500; ++i) {
                        if ((mm32(mmio_va + ext_off) & (1u << 16)) == 0u) break;
                        usb_delay(ring, 1);
                    }
                    const uint32_t post = mm32(mmio_va + ext_off);
                    if ((post & (1u << 16)) != 0u) {
                        w32(mmio_va + ext_off, (post & ~(1u << 16)) | (1u << 24));
                    }
                }
                // Disable all xHCI legacy SMI enables and clear pending W1C SMI status bits.
                uint32_t ctl = mm32(mmio_va + ext_off + 4u);
                ctl &= ~((1u << 0) | (1u << 4) | (1u << 13) | (1u << 14) | (1u << 15));
                ctl |= (1u << 29) | (1u << 30) | (1u << 31);
                w32(mmio_va + ext_off + 4u, ctl);
                break;
            }
            const uint32_t next = (cap >> 8) & 0xFFu;
            if (next == 0u) break;
            ext_off += next << 2;
        }
    }

    // Halt controller & issue HCRST
    w32(g_xhci.op_base + 0x00u, mm32(g_xhci.op_base + 0x00u) & ~1u);
    for (int i = 0; i < 100 && (mm32(g_xhci.op_base + 0x04u) & 1u) == 0; ++i) usb_delay(ring, 1);

    w32(g_xhci.op_base + 0x00u, 1u << 1); // HCRST
    for (int i = 0; i < 200; ++i) {
        if ((mm32(g_xhci.op_base + 0x00u) & (1u << 1)) == 0 &&
            (mm32(g_xhci.op_base + 0x04u) & (1u << 11)) == 0) break;
        usb_delay(ring, 1);
    }

    // Configure MaxSlotsEn, DCBAAP, CRCR
    w32(g_xhci.op_base + 0x38u, g_xhci.max_slots);
    w64(g_xhci.op_base + 0x30u, dma_pa + XhciHcd::kOffDcbaa);
    w64(g_xhci.op_base + 0x18u, (dma_pa + XhciHcd::kOffCmd) | 1ULL); // RCS = 1

    // Configure Interrupter 0 Event Ring
    auto* erst = reinterpret_cast<XhciErstEntry*>(dma_va + XhciHcd::kOffErst);
    erst[0].base = abi::cpu_to_le64(dma_pa + XhciHcd::kOffEvt);
    erst[0].size = abi::cpu_to_le32(kRingTrbs);
    erst[0].rsvd = 0;
    w32(g_xhci.rt_base + 0x28u, 1u); // ERSTSZ = 1
    w64(g_xhci.rt_base + 0x38u, dma_pa + XhciHcd::kOffEvt); // ERDP
    w64(g_xhci.rt_base + 0x30u, dma_pa + XhciHcd::kOffErst); // ERSTBA
    w32(g_xhci.rt_base + 0x24u, 0u); // IMOD = 0
    w32(g_xhci.rt_base + 0x20u, 3u); // IMAN.IP clear + IMAN.IE = 1

    // Claim PCI IRQ for interrupt-driven completions if available
    if (pinfo.irq > 0 && pinfo.irq < 128u) {
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 214)) == 0) {
            g_xhci.irq_id = pinfo.irq;
        }
    }

    // Start xHCI (USBCMD.RS = 1 | USBCMD.INTE = 1)
    w32(g_xhci.op_base + 0x00u, (1u << 0) | (1u << 2));
    for (int i = 0; i < 100 && (mm32(g_xhci.op_base + 0x04u) & 1u) != 0; ++i) usb_delay(ring, 1);

    g_xhci.base.name = "xhci";
    g_xhci.base.num_ports = nports > 8u ? 8u : nports;
    g_xhci.base.port_reset = xhci_port_reset;
    g_xhci.base.control_xfer = xhci_control_xfer;
    g_xhci.base.intr_in = xhci_intr_in;
    g_xhci.base.isoc_out = nullptr;
    g_xhci.base.bulk_xfer = xhci_bulk_xfer;
    g_xhci.base.hub_child_attach = xhci_hub_child_attach;
    return &g_xhci.base;
}

} // namespace usb
