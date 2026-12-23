// vrtl: Ethernet of the guest, translated to sockets of the host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "net.h"

#include "abi/endian.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/socket.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace abi;

namespace {

constexpr uint64_t kMs = 1'000'000, kSecond = 1000 * kMs, kNoTime = ~0ull;
constexpr size_t kEthBytes = 14, kIpBytes = 20, kUdpBytes = 8, kTcpBytes = 20, kMtu = 1500;
constexpr uint16_t kEthIp = 0x0800, kEthArp = 0x0806;
constexpr uint8_t kIcmp = 1, kTcpProto = 6, kUdpProto = 17;
constexpr uint8_t kFin = 1, kSyn = 2, kRst = 4, kPush = 8, kAck = 16;
constexpr uint8_t kRouterMac[6] = {0x52, 0x55, 0x0A, 0x00, 0x03, 0x02};
constexpr uint32_t kLoopback = 127u << 24 | 1u, kBroadcast = 0xFFFFFFFF;

constexpr size_t kTcpBuffer = 256 * 1024; // of each direction
constexpr uint8_t kWindowShift = 3;
constexpr uint64_t kRto = 200 * kMs, kLinger = 2 * kSecond, kUdpIdle = 120 * kSecond;
constexpr uint32_t kMaxTries = 8;

bool before(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }

// RFC 1071; a part of odd length has to be the last one.
uint32_t sum(const uint8_t* p, size_t n, uint32_t s = 0) {
    uint64_t t = s;
    for (; n > 1; p += 2, n -= 2) t += rd_be16(p);
    if (n) t += static_cast<uint32_t>(*p) << 8;
    while (t >> 16) t = (t & 0xFFFFu) + (t >> 16);
    return static_cast<uint32_t>(t);
}
uint16_t fold(uint32_t s) { return static_cast<uint16_t>(~s); }
uint32_t pseudo(uint32_t src, uint32_t dst, uint8_t proto, size_t n) {
    uint8_t h[12];
    wr_be32(h, src), wr_be32(h + 4, dst);
    h[8] = 0, h[9] = proto;
    wr_be16(h + 10, static_cast<uint16_t>(n));
    return sum(h, sizeof(h));
}

sockaddr_in address(uint32_t ip, uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = cpu_to_be32(ip);
    a.sin_port = cpu_to_be16(port);
    return a;
}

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

void ByteQueue::consume(size_t n) {
    head_ += n;
    if (head_ == bytes_.size()) return clear();
    if (head_ < bytes_.size() / 2) return;
    const size_t left = size();
    memmove(bytes_.data(), data(), left);
    bytes_.resize(left);
    head_ = 0;
}

// A port of the guest. Services of the router's own addresses get sockets of their own, whose answers come from there.
struct Nat::Udp {
    uint16_t port;
    uint32_t alias; // or 0
    int fd;
    uint64_t used;
};

struct Nat::Tcp {
    enum State : uint8_t { kConnecting, kSynSent, kOpen, kLinger, kDead };

    uint32_t remote;
    uint16_t port, remote_port;
    int fd;
    State state = kConnecting;
    bool guest_fin = false, shut = false, host_eof = false, fin_sent = false, fin_acked = false, ack_due = false, scaled = false, retry = false;
    uint8_t guest_shift = 0;
    uint16_t mss = 536;
    uint32_t una = 0, nxt = 0, top = 0, window = 0; // to the guest: acknowledged, next, highest sent, its window
    uint32_t rcv = 0, told = 0;                     // from the guest: next byte, end of the window it knows
    uint32_t tries = 0, repeats = 0;
    uint64_t timer = kNoTime;
    ByteQueue to_guest{}, to_host{}; // to_guest begins at una

