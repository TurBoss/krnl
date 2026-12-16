// USB CDC Ethernet Control Model network driver (CDC 1.2 ECM; e.g. Realtek RTL8152/RTL8153)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb.h"
#include "drivers/nic.h"

namespace net {
namespace {

constexpr uint8_t  kReqSetPacketFilter = 0x43u;
constexpr uint16_t kFilterAllMulticast = 1u << 1, kFilterDirected = 1u << 2, kFilterBroadcast = 1u << 3;
constexpr uint8_t  kNotifyConnection = 0x00u;

constexpr uint32_t kRxBufs = 64, kTxBufs = 32;

struct EcmDev {
    NicDev       base{};
    usb::UsbHcd* hcd = nullptr;
    abi::IoRing* ring = nullptr;
    usb::UsbPipe rx{}, tx{}, notify{};
    uint32_t     max_frame = 1514;
    uint32_t     tx_next = 0, tx_busy = 0; // data buffers are used and completed in order
    bool         held[kRxBufs]{};          // buffers the network stack is reading
    bool         link = true;              // until the device reports otherwise, which is optional
    bool         gone = false;             // the device no longer answers
};

inline EcmDev* self(NicDev* n) { return reinterpret_cast<EcmDev*>(n); }

void rx_fill(EcmDev* d) {
    for (uint32_t i = 0; i < d->rx.bufs; ++i) {
        if (!d->held[i]) (void)usb::usb_pipe_submit(d->hcd, &d->rx, i, d->rx.buf_size);
    }
}

void recover(EcmDev* d, usb::UsbPipe* p) {
    if (!usb::usb_pipe_recover(d->hcd, p)) d->gone = true;
}

void poll_notify(EcmDev* d) {
    if (!d->notify.slots || d->gone) return;
    usb::UsbXfer x{};
    while (usb::usb_pipe_next(d->hcd, &d->notify, &x)) {
        if (x.state != usb::XferState::kDone) {
            recover(d, &d->notify);
            if (!d->gone) (void)usb::usb_pipe_submit(d->hcd, &d->notify, 0, d->notify.max_pkt);
            return;
        }
        const uint8_t* n = d->notify.data(0);
        if (x.len >= 8u && n[0] == 0xA1u && n[1] == kNotifyConnection) d->link = abi::rd_le16(n + 2) != 0u;
        (void)usb::usb_pipe_submit(d->hcd, &d->notify, 0, d->notify.max_pkt);
    }
}

void reap_tx(EcmDev* d) {
    usb::UsbXfer x{};
    while (!d->gone && usb::usb_pipe_next(d->hcd, &d->tx, &x)) {
        if (x.state != usb::XferState::kDone) {
            recover(d, &d->tx);
            d->tx_busy = 0;
            return;
        }
        if (x.buf != usb::kNoBuf) --d->tx_busy;
    }
}

void ecm_tx_poll(NicDev* n) {
    reap_tx(self(n));
    poll_notify(self(n));
}

void ecm_tx_frame(NicDev* n, abi::IoRing& ring, const uint8_t* frame, size_t len) {
    auto* d = self(n);
    if (!len || len > d->max_frame) return;
    // A frame takes one buffer and up to two transfers.
    auto full = [&] { return d->tx_busy == d->tx.bufs || d->tx.tail - d->tx.head + 2u > d->tx.slots; };
    reap_tx(d);
    for (uint32_t t = 0; full() && t < 4096u && !d->gone; ++t) {
        usb::usb_delay(ring, 1u);
        reap_tx(d);
    }
    if (d->gone || full()) return;
    const uint32_t buf = d->tx_next;
    uint8_t* dst = d->tx.data(buf);
    nic_fast_copy(dst, frame, len);
    while (len < 60u) dst[len++] = 0u;
    if (!usb::usb_pipe_submit(d->hcd, &d->tx, buf, static_cast<uint32_t>(len))) return;
    d->tx_next = buf + 1u == d->tx.bufs ? 0u : buf + 1u;
    ++d->tx_busy;
    // A short packet ends a frame, so one that fills its last packet is followed by an empty one.
    if (len % d->tx.max_pkt == 0u) (void)usb::usb_pipe_submit(d->hcd, &d->tx, usb::kNoBuf, 0u);
}

bool ecm_tx_frame_direct(NicDev* /*self*/, abi::IoRing& /*ring*/, uint32_t /*shm_id*/, uint32_t /*shm_off*/, size_t /*len*/) {
    return false;
}

bool ecm_rx_has_pending(const NicDev* n) {
    auto* d = self(const_cast<NicDev*>(n));
    if (d->gone) return false;
    if (d->rx.head == d->rx.done) d->hcd->pipe_poll(d->hcd, &d->rx);
    return d->rx.head != d->rx.done;
}

bool ecm_rx_pop(NicDev* n, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = self(n);
    usb::UsbXfer x{};
    while (!d->gone && usb::usb_pipe_next(d->hcd, &d->rx, &x)) {
        if (x.state != usb::XferState::kDone) {
            ++d->base.rx_overflows;
            recover(d, &d->rx);
            if (!d->gone) rx_fill(d);
            return false;
        }
        if (x.len < 14u || x.len > d->max_frame) {
            (void)usb::usb_pipe_submit(d->hcd, &d->rx, x.buf, d->rx.buf_size);
            continue;
        }
        d->held[x.buf] = true;
        *frame_out = d->rx.data(x.buf);
        *len_out   = x.len;
        *token_out = x.buf;
        return true;
    }
    return false;
}

void ecm_rx_repost(NicDev* n, uint32_t token) {
    auto* d = self(n);
    if (token >= d->rx.bufs || !d->held[token]) return;
    d->held[token] = false;
    ++d->base.rx_reposted;
    if (!d->gone) (void)usb::usb_pipe_submit(d->hcd, &d->rx, token, d->rx.buf_size);
}

void ecm_ack_irq(NicDev* n) { self(n)->hcd->irq_ack(self(n)->hcd); }

// iMACAddress names a string of twelve hexadecimal digits in UTF-16.
bool read_mac(usb::UsbHcd* hcd, const usb::UsbEcmFunction& f, uint8_t mac[6]) {
    auto get_string = [&](uint8_t index, uint16_t lang, uint8_t* buf) {
        const usb::SetupPacket s = usb::make_setup(0x80u, usb::kReqGetDescriptor,
                                                   static_cast<uint16_t>((usb::kDescString << 8) | index), lang, 255u);
        const int32_t n = hcd->control_xfer(hcd, f.dev_addr, f.speed, f.ep0_max_pkt, s, buf, 255u);
        return n >= 4 && buf[1] == usb::kDescString ? (buf[0] < n ? static_cast<int32_t>(buf[0]) : n) : 0;
    };
    uint8_t buf[255]{};
    if (!f.mac_string || get_string(0, 0, buf) < 4) return false;
    const uint16_t lang = abi::rd_le16(buf + 2);
    if (get_string(f.mac_string, lang, buf) < 2 + 12 * 2) return false;
    for (uint32_t i = 0; i < 12u; ++i) {
        const uint16_t c = abi::rd_le16(buf + 2u + i * 2u);
        uint32_t v = 0;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10u;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10u;
        else return false;
        mac[i / 2u] = static_cast<uint8_t>((mac[i / 2u] << 4) | v);
    }
    return (mac[0] & 1u) == 0u;
}

void set_endpoint(usb::UsbPipe& p, const usb::UsbEcmFunction& f, uint8_t ep, bool is_in, uint16_t max_pkt, uint8_t burst) {
    p = usb::UsbPipe{};
    p.dev_addr    = f.dev_addr;
    p.ep0_max_pkt = f.ep0_max_pkt;
    p.speed       = f.speed;
    p.ep_num      = ep;
    p.is_in       = is_in;
    p.max_pkt     = max_pkt;
    p.max_burst   = burst;
}

bool start(EcmDev* d, const usb::UsbEcmFunction& f) {
    usb::UsbHcd* hcd = d->hcd;
    auto request = [&](uint8_t type, uint8_t req, uint16_t value, uint8_t iface) {
        return hcd->control_xfer(hcd, f.dev_addr, f.speed, f.ep0_max_pkt,
                                 usb::make_setup(type, req, value, iface, 0u), nullptr, 0u) >= 0;
    };
    if (!read_mac(hcd, f, d->base.mac)) return false;
    if (f.max_segment >= 60u && f.max_segment < d->max_frame) d->max_frame = f.max_segment;

    // Alternate setting 0 has no endpoints and resets the function, the other one starts it.
    if (f.data_alt != 0u && (!request(0x01u, usb::kReqSetInterface, 0u, f.data_iface) ||
                             !request(0x01u, usb::kReqSetInterface, f.data_alt, f.data_iface))) return false;

    set_endpoint(d->rx, f, f.ep_in, true, f.max_pkt_in, f.burst_in);
    d->rx.slots = d->rx.bufs = kRxBufs;
    d->rx.buf_size = 2048;
    set_endpoint(d->tx, f, f.ep_out, false, f.max_pkt_out, f.burst_out);
    d->tx.slots = 2 * kTxBufs;
    d->tx.bufs = kTxBufs;
    d->tx.buf_size = 2048;
    if (!usb::usb_pipe_open(hcd, &d->rx) || !usb::usb_pipe_open(hcd, &d->tx)) return false;
    rx_fill(d);

    // Optional request: devices without a filter pass everything and may stall it.
    (void)request(0x21u, kReqSetPacketFilter, kFilterDirected | kFilterBroadcast | kFilterAllMulticast, f.ctrl_iface);

    if (!f.ep_notify || !f.max_pkt_notify) return true;
    set_endpoint(d->notify, f, f.ep_notify, true, f.max_pkt_notify, 0u);
    d->notify.is_intr  = true;
    d->notify.interval = f.notify_interval;
    d->notify.slots    = 2;
    d->notify.bufs     = 1;
    d->notify.buf_size = 1024;
    if (!usb::usb_pipe_open(hcd, &d->notify)) {
        d->notify = usb::UsbPipe{};
        return true;
    }
    (void)usb::usb_pipe_submit(hcd, &d->notify, 0, d->notify.max_pkt);
    return true;
}

bool ecm_link_up(NicDev* n) {
    auto* d = self(n);
    poll_notify(d);
    return !d->gone && d->link;
}

void ecm_stop(NicDev* n, abi::IoRing& /*ring*/) {
    usb::close_controller(self(n)->hcd);
}

} // namespace

NicDev* probe_usb_ecm_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo, uint32_t pid) {
    if (pinfo.prog_if != usb::kProgIfXhci && pinfo.prog_if != usb::kProgIfEhci) return nullptr; // queued transfers
    usb::UsbHcd* hcd = usb::open_controller(ring, pinfo, pid);
    if (!hcd) return nullptr;
    usb::UsbBus bus{};
    NicProbe<EcmDev> probe(ring);
    EcmDev* d = probe.dev;
    if (d) {
        d->hcd = hcd;
        d->ring = &ring;
    }
    if (!d || !usb::enumerate_bus(hcd, ring, &bus, usb::kClassComm, usb::kSubClassEcm) || !bus.ecm.present || !start(d, bus.ecm)) {
        usb::close_controller(hcd);
        return nullptr;
    }
    usb::keep_controller(hcd, "net-srv");

    NicDev& b = d->base;
    if (hcd->irq_enable && hcd->irq_enable(hcd, pinfo.irq)) {
        b.irq_id  = pinfo.irq;
        b.ack_irq = ecm_ack_irq;
    }
    b.name                = "usb-ecm";
    b.rx_ring_size        = d->rx.bufs;
    b.needs_rx_poll_sleep = true;
    b.tx_frame            = ecm_tx_frame;
    b.tx_frame_direct     = ecm_tx_frame_direct;
    b.rx_has_pending      = ecm_rx_has_pending;
    b.rx_pop              = ecm_rx_pop;
    b.rx_repost           = ecm_rx_repost;
    b.tx_poll             = ecm_tx_poll;
    b.link_up             = ecm_link_up;
    b.stop                = ecm_stop;
    return probe.done();
}

} // namespace net
