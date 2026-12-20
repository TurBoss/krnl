// Generic Synopsys DesignWare USB 2.0 OTG (DWC2) Host Controller Driver (Buffer DMA mode)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "common/mem.h"
#include "core/usb.h"

namespace usb {
namespace {

// DWC2 Core Global Registers
constexpr uint32_t kGAhbCfg    = 0x008u;
constexpr uint32_t kGUsbCfg    = 0x00Cu;
constexpr uint32_t kGRstCtl    = 0x010u;
constexpr uint32_t kGIntSts    = 0x014u;
constexpr uint32_t kGIntMsk    = 0x018u;
constexpr uint32_t kGRxFSiz    = 0x024u;
constexpr uint32_t kGNpTxFSiz  = 0x028u;
constexpr uint32_t kGSnpsId    = 0x040u;
constexpr uint32_t kHPtxFSiz   = 0x100u;

// DWC2 Host Registers
constexpr uint32_t kHCfg       = 0x400u;
constexpr uint32_t kHAIntMsk   = 0x418u;
constexpr uint32_t kHPrt0      = 0x440u;
constexpr uint32_t kHChanBase  = 0x500u;
constexpr uint32_t kHChanSize  = 0x020u;

// Per-channel register offsets
constexpr uint32_t kHcChar     = 0x00u;
constexpr uint32_t kHcSplt     = 0x04u;
constexpr uint32_t kHcInt      = 0x08u;
constexpr uint32_t kHcIntMsk   = 0x0Cu;
constexpr uint32_t kHcTSiz     = 0x10u;
constexpr uint32_t kHcDma      = 0x14u;

// GAHBCFG bits
constexpr uint32_t kGAhbGlblIntr = 1u << 0;
constexpr uint32_t kGAhbDmaEn    = 1u << 5;

// GUSBCFG bits
constexpr uint32_t kGUsbForceHst = 1u << 29;
constexpr uint32_t kGUsbForceDev = 1u << 30;

// GRSTCTL bits
constexpr uint32_t kGRstCSft     = 1u << 0;
constexpr uint32_t kGRstRxFFlsh  = 1u << 4;
constexpr uint32_t kGRstTxFFlsh  = 1u << 5;
constexpr uint32_t kGRstAhbIdle  = 1u << 31;

// GINTSTS / GINTMSK bits
constexpr uint32_t kGIntPrtInt   = 1u << 24;
constexpr uint32_t kGIntHChInt   = 1u << 25;

// HPRT0 bits
constexpr uint32_t kHPrtConnSts   = 1u << 0;
constexpr uint32_t kHPrtConnDet   = 1u << 1;
constexpr uint32_t kHPrtEna       = 1u << 2;
constexpr uint32_t kHPrtEnChng    = 1u << 3;
constexpr uint32_t kHPrtOvrChng   = 1u << 5;
constexpr uint32_t kHPrtRst       = 1u << 8;
constexpr uint32_t kHPrtPwr       = 1u << 12;
constexpr uint32_t kHPrtW1cMask   = kHPrtConnDet | kHPrtEna | kHPrtEnChng | kHPrtOvrChng;

// HCCHAR bits
constexpr uint32_t kHcEpDirIn     = 1u << 15;
constexpr uint32_t kHcLSpdDev     = 1u << 17;
constexpr uint32_t kHcChDis       = 1u << 30;
constexpr uint32_t kHcChEna       = 1u << 31;

// HCINT bits
constexpr uint32_t kHcIntXferComp = 1u << 0;
constexpr uint32_t kHcIntChHltd   = 1u << 1;
constexpr uint32_t kHcIntAhbErr   = 1u << 2;
constexpr uint32_t kHcIntStall    = 1u << 3;
constexpr uint32_t kHcIntNak      = 1u << 4;
constexpr uint32_t kHcIntXactErr  = 1u << 7;
constexpr uint32_t kHcIntBblErr   = 1u << 8;
constexpr uint32_t kHcIntTglErr   = 1u << 10;
constexpr uint32_t kHcIntErrMask  = kHcIntAhbErr | kHcIntStall | kHcIntXactErr | kHcIntBblErr | kHcIntTglErr;

// HCTSIZ PID values
constexpr uint32_t kPidData0      = 0u;
constexpr uint32_t kPidData1      = 2u;
constexpr uint32_t kPidSetup      = 3u;

constexpr uint32_t kMaxChans      = 8u; // ch 0 reserved for control; ch 1..7 for pipes

struct Dwc2PipeState {
    uint8_t  ch = 0;
    uint8_t  toggle = kPidData0;
    bool     busy = false;
    uint32_t active_n = 0;
    uint32_t active_len = 0;
    uint32_t active_pkts = 0;
};

struct Dwc2Hcd : UsbHcd {
    volatile uint32_t* regs = nullptr;
    uintptr_t ctrl_va = 0;
    uint64_t  ctrl_pa = 0;
    bool      chan_used[kMaxChans]{};
    bool      port_chg = false;