    size_t space() const { return to_host.size() < kTcpBuffer ? kTcpBuffer - to_host.size() : 0; }
    short events() const {
        if (state == kConnecting) return POLLOUT;
        if (state != kOpen) return 0;
        return static_cast<short>((!host_eof && to_guest.size() < kTcpBuffer ? POLLIN : 0) | (to_host.size() ? POLLOUT : 0));
    }
    void close_socket() {
        if (fd >= 0) close(fd);
        fd = -1;
    }
};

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

// --- UDP ---

void Nat::send_udp(uint32_t src, uint16_t sport, uint16_t dport, const uint8_t* data, size_t n, uint32_t dst) {
    uint8_t h[kUdpBytes];
    const size_t all = n + sizeof(h);
    wr_be16(h, sport), wr_be16(h + 2, dport);
    wr_be16(h + 4, static_cast<uint16_t>(all));
    wr_be16(h + 6, 0);
    const uint16_t c = fold(sum(data, n, sum(h, sizeof(h), pseudo(src, dst, kUdpProto, all))));
    wr_be16(h + 6, c ? c : 0xFFFFu);
    send_ip(src, kUdpProto, h, sizeof(h), data, n, dst);
}

void Nat::udp(const Packet& p) {
    if (p.size < kUdpBytes) return;
    const uint16_t sport = rd_be16(p.data), dport = rd_be16(p.data + 2);
    const size_t length = rd_be16(p.data + 4);
    if (length < kUdpBytes || length > p.size) return;
    const uint8_t* data = p.data + kUdpBytes;
    const size_t n = length - kUdpBytes;
    if (dport == 67 && sport == 68) return dhcp(data, n);
    const bool own = (p.dst & ~0xFFu) == kNet;
    const uint32_t to = host_address(p.dst);
    if ((own && p.dst != kRouter && p.dst != kDns) || !to || to == kBroadcast || to >> 28 == 14) return; // no broadcasts and multicasts
    const uint32_t alias = own ? p.dst : 0;
    Udp* u = nullptr;
    for (Udp* each : udp_)
        if (each->port == sport && each->alias == alias) u = each;
    if (!u) {
        const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) return;
        u = new Udp{sport, alias, fd, now_};
        if (!u || !udp_.push(u)) {
            close(fd);
            delete u;
            return;
        }
    }
    u->used = now_;
    const sockaddr_in a = address(to, dport);
    sendto(u->fd, data, n, MSG_DONTWAIT, reinterpret_cast<const sockaddr*>(&a), sizeof(a));
}

void Nat::dhcp(const uint8_t* p, size_t n) {
    constexpr size_t kOptions = 240;
    constexpr uint32_t kCookie = 0x63825363;
    constexpr uint8_t kDiscover = 1, kOffer = 2, kRequest = 3, kDhcpAck = 5;
    if (n < kOptions || p[0] != 1 || rd_be32(p + 236) != kCookie) return;
    uint8_t type = 0;
    for (size_t at = kOptions; at + 2 < n && p[at] != 255; at += p[at] ? 2u + p[at + 1] : 1u)
        if (p[at] == 53) type = p[at + 2];
    if (type != kDiscover && type != kRequest) return;
    memcpy(guest_mac_, p + 28, sizeof(guest_mac_));
    uint8_t out[300]{};
    out[0] = 2;
    memcpy(out + 1, p + 1, 7);                 // hardware type, transaction
    wr_be32(out + 16, kGuest), wr_be32(out + 20, kRouter);
    memcpy(out + 28, p + 28, 16);
    wr_be32(out + 236, kCookie);
    uint8_t* o = out + kOptions;
    *o++ = 53, *o++ = 1, *o++ = type == kDiscover ? kOffer : kDhcpAck;
    auto option = [&o](uint8_t code, uint32_t v) {
        *o++ = code, *o++ = 4;
        wr_be32(o, v);
        o += 4;
    };
    option(54, kRouter);     // server
    option(51, 86400);       // lease
    option(1, 0xFFFFFF00u);  // mask
    option(3, kRouter);
    option(6, kDns);
    *o = 255;
    send_udp(kRouter, 67, 68, out, sizeof(out), kBroadcast); // it has no address yet
}

// --- TCP: vrtl is the guest's peer, and the host's stack that of the remote one. ---

void Nat::tcp_segment(Tcp& c, uint32_t seq, uint8_t flags, const uint8_t* data, size_t n) {
    uint8_t h[kTcpBytes + 8];
    const size_t head = flags & kSyn ? sizeof(h) : kTcpBytes;
    const uint8_t shift = c.scaled && !(flags & kSyn) ? kWindowShift : 0;
    size_t window = c.space() >> shift;
    if (window > 0xFFFFu) window = 0xFFFFu;
    c.told = c.rcv + static_cast<uint32_t>(window << shift);
    c.ack_due = false;
    wr_be16(h, c.remote_port), wr_be16(h + 2, c.port);
    wr_be32(h + 4, seq), wr_be32(h + 8, c.rcv);
    h[12] = static_cast<uint8_t>(head / 4u << 4), h[13] = flags;
    wr_be16(h + 14, static_cast<uint16_t>(window));
    wr_be16(h + 16, 0), wr_be16(h + 18, 0);
    if (flags & kSyn) {
        h[20] = 2, h[21] = 4;
        wr_be16(h + 22, kMtu - kIpBytes - kTcpBytes);
        h[24] = 1, h[25] = c.scaled ? 3 : 1, h[26] = c.scaled ? 3 : 1, h[27] = c.scaled ? kWindowShift : 1; // or padding
    }
    if (!link_.trusts_checksums()) wr_be16(h + 16, fold(sum(data, n, sum(h, head, pseudo(c.remote, kGuest, kTcpProto, head + n)))));
    send_ip(c.remote, kTcpProto, h, head, data, n);
}

