// vrtl: Ethernet of the guest, translated to sockets of the host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "libc/poll.h"

#include <stddef.h>
#include <stdint.h>

namespace vrtl {

// The network card of the guest
class Link {
public:
    // Frames that send() can take now
    virtual size_t room() const = 0;
    // A frame of two parts for the guest
    virtual void send(const uint8_t* head, size_t head_bytes, const uint8_t* data, size_t bytes) = 0;
    // Whether the guest believes the checksums of TCP and UDP without a look
    virtual bool trusts_checksums() const = 0;

protected:
    ~Link() = default;
};

// Bytes in order: more at the end, consumed from the front
class ByteQueue {
public:
    size_t size() const { return bytes_.size() - head_; }
    const uint8_t* data() const { return bytes_.data() + head_; }
    bool append(const uint8_t* p, size_t n) { return bytes_.append(p, n); }
    void consume(size_t n);
    void clear() { bytes_.clear(), head_ = 0; }

private:
    usr::Vec<uint8_t> bytes_;
    size_t head_ = 0;
};

// The network 10.0.3.0/24 of one guest: a router with DHCP that carries TCP and UDP to the network of the host. The guest
// reaches the host's own services at the router's address.
class Nat {
public:
    static constexpr uint32_t kNet = 10u << 24 | 3u << 8, kRouter = kNet | 2u, kDns = kNet | 3u, kGuest = kNet | 15u;

    explicit Nat(Link& link) : link_(link) {}
    ~Nat();

    // A frame from the guest; flush() after the last one of a batch
    void input(const uint8_t* frame, size_t n);
    void flush();
    void reset(); // the guest starts over

    void add_fds(usr::Vec<pollfd>& fds);
    // The descriptors that add_fds() added, after a poll(); true if there was something to do
    bool service(const pollfd*& fds, uint64_t now);
    uint64_t deadline() const;

private:
    struct Udp;
    struct Tcp;
    struct Packet { // IPv4 of the guest
        uint32_t src, dst;
        uint8_t proto;
        const uint8_t* data;
        size_t size;
    };

    void arp(const uint8_t* p, size_t n);
    void ip(const uint8_t* p, size_t n);
    void deliver(const Packet& p);
    void icmp(const Packet& p);
    void dhcp(const uint8_t* p, size_t n);
    void udp(const Packet& p);
    void tcp(const Packet& p);

    bool open_tcp(const Packet& p);
    void tcp_input(Tcp& c, uint32_t seq, uint32_t ack, uint8_t flags, uint32_t window, const uint8_t* data, size_t n);
    void tcp_output(Tcp& c);
    void tcp_segment(Tcp& c, uint32_t seq, uint8_t flags, const uint8_t* data, size_t n);
    void tcp_drain(Tcp& c);
    void tcp_fail(Tcp& c);
    void tcp_timer(Tcp& c);
    void refuse(const Packet& p);
    void remove_dead();

    void send_ip(uint32_t src, uint8_t proto, const uint8_t* head, size_t head_bytes, const uint8_t* data, size_t n, uint32_t dst = kGuest);
    void send_udp(uint32_t src, uint16_t sport, uint16_t dport, const uint8_t* data, size_t n, uint32_t dst = kGuest);
    uint32_t host_address(uint32_t ip);

    Link& link_;
    uint8_t guest_mac_[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x57};
    uint16_t ip_id_ = 0;
    uint64_t now_ = 0;
    uint32_t host_dns_ = 0;
    usr::Vec<Udp*> udp_;
    usr::Vec<Tcp*> tcp_;
    usr::Vec<uint8_t> fragments_, buffer_;
    uint32_t fragment_id_ = 0;
};

} // namespace vrtl