    uint32_t r32(uint32_t off) const { return abi::le32_to_cpu(regs[off / 4u]); }
    void w32(uint32_t off, uint32_t v) { regs[off / 4u] = abi::cpu_to_le32(v); }

    uint32_t ch_r32(uint32_t ch, uint32_t off) const { return r32(kHChanBase + ch * kHChanSize + off); }
    void ch_w32(uint32_t ch, uint32_t off, uint32_t v) { w32(kHChanBase + ch * kHChanSize + off, v); }

    void flush_fifos() {
        w32(kGRstCtl, kGRstTxFFlsh | (0x10u << 6));
        for (uint32_t i = 0; i < 100000u && (r32(kGRstCtl) & kGRstTxFFlsh); ++i) {}
        w32(kGRstCtl, kGRstRxFFlsh);
        for (uint32_t i = 0; i < 100000u && (r32(kGRstCtl) & kGRstRxFFlsh); ++i) {}
    }

    void halt_chan(uint32_t ch) {
        const uint32_t hcchar = ch_r32(ch, kHcChar);
        if (hcchar & kHcChEna) {
            ch_w32(ch, kHcChar, hcchar | kHcChDis);
            for (uint32_t i = 0; i < 50000u && (ch_r32(ch, kHcChar) & kHcChEna); ++i) {}
        }
        ch_w32(ch, kHcInt, 0xFFFFFFFFu);
    }

    void start_chan(uint32_t ch, uint8_t addr, UsbSpeed speed, uint8_t ep, bool in,
                    uint8_t ep_type, uint16_t mps, uint32_t pid, uint64_t dma_pa, uint32_t len, uint32_t* out_pkts = nullptr) {
        if (mps == 0) mps = 8u;
        const uint32_t pkts = (len == 0) ? 1u : ((len + mps - 1u) / mps);
        if (out_pkts) *out_pkts = pkts;

        ch_w32(ch, kHcInt, 0xFFFFFFFFu);
        ch_w32(ch, kHcIntMsk, kHcIntChHltd | kHcIntXferComp | kHcIntNak | kHcIntErrMask);
        ch_w32(ch, kHcSplt, 0u);
        ch_w32(ch, kHcTSiz, (pid << 29) | ((pkts & 0x3FFu) << 19) | (len & 0x7FFFFu));
        ch_w32(ch, kHcDma, static_cast<uint32_t>(dma_pa));
        usb_mb();

        uint32_t hcchar = (mps & 0x7FFu) |
                          ((static_cast<uint32_t>(ep) & 0xFu) << 11) |
                          (in ? kHcEpDirIn : 0u) |
                          (speed == UsbSpeed::kLow ? kHcLSpdDev : 0u) |
                          ((static_cast<uint32_t>(ep_type) & 0x3u) << 18) |
                          (1u << 20) | // MC = 1
                          ((static_cast<uint32_t>(addr) & 0x7Fu) << 22) |
                          kHcChEna;
        ch_w32(ch, kHcChar, hcchar);
    }