// A reset for a segment that belongs to nothing
void Nat::refuse(const Packet& p) {
    const uint8_t flags = p.data[13];
    if (flags & kRst) return;
    Tcp c{.remote = p.dst, .port = rd_be16(p.data), .remote_port = rd_be16(p.data + 2), .fd = -1};
    const size_t head = (p.data[12] >> 4) * 4u;
    c.rcv = rd_be32(p.data + 4) + static_cast<uint32_t>(p.size > head ? p.size - head : 0) + !!(flags & kSyn) + !!(flags & kFin);
    tcp_segment(c, flags & kAck ? rd_be32(p.data + 8) : 0, flags & kAck ? kRst : kRst | kAck, nullptr, 0);
}

bool Nat::open_tcp(const Packet& p) {
    const uint32_t to = host_address(p.dst);
    if (!to || ((p.dst & ~0xFFu) == kNet && p.dst != kRouter && p.dst != kDns)) return false;
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    const uint16_t dport = rd_be16(p.data + 2);
    const sockaddr_in a = address(to, dport);
    if (connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0 && errno != EINPROGRESS) {
        close(fd);
        return false;
    }
    Tcp* c = new Tcp{.remote = p.dst, .port = rd_be16(p.data), .remote_port = dport, .fd = fd};
    if (!c || !tcp_.push(c)) {
        close(fd);
        delete c;
        return false;
    }
    c->una = c->nxt = c->top = static_cast<uint32_t>(now_ >> 8) * 2654435761u;
    c->rcv = rd_be32(p.data + 4) + 1u;
    c->window = rd_be16(p.data + 14);
    const size_t head = (p.data[12] >> 4) * 4u;
    for (size_t at = kTcpBytes; at < head && p.data[at] != 0;) {
        if (p.data[at] == 1) {
            ++at;
            continue;
        }
        if (at + 1 >= head || p.data[at + 1] < 2 || at + p.data[at + 1] > head) break;
        if (p.data[at] == 2 && p.data[at + 1] == 4) c->mss = rd_be16(p.data + at + 2);
        if (p.data[at] == 3 && p.data[at + 1] == 3) c->scaled = true, c->guest_shift = p.data[at + 2] < 14 ? p.data[at + 2] : 14;
        at += p.data[at + 1];
    }
    if (c->mss < 64) c->mss = 64;
    if (c->mss > kMtu - kIpBytes - kTcpBytes) c->mss = kMtu - kIpBytes - kTcpBytes;
    return true;
}

void Nat::tcp(const Packet& p) {
    if (p.size < kTcpBytes) return;
    const size_t head = (p.data[12] >> 4) * 4u;
    if (head < kTcpBytes || head > p.size) return;
    const uint16_t sport = rd_be16(p.data), dport = rd_be16(p.data + 2);
    const uint8_t flags = p.data[13];
    Tcp* c = nullptr;
    for (Tcp* each : tcp_)
        if (each->port == sport && each->remote_port == dport && each->remote == p.dst && each->state != Tcp::kDead) c = each;
    if (c && c->state == Tcp::kLinger && (flags & (kSyn | kAck)) == kSyn) c->state = Tcp::kDead, c = nullptr; // the port is used again
    if (!c) {
        if ((flags & (kSyn | kAck | kRst)) != kSyn || !open_tcp(p)) refuse(p);
        return;
    }
    if (flags & kRst) {
        c->close_socket();
        c->state = Tcp::kDead;
        return;
    }
    if (c->state == Tcp::kConnecting) return; // the SYN again
    tcp_input(*c, rd_be32(p.data + 4), rd_be32(p.data + 8), flags, rd_be16(p.data + 14), p.data + head, p.size - head);
}

