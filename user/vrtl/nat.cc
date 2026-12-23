// vrtl: Ethernet of the guest, translated to sockets of the host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "nat_packet.h"

#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/socket.h"
#include "libc/unistd.h"

namespace vrtl {

namespace {

// The name server that net-srv uses: "... dns=1.2.3.4"
uint32_t find_dns() {
    char text[512];
    const int fd = open("/dev/net/ip", O_RDONLY);
    const ssize_t n = fd >= 0 ? read(fd, text, sizeof(text) - 1u) : -1;
    if (fd >= 0) close(fd);
    text[n > 0 ? n : 0] = 0;
    const char* p = strstr(text, "dns=");
    uint32_t ip = 0;
    if (p) p += 4;
    for (int i = 0; p && i < 4; ++i) {
        char* end = nullptr;
        ip = ip << 8 | (static_cast<uint32_t>(strtoul(p, &end, 10)) & 0xFFu);
        if (end == p || (i < 3 && *end != '.')) return 0;
        p = end + 1;
    }
    return ip;
}

} // namespace

Nat::~Nat() { reset(); }

void Nat::reset() {
    for (Udp* u : udp_) close(u->fd), delete u;
    for (Tcp* c : tcp_) c->close_socket(), delete c;
    udp_.clear(), tcp_.clear(), fragments_.clear();
}

uint32_t Nat::host_address(uint32_t ip) {
    if (ip == kRouter) return kLoopback;
    if (ip != kDns) return ip;
    if (!host_dns_) host_dns_ = find_dns();
    return host_dns_;
}

// --- Frames ---

void Nat::input(const uint8_t* frame, size_t n) {
    if (n < kEthBytes) return;
    const uint16_t type = rd_be16(frame + 12);
    if (type == kEthArp) arp(frame + kEthBytes, n - kEthBytes);
    else if (type == kEthIp) ip(frame + kEthBytes, n - kEthBytes);
}

// The router answers for each address of the network but the guest's.
void Nat::arp(const uint8_t* p, size_t n) {
    constexpr size_t kArpBytes = 28;
    if (n < kArpBytes || rd_be16(p + 6) != 1) return;
    const uint32_t from = rd_be32(p + 14), to = rd_be32(p + 24);
    if ((to & ~0xFFu) != kNet || to == kGuest || to == from) return;
    memcpy(guest_mac_, p + 8, sizeof(guest_mac_));
    uint8_t out[kEthBytes + kArpBytes];
    memcpy(out, guest_mac_, 6), memcpy(out + 6, kRouterMac, 6);
    wr_be16(out + 12, kEthArp);
    uint8_t* a = out + kEthBytes;
    memcpy(a, p, 6);
    wr_be16(a + 6, 2);
    memcpy(a + 8, kRouterMac, 6), wr_be32(a + 14, to);
    memcpy(a + 18, guest_mac_, 6), wr_be32(a + 24, from);
    link_.send(out, sizeof(out), nullptr, 0);
}

void Nat::ip(const uint8_t* p, size_t n) {
    if (n < kIpBytes || p[0] >> 4 != 4) return;
    const size_t head = (p[0] & 15u) * 4u, total = rd_be16(p + 2);
    // A segment to be cut by the card may have more bytes than the length field can tell.
    const size_t end = total && total <= n ? total : n;
    if (head < kIpBytes || end < head) return;
    Packet q{rd_be32(p + 12), rd_be32(p + 16), p[9], p + head, end - head};
    const uint32_t offset = (rd_be16(p + 6) & 0x1FFFu) * 8u;
    const bool more = rd_be16(p + 6) & 0x2000u;
    if (offset || more) { // the link keeps their order
        const uint32_t id = static_cast<uint32_t>(rd_be16(p + 4)) << 8 | q.proto;
        if (!offset) fragments_.clear(), fragment_id_ = id;
        if (id != fragment_id_ || offset != fragments_.size() || offset + q.size > 0xFFFFu) return fragments_.clear();
        fragments_.append(q.data, q.size);
        if (more) return;
        q.data = fragments_.data(), q.size = fragments_.size();
    }
    deliver(q);
}

void Nat::deliver(const Packet& p) {
    if (p.proto == kTcpProto) tcp(p);
    else if (p.proto == kUdpProto) udp(p);
    else if (p.proto == kIcmp) icmp(p);
}

void Nat::send_ip(uint32_t src, uint8_t proto, const uint8_t* head, size_t head_bytes, const uint8_t* data, size_t n, uint32_t dst) {
    ++ip_id_;
    constexpr size_t kPart = (kMtu - kIpBytes) & ~7u;
    const size_t all = head_bytes + n;
    for (size_t at = 0; at < all;) {
        const bool whole = all <= kMtu - kIpBytes, last = whole || all - at <= kPart;
        const size_t part = last ? all - at : kPart, from_head = at ? 0 : head_bytes;
        uint8_t out[kEthBytes + kIpBytes + 60];
        memcpy(out, guest_mac_, 6), memcpy(out + 6, kRouterMac, 6);
        wr_be16(out + 12, kEthIp);
        uint8_t* h = out + kEthBytes;
        h[0] = 0x45, h[1] = 0;
        wr_be16(h + 2, static_cast<uint16_t>(kIpBytes + part));
        wr_be16(h + 4, ip_id_);
        wr_be16(h + 6, static_cast<uint16_t>(at / 8u | (last ? 0u : 0x2000u)));
        h[8] = 64, h[9] = proto;
        wr_be16(h + 10, 0);
        wr_be32(h + 12, src), wr_be32(h + 16, dst);
        wr_be16(h + 10, fold(sum(h, kIpBytes)));
        if (from_head) memcpy(h + kIpBytes, head, head_bytes);
        link_.send(out, kEthBytes + kIpBytes + from_head, data ? data + (at ? at - head_bytes : 0) : nullptr, part - from_head);
        at += part;
    }
}

void Nat::icmp(const Packet& p) {
    if (p.size < 8 || p.data[0] != 8 || (p.dst != kRouter && p.dst != kDns)) return; // only the router answers
    uint8_t head[8];
    memcpy(head, p.data, sizeof(head));
    head[0] = 0;
    wr_be16(head + 2, 0);
    wr_be16(head + 2, fold(sum(p.data + 8, p.size - 8, sum(head, sizeof(head)))));
    send_ip(p.dst, kIcmp, head, sizeof(head), p.data + 8, p.size - 8);
}

void Nat::remove_dead() {
    size_t kept = 0;
    for (size_t i = 0; i < tcp_.size(); ++i) {
        if (tcp_[i]->state != Tcp::kDead) {
            tcp_[kept++] = tcp_[i];
            continue;
        }
        tcp_[i]->close_socket();
        delete tcp_[i];
    }
    tcp_.resize(kept);
}

void Nat::flush() {
    for (Tcp* c : tcp_) {
        if (c->state == Tcp::kOpen && (c->to_host.size() || (c->guest_fin && !c->shut))) tcp_drain(*c);
        if (c->state != Tcp::kDead) tcp_output(*c);
        if (c->state == Tcp::kOpen && c->guest_fin && c->shut && c->fin_acked) {
            c->close_socket();
            c->state = Tcp::kLinger;
            c->timer = now_ + kLinger;
        }
    }
    remove_dead();
}

void Nat::add_fds(usr::Vec<pollfd>& fds) {
    for (const Udp* u : udp_) fds.push({u->fd, POLLIN, 0});
    for (const Tcp* c : tcp_)
        if (c->events()) fds.push({c->fd, c->events(), 0});
}

uint64_t Nat::deadline() const {
    uint64_t t = kNoTime;
    for (const Tcp* c : tcp_)
        if (c->timer < t) t = c->timer;
    return t;
}

bool Nat::service(const pollfd*& fds, uint64_t now) {
    now_ = now;
    bool any = false;
    buffer_.resize(0x10000);
    size_t kept = 0;
    for (size_t i = 0; i < udp_.size(); ++i) {
        Udp* u = udp_[i];
        for (bool more = fds++->revents != 0; more && link_.room();) {
            sockaddr_in from{};
            socklen_t size = sizeof(from);
            const ssize_t n = recvfrom(u->fd, buffer_.data(), buffer_.size(), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&from), &size);
            more = n >= 0;
            if (!more) break;
            send_udp(u->alias ? u->alias : be32_to_cpu(from.sin_addr.s_addr), be16_to_cpu(from.sin_port), u->port, buffer_.data(), static_cast<size_t>(n));
            u->used = now;
            any = true;
        }
        if (now - u->used > kUdpIdle) close(u->fd), delete u;
        else udp_[kept++] = u;
    }
    udp_.resize(kept);
    for (Tcp* c : tcp_) {
        const short events = c->events(), ready = events ? fds++->revents : static_cast<short>(0);
        any |= ready != 0;
        if (c->state == Tcp::kConnecting && ready) {
            int error = 0;
            socklen_t size = sizeof(error);
            if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error) tcp_fail(*c);
            else c->state = Tcp::kSynSent;
            continue;
        }
        if (events & ready & POLLIN || (events & POLLIN && ready & POLLHUP)) {
            while (c->to_guest.size() < kTcpBuffer) {
                const ssize_t n = recv(c->fd, buffer_.data(), buffer_.size(), MSG_DONTWAIT);
                if (n > 0) c->to_guest.append(buffer_.data(), static_cast<size_t>(n));
                else if (n == 0) c->host_eof = true;
                if (n <= 0) break;
            }
        }
        if (now >= c->timer) tcp_timer(*c), any = true;
    }
    flush();
    return any;
}

} // namespace vrtl