    int32_t wait_ctrl_chan(uint32_t req_len, bool in) {
        for (uint32_t t = 0; t < 2000u; ++t) {
            const uint32_t st = ch_r32(0, kHcInt);
            if (st & kHcIntXferComp) {
                ch_w32(0, kHcInt, 0xFFFFFFFFu);
                if (!in) return static_cast<int32_t>(req_len);
                const uint32_t rem = ch_r32(0, kHcTSiz) & 0x7FFFFu;
                return static_cast<int32_t>(req_len > rem ? req_len - rem : 0u);
            }
            if (st & kHcIntErrMask) {
                halt_chan(0);
                return -1;
            }
            if (st & kHcIntNak) {
                ch_w32(0, kHcInt, kHcIntNak);
            }
            if ((st & kHcIntChHltd) && !(st & kHcIntXferComp)) {
                ch_w32(0, kHcInt, 0xFFFFFFFFu);
                return -1;
            }
            if ((t & 31u) == 31u) usb_delay(*ring, 1u);
        }
        halt_chan(0);
        return -1;
    }
};

int32_t dwc2_control_xfer(UsbHcd* base, uint8_t addr, UsbSpeed speed, uint16_t max_pkt,
                          const SetupPacket& setup, void* data, uint16_t len) {
    auto* d = static_cast<Dwc2Hcd*>(base);
    if (len > 4096u) return -1;
    const bool in = (setup.bmRequestType & 0x80u) != 0u;
    auto* buf = reinterpret_cast<uint8_t*>(d->ctrl_va);

    // 1. SETUP stage
    __builtin_memcpy(buf, &setup, sizeof(setup));
    d->start_chan(0, addr, speed, 0, false, 0, max_pkt, kPidSetup, d->ctrl_pa, sizeof(setup));
    if (d->wait_ctrl_chan(sizeof(setup), false) < 0) return -1;

    // 2. Optional DATA stage
    int32_t got = 0;
    if (len > 0) {
        if (!in && data) __builtin_memcpy(buf, data, len);
        d->start_chan(0, addr, speed, 0, in, 0, max_pkt, kPidData1, d->ctrl_pa, len);
        got = d->wait_ctrl_chan(len, in);
        if (got < 0) return -1;
        if (in && data && got > 0) __builtin_memcpy(data, buf, static_cast<size_t>(got));
    }

    // 3. STATUS stage (opposite direction, 0 bytes, DATA1)
    d->start_chan(0, addr, speed, 0, !in, 0, max_pkt, kPidData1, d->ctrl_pa, 0);
    if (d->wait_ctrl_chan(0, !in) < 0) return -1;
    return got;
}

bool dwc2_pipe_open(UsbHcd* base, UsbPipe* p) {
    auto* d = static_cast<Dwc2Hcd*>(base);
    uint8_t ch = 0;
    for (uint8_t i = 1; i < kMaxChans; ++i) {
        if (!d->chan_used[i]) { ch = i; break; }
    }
    if (!ch) return false;
    auto* st = usr::make<Dwc2PipeState>();
    if (!st) return false;
    st->ch = ch;
    st->toggle = kPidData0;
    d->chan_used[ch] = true;
    d->w32(kHAIntMsk, d->r32(kHAIntMsk) | (1u << ch));
    p->hc_va = reinterpret_cast<uintptr_t>(st);
    return true;
}

void dwc2_pipe_queue(UsbHcd* base, UsbPipe* p, uint32_t n) {
    auto* d = static_cast<Dwc2Hcd*>(base);
    auto* st = reinterpret_cast<Dwc2PipeState*>(p->hc_va);
    if (!st || st->busy) return;
    UsbXfer& x = p->slot(n);
    const uint8_t ep_type = p->is_intr ? 3u : 2u; // Int=3, Bulk=2
    st->busy = true;
    st->active_n = n;
    st->active_len = x.len;
    d->start_chan(st->ch, p->dev_addr, p->speed, p->ep_num, p->is_in, ep_type, p->max_pkt,
                  st->toggle, p->data_pa(x.buf), x.len, &st->active_pkts);
}

void dwc2_pipe_poll(UsbHcd* base, UsbPipe* p) {
    auto* d = static_cast<Dwc2Hcd*>(base);
    auto* st = reinterpret_cast<Dwc2PipeState*>(p->hc_va);
    if (!st) return;

    if (st->busy) {
        const uint32_t hcint = d->ch_r32(st->ch, kHcInt);
        if (hcint & kHcIntXferComp) {
            d->ch_w32(st->ch, kHcInt, 0xFFFFFFFFu);
            UsbXfer& x = p->slot(st->active_n);
            const uint32_t rem = d->ch_r32(st->ch, kHcTSiz) & 0x7FFFFu;
            const uint32_t actual = p->is_in ? (st->active_len > rem ? st->active_len - rem : 0u) : st->active_len;
            const uint32_t mps = p->max_pkt ? p->max_pkt : 8u;
            const uint32_t pkts_done = (actual == 0) ? 1u : ((actual + mps - 1u) / mps);
            if (pkts_done & 1u) st->toggle = (st->toggle == kPidData0) ? kPidData1 : kPidData0;
            x.len = actual;
            x.state = XferState::kDone;
            st->busy = false;
        } else if (hcint & kHcIntErrMask) {
            d->halt_chan(st->ch);
            p->slot(st->active_n).state = XferState::kError;
            st->busy = false;
        } else if (hcint & kHcIntNak) {
            // Re-arm on NAK (normal for idle interrupt IN endpoints like HID keyboard/mouse).
            d->ch_w32(st->ch, kHcInt, 0xFFFFFFFFu);
            UsbXfer& x = p->slot(st->active_n);
            const uint8_t ep_type = p->is_intr ? 3u : 2u;
            d->start_chan(st->ch, p->dev_addr, p->speed, p->ep_num, p->is_in, ep_type, p->max_pkt,
                          st->toggle, p->data_pa(x.buf), st->active_len, &st->active_pkts);
        }
    }

    // Launch next queued transfer if channel is now free.
    if (!st->busy) {
        for (uint32_t n = p->head; n != p->tail; ++n) {
            if (p->slot(n).state == XferState::kPending) {
                dwc2_pipe_queue(base, p, n);
                break;
            }
        }
    }
}

bool dwc2_pipe_reset(UsbHcd* base, UsbPipe* p) {
    auto* d = static_cast<Dwc2Hcd*>(base);
    auto* st = reinterpret_cast<Dwc2PipeState*>(p->hc_va);
    if (!st) return false;
    d->halt_chan(st->ch);
    st->busy = false;
    st->toggle = kPidData0;
    return true;
}

void dwc2_pipe_close(UsbHcd* base, UsbPipe* p) {
    auto* d = static_cast<Dwc2Hcd*>(base);
    auto* st = reinterpret_cast<Dwc2PipeState*>(p->hc_va);
    if (!st) return;
    d->halt_chan(st->ch);
    d->w32(kHAIntMsk, d->r32(kHAIntMsk) & ~(1u << st->ch));
    d->chan_used[st->ch] = false;
    usr::destroy(st);
    p->hc_va = 0;
}

bool dwc2_port_connected(UsbHcd* base, uint8_t port) {
    if (port != 0) return false;
    auto* d = static_cast<Dwc2Hcd*>(base);
    return (d->r32(kHPrt0) & kHPrtConnSts) != 0u;
}

bool dwc2_port_changed(UsbHcd* base, uint8_t port) {
    if (port != 0) return false;
    auto* d = static_cast<Dwc2Hcd*>(base);
    const uint32_t hprt = d->r32(kHPrt0);
    const bool chg = d->port_chg || ((hprt & (kHPrtConnDet | kHPrtEnChng)) != 0u);
    if (hprt & (kHPrtConnDet | kHPrtEnChng)) {
        d->w32(kHPrt0, (hprt & ~kHPrtW1cMask) | (hprt & (kHPrtConnDet | kHPrtEnChng)));
    }
    d->port_chg = false;
    return chg;
}

bool dwc2_port_reset(UsbHcd* base, uint8_t port, UsbSpeed* out_speed) {
    if (port != 0) return false;
    auto* d = static_cast<Dwc2Hcd*>(base);
    uint32_t hprt = d->r32(kHPrt0);
    if (!(hprt & kHPrtConnSts)) return false;

    hprt &= ~kHPrtW1cMask;
    d->w32(kHPrt0, hprt | kHPrtRst);
    usb_sleep_ms(*d->ring, 50u);
    d->w32(kHPrt0, hprt & ~kHPrtRst);
    usb_sleep_ms(*d->ring, 20u);

    hprt = d->r32(kHPrt0);
    if (!(hprt & kHPrtConnSts)) return false;
    const uint32_t spd = (hprt >> 17) & 0x3u;
    if (out_speed) {
        *out_speed = (spd == 0u) ? UsbSpeed::kHigh : (spd == 2u) ? UsbSpeed::kLow : UsbSpeed::kFull;
    }
    return true;
}

bool dwc2_irq_enable(UsbHcd* base, uint32_t irq) {
    auto* d = static_cast<Dwc2Hcd*>(base);
    if (!irq) return false;
    if (usr::ring_call(*d->ring, usr::make_sqe(abi::OpCode::kIrqClaim, irq, 0, 0, 0, 210)) != 0) return false;
    d->irq_id = irq;
    d->w32(kGIntMsk, kGIntPrtInt | kGIntHChInt);
    d->w32(kGAhbCfg, d->r32(kGAhbCfg) | kGAhbGlblIntr);
    return true;
}

bool dwc2_irq_ack(UsbHcd* base) {
    auto* d = static_cast<Dwc2Hcd*>(base);
    const uint32_t sts = d->r32(kGIntSts);
    if (!(sts & (kGIntPrtInt | kGIntHChInt))) return false;
    if (sts & kGIntPrtInt) {
        const uint32_t hprt = d->r32(kHPrt0);
        if (hprt & (kHPrtConnDet | kHPrtEnChng | kHPrtOvrChng)) {
            d->port_chg = true;
            d->w32(kHPrt0, (hprt & ~kHPrtW1cMask) | (hprt & (kHPrtConnDet | kHPrtEnChng | kHPrtOvrChng)));
        }
    }
    d->w32(kGIntSts, sts);
    return true;
}

void dwc2_stop(UsbHcd* base) {
    auto* d = static_cast<Dwc2Hcd*>(base);
    for (uint32_t i = 0; i < kMaxChans; ++i) d->halt_chan(i);
    d->w32(kGIntMsk, 0u);
    d->w32(kGAhbCfg, 0u);
    if (d->ctrl_va) usr::ring_call(*d->ring, usr::make_sqe(abi::OpCode::kUnmap, 0, d->ctrl_va, 4096u, 0, 211));
    usr::destroy(d);
}

} // namespace

UsbHcd* probe_dwc2_mmio(abi::IoRing& ring, uintptr_t mmio) {
    if (!mmio) return nullptr;
    auto* regs = reinterpret_cast<volatile uint32_t*>(mmio);
    const uint32_t snpsid = abi::le32_to_cpu(regs[kGSnpsId / 4u]);
    // Synopsys OTG ID starts with 0x4F54 ("OT")
    if ((snpsid & 0xFFFF0000u) != 0x4F540000u) return nullptr;

    auto* d = usr::make<Dwc2Hcd>();
    if (!d) return nullptr;
    d->regs = regs;
    d->ring = &ring;
    d->name = "dwc2";
    d->num_ports = 1u;
    d->max_ctrl = 4096u;
    d->max_buf = 16384u;
    d->control_xfer = dwc2_control_xfer;
    d->pipe_open = dwc2_pipe_open;
    d->pipe_queue = dwc2_pipe_queue;
    d->pipe_poll = dwc2_pipe_poll;
    d->pipe_reset = dwc2_pipe_reset;
    d->pipe_close = dwc2_pipe_close;
    d->port_connected = dwc2_port_connected;
    d->port_changed = dwc2_port_changed;
    d->port_reset = dwc2_port_reset;
    d->irq_enable = dwc2_irq_enable;
    d->irq_ack = dwc2_irq_ack;
    d->stop = dwc2_stop;

    // Allocate 4 KiB DMA bounce page for control transfers.
    uint64_t pa = 0, va = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, 4096u, 0, 212);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    q.aux[1] = reinterpret_cast<uintptr_t>(&va);
    q.aux[2] = 0x100000000ULL;
    if (usr::ring_call(ring, q) != 0 || !pa || !va) {
        usr::destroy(d);
        return nullptr;
    }
    d->ctrl_pa = pa;
    d->ctrl_va = static_cast<uintptr_t>(va);