void Nat::tcp_input(Tcp& c, uint32_t seq, uint32_t ack, uint8_t flags, uint32_t window, const uint8_t* data, size_t n) {
    if (flags & kSyn) { // our answer was lost
        c.nxt = c.una;
        return;
    }
    if (!(flags & kAck)) return;
    window <<= c.guest_shift;
    if (before(c.una, ack) && !before(c.top, ack)) {
        uint32_t bytes = ack - c.una;
        if (c.state == Tcp::kSynSent) c.state = Tcp::kOpen, --bytes;
        if (bytes > c.to_guest.size()) c.fin_acked = true, bytes = static_cast<uint32_t>(c.to_guest.size());
        c.to_guest.consume(bytes);
        c.una = ack;
        if (before(c.nxt, ack)) c.nxt = ack;
        c.tries = c.repeats = 0;
        c.timer = c.una == c.top ? kNoTime : now_ + kRto;
    } else if (ack == c.una && c.top != c.una && !n && !(flags & kFin) && window == c.window && ++c.repeats == 3) {
        c.nxt = c.una; // a segment was lost
    }
    if (window && !c.window) c.timer = c.una == c.top ? kNoTime : now_ + kRto, c.nxt = c.una;
    c.window = window;

    if (n || (flags & kFin)) {
        const uint32_t end = seq + static_cast<uint32_t>(n);
        c.ack_due = true;
        if (before(c.rcv, seq) || before(end, c.rcv) || c.guest_fin) return; // a gap, or all of it is known
        const size_t known = c.rcv - seq, fresh = n - known, take = fresh < c.space() ? fresh : c.space();
        if (take && c.to_host.append(data + known, take)) c.rcv += static_cast<uint32_t>(take);
        if ((flags & kFin) && c.rcv == end) c.guest_fin = true, ++c.rcv;
    }
}

void Nat::tcp_output(Tcp& c) {
    if (c.state == Tcp::kSynSent) {
        if (c.nxt != c.una || !link_.room()) return;
        tcp_segment(c, c.una, kSyn | kAck, nullptr, 0);
        c.nxt = c.top = c.una + 1u;
        c.timer = now_ + (kRto << c.tries);
        return;
    }
    if (c.state != Tcp::kOpen) {
        if (c.state == Tcp::kLinger && c.ack_due) tcp_segment(c, c.nxt, kAck, nullptr, 0);
        return;
    }
    while (link_.room()) {
        const uint32_t sent = c.nxt - c.una;
        const size_t left = sent < c.to_guest.size() ? c.to_guest.size() - sent : 0;
        size_t n = left < c.mss ? left : c.mss;
        const size_t open = c.window > sent ? c.window - sent : c.retry ? 1u : 0u; // one byte asks for the window again
        c.retry = false;
        if (n > open) n = open;
        const bool fin = c.host_eof && n == left && sent <= c.to_guest.size() && !c.fin_acked;
        if (!n && !fin) break;
        tcp_segment(c, c.nxt, static_cast<uint8_t>(kAck | (n && n == left ? kPush : 0) | (fin ? kFin : 0)), c.to_guest.data() + sent, n);
        c.nxt += static_cast<uint32_t>(n) + fin;
        if (fin) c.fin_sent = true;
        if (before(c.top, c.nxt)) c.top = c.nxt;
        if (c.timer == kNoTime) c.timer = now_ + kRto;
    }
    if (c.timer == kNoTime && c.to_guest.size() && c.window == 0) c.timer = now_ + kRto;
    // The guest hears of a window that has opened by a good part.
    const uint32_t known = c.told - c.rcv;
    if (c.ack_due || (!c.guest_fin && known < kTcpBuffer / 4 && c.space() >= known + kTcpBuffer / 4)) tcp_segment(c, c.nxt, kAck, nullptr, 0);
}

void Nat::tcp_drain(Tcp& c) {
    while (c.to_host.size()) {
        const ssize_t w = send(c.fd, c.to_host.data(), c.to_host.size(), MSG_DONTWAIT);
        if (w > 0) c.to_host.consume(static_cast<size_t>(w));
        else if (w < 0 && errno == EAGAIN) return;
        else return tcp_fail(c);
    }
    if (c.guest_fin && !c.shut) c.shut = true, shutdown(c.fd, SHUT_WR);
}

// The remote end is gone.
void Nat::tcp_fail(Tcp& c) {
    tcp_segment(c, c.nxt, kRst | kAck, nullptr, 0);
    c.close_socket();
    c.state = Tcp::kDead;
}

void Nat::tcp_timer(Tcp& c) {
    c.timer = kNoTime;
    if (c.state == Tcp::kLinger) {
        c.state = Tcp::kDead;
        return;
    }
    if (c.window && ++c.tries > kMaxTries) return tcp_fail(c); // a closed window may stay so
    c.nxt = c.una;
    c.retry = true;
    c.timer = now_ + (kRto << (c.tries < 5 ? c.tries : 5));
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
