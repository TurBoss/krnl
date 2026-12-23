// Ethernet ports: stations of this computer with an address of their own on an interface, bridged to its network and to the host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/net_port.h"
#include "byte_ring.h"

namespace net {

struct Port {
    static constexpr size_t kBuffer = 512 * 1024; // some large TCP windows

    Iface* ifc = nullptr;
    Port* next = nullptr;
    uint8_t mac[6]{};
    uint32_t dropped = 0;
    ByteRing<kBuffer> ring;
};

namespace {

bool same(const uint8_t* a, const uint8_t* b) { return __builtin_memcmp(a, b, 6) == 0; }

void deliver(Port* p, const uint8_t* frame, size_t len) {
    const abi::NetPortFrame h{static_cast<uint32_t>(len)};
    if (p->ring.room() < sizeof(h) + len) {
        ++p->dropped;
        return;
    }
    p->ring.append(&h, sizeof(h));
    p->ring.append(frame, len);
}

void send(Port* p, uint8_t* frame, size_t len) {
    Iface* ifc = p->ifc;
    if (!(frame[6] & 1u) && !same(frame + 6, ifc->mac)) copy_bytes(p->mac, frame + 6, sizeof(p->mac));
    if (port_deliver(ifc, frame, len, p)) return;
    const bool group = frame[0] & 1u;
    if (group || same(frame, ifc->mac)) iface_input(ifc, frame, len);
    if (group || !same(frame, ifc->mac)) iface_output(ifc, frame, len);
}

}

int32_t port_open(Iface* ifc, Port** out) {
    if (ifc->kind != IfKind::kWired) return abi::kErrNotImpl; // an access point takes only the address that associated
    Port* p = make<Port>();
    if (!p) return abi::kErrNoMem;
    const int32_t rc = iface_promisc(ifc, true);
    if (rc != abi::kErrOk) {
        destroy(p);
        return rc;
    }
    p->ifc = ifc;
    p->next = ifc->ports;
    ifc->ports = p;
    *out = p;
    return abi::kErrOk;
}

void port_close(Port* p) {
    if (p->ifc) {
        Port** link = &p->ifc->ports;
        while (*link != p) link = &(*link)->next;
        *link = p->next;
        (void)iface_promisc(p->ifc, false);
    }
    destroy(p);
}

void port_detach(Iface* ifc) {
    while (Port* p = ifc->ports) {
        ifc->ports = p->next;
        p->next = nullptr;
        p->ifc = nullptr;
        (void)iface_promisc(ifc, false);
    }
}

bool port_deliver(Iface* ifc, const uint8_t* frame, size_t len, const Port* from) {
    const bool group = frame[0] & 1u;
    for (Port* p = ifc->ports; p; p = p->next) {
        if (p == from || (!group && !same(frame, p->mac))) continue;
        deliver(p, frame, len);
        if (!group) return true;
    }
    return false;
}

uint32_t port_events(const Port* p) { return (p->ring.used() ? abi::kPollIn : 0u) | (p->ifc ? abi::kPollOut : abi::kPollHup); }

int32_t port_read(Port* p, uint8_t* dst, size_t n) {
    size_t done = 0;
    while (p->ring.used()) {
        abi::NetPortFrame h;
        p->ring.peek(0, &h, sizeof(h));
        const size_t all = sizeof(h) + h.bytes;
        if (n - done < all) return done ? static_cast<int32_t>(done) : static_cast<int32_t>(abi::kErrInval);
        p->ring.peek(0, dst + done, all);
        p->ring.consume(all);
        done += all;
    }
    return static_cast<int32_t>(done);
}

int32_t port_write(Port* p, const uint8_t* src, size_t n) {
    if (!p->ifc) return abi::kErrReset;
    static Vec<uint8_t> frame; // the writer may change its memory meanwhile
    for (size_t at = 0; at < n;) {
        abi::NetPortFrame h;
        if (n - at < sizeof(h)) return abi::kErrInval;
        copy_bytes(&h, src + at, sizeof(h));
        at += sizeof(h);
        if (h.bytes < kEthHdr || h.bytes > kEthHdr + p->ifc->mtu || h.bytes > n - at) return abi::kErrInval;
        if (!frame.resize(h.bytes < kMinFrame ? kMinFrame : h.bytes)) return abi::kErrNoMem;
        copy_bytes(frame.data(), src + at, h.bytes);
        for (size_t i = h.bytes; i < frame.size(); ++i) frame[i] = 0;
        if (p->ifc->online()) send(p, frame.data(), frame.size());
        at += h.bytes;
    }
    return static_cast<int32_t>(n);
}

} // namespace net