    // Core soft reset
    for (uint32_t i = 0; i < 100000u && !(d->r32(kGRstCtl) & kGRstAhbIdle); ++i) {}
    d->w32(kGRstCtl, kGRstCSft);
    for (uint32_t i = 0; i < 100000u && (d->r32(kGRstCtl) & kGRstCSft); ++i) {}
    usb_sleep_ms(ring, 10u);

    // Force Host Mode
    uint32_t usbcfg = d->r32(kGUsbCfg);
    usbcfg = (usbcfg & ~kGUsbForceDev) | kGUsbForceHst;
    d->w32(kGUsbCfg, usbcfg);
    usb_sleep_ms(ring, 25u);

    // Configure FIFOs and enable Buffer DMA mode
    d->w32(kGRxFSiz, 1024u);
    d->w32(kGNpTxFSiz, (1024u << 16) | 1024u);
    d->w32(kHPtxFSiz, (1024u << 16) | 2048u);
    d->flush_fifos();

    d->w32(kHCfg, 0u); // 30/60 MHz PHY clock
    d->w32(kGIntSts, 0xFFFFFFFFu);
    d->w32(kGIntMsk, 0u);
    d->w32(kHAIntMsk, 0x1u); // channel 0
    d->w32(kGAhbCfg, kGAhbDmaEn);

    // Power on root port 0
    const uint32_t hprt = d->r32(kHPrt0) & ~kHPrtW1cMask;
    d->w32(kHPrt0, hprt | kHPrtPwr);
    usb_sleep_ms(ring, 20u);

    return d;
}

} // namespace usb
