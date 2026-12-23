// vrtl: the VirtIO network card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virtio_net.h"
#include "bridge.h"
#include "nat.h"

#include "libc/string.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

VirtioNet::VirtioNet(Vm& vm, uint32_t lanes, uint64_t features, const uint8_t* mac)
    : VirtioDevice(vm, {kVirtioPciVendor, kVirtioPciNet, kVirtioIdNet, 0x02, 0x00},
                   features | kVirtioNetFMac | kVirtioNetFStatus | kVirtioNetFMergeable | (lanes > 1 ? kVirtioNetFMultiQueue | kVirtioNetFCtrlVq : 0u), lanes > 1 ? lanes * 2u + 1u : 2u),
      _lanes(new Lane[lanes]), _lane_count(lanes) {
    memcpy(_config.mac, mac, sizeof(_config.mac));
    _config.status = kVirtioNetLinkUp;
    _config.max_pairs = static_cast<uint16_t>(lanes);
    for (uint32_t i = 0; i < lanes; ++i) _lanes[i].card = this, _lanes[i].index = i;
}

VirtioNet::~VirtioNet() {
    for (uint32_t i = 0; i < _lane_count; ++i) delete _lanes[i].net;
    delete[] _lanes;
}

// Nobody looks at the checksums of the guest, and the Nat takes and makes segments of any size.
VirtioNet* VirtioNet::user(Vm& vm, uint32_t lanes, const uint8_t* mac, usr::Vec<PublishedPort>& ports) {
    if (lanes > kMaxLanes) lanes = kMaxLanes;
    VirtioNet* card = new VirtioNet(vm, lanes, kVirtioNetFCsum | kVirtioNetFGuestCsum | kVirtioNetFHostTso4 | kVirtioNetFGuestTso4, mac);
    for (uint32_t i = 0; i < lanes; ++i) card->_lanes[i].net = new Nat(card->_lanes[i], mac);
    for (PublishedPort& p : ports) {
        if (!p.open() || !(p.udp ? static_cast<Nat*>(card->_lanes[0].net)->publish(p.fd, p.guest) : card->_ports.push(p))) {
            delete card;
            return nullptr;
        }
    }
    return card;
}

VirtioNet* VirtioNet::bridged(Vm& vm, const uint8_t* mac, const char* interface) {
    VirtioNet* card = new VirtioNet(vm, 1, 0, mac);
    if ((card->_lanes[0].net = Bridge::open(card->_lanes[0], interface)) != nullptr) return card;
    delete card;
    return nullptr;
}

void VirtioNet::start() {
    for (uint32_t i = 0; i < _lane_count; ++i)
        if (_lanes[i].waker.open()) _lanes[i].thread.start<Lane, &Lane::work>(_lanes[i]);
}

void VirtioNet::activate() {
    for (uint32_t i = 0; i < _lane_count; ++i) _lanes[i].waker.wake();
}

void VirtioNet::notify(uint32_t q) {
    if (_lane_count > 1 && q == control_queue()) return _lanes[0].waker.wake();
    if (q & 1u) return _lanes[q / 2u % _lane_count].waker.wake();
    for (uint32_t i = 0; i < _lane_count; ++i)
        if (receiving_index(i) == q) _lanes[i].waker.wake();
}

// running() is false: once each queue was locked, no thread has a frame of the guest.
void VirtioNet::reset() {
    for (uint32_t i = 0; i < queues(); ++i) Guard(queue(i).mutex);
    for (uint32_t i = 0; i < _lane_count; ++i) {
        Guard guard(_lanes[i].mutex);
        ++_lanes[i].resets; // the descriptors of its poll() are gone
        _lanes[i].net->reset();
    }
    __atomic_store_n(&_pairs, 1u, __ATOMIC_SEQ_CST);
}

// The guest tells how many pairs it uses.
void VirtioNet::control() {
    Virtqueue& q = queue(control_queue());
    Guard guard(q.mutex);
    Chain chain;
    do {
        while (running() && q.pop(_vm, chain)) {
            struct [[gnu::packed]] {
                uint8_t type, command;
                uint16_t pairs;
            } request{};
            const bool ok = chain.get(0, request) && request.type == kVirtioNetCtrlMq && request.command == kVirtioNetCtrlMqPairs && request.pairs && request.pairs <= _lane_count;
            if (ok) __atomic_store_n(&_pairs, uint32_t{request.pairs}, __ATOMIC_SEQ_CST);
            q.push(_vm, chain, chain.put(0, ok ? kVirtioNetCtrlOk : kVirtioNetCtrlError));
            interrupt(control_queue());
        }
    } while (running() && q.ask(_vm, true));
}

// The first lane accepts, and a connection goes to the network that has its flow.
void VirtioNet::accept_connections(const pollfd* fds) {
    for (const PublishedPort& p : _ports) {
        if (!fds++->revents) continue;
        uint32_t peer = 0;
        uint16_t peer_port = 0;
        for (int fd; (fd = p.accept(peer, peer_port)) >= 0;) {
            if (!running()) {
                close(fd);
                continue;
            }
            peer = Nat::seen_from_guest(peer);
            Lane& lane = _lanes[Nat::hash(p.guest, peer, peer_port) % _lane_count];
            Guard guard(lane.mutex);
            static_cast<Nat*>(lane.net)->accept(fd, p.guest, peer, peer_port);
            lane.waker.wake();
        }
    }
}

// Returns whether more frames wait.
bool VirtioNet::transmit(Lane& lane, Chain& chain, usr::Vec<uint8_t>& frame) {
    const uint32_t i = lane.index * 2u + 1u;
    Virtqueue& q = queue(i);
    Guard guard(q.mutex);
    uint32_t woken = 0;
    static_assert(kMaxLanes <= sizeof(woken) * 8u);
    bool any = false;
    for (; running() && q.pop(_vm, chain); any = true) {
        if (chain.readable() > header() && frame.resize(chain.readable() - header())) {
            chain.read(header(), frame.data(), frame.size());
            Lane& to = _lanes[_lane_count > 1 ? Nat::hash(frame.data(), frame.size()) % _lane_count : 0];
            Guard net(to.mutex);
            to.net->input(frame.data(), frame.size());
            woken |= 1u << to.index;
        }
        q.push(_vm, chain, 0);
    }
    if (any) interrupt(i);
    for (uint32_t k = 0; k < _lane_count; ++k)
        if (k != lane.index && woken >> k & 1u) _lanes[k].waker.wake();
    return running() && q.ask(_vm, true);
}

void VirtioNet::Lane::work() {
    Chain chain;
    usr::Vec<uint8_t> frame;
    usr::Vec<pollfd> fds;
    for (;;) {
        waker.clear();
        fds.clear();
        fds.push({waker.fd(), POLLIN, 0});
        const size_t listeners = index == 0 ? card->_ports.size() : 0;
        for (size_t i = 0; i < listeners; ++i) fds.push({card->_ports[i].fd, POLLIN, 0});
        if (index == 0 && card->_lane_count > 1 && card->running()) card->control();
        const bool more = card->running() && card->transmit(*this, chain, frame);
        uint64_t due = kNever;
        uint32_t seen = 0;
        {
            Guard guard(mutex);
            if (card->running()) {
                net->flush();
                const uint32_t i = card->receiving_index(index);
                Guard queue(card->queue(i).mutex);
                card->interrupt(i);
                card->queue(i).ask(card->_vm, true);
            }
            net->add_fds(fds);
            seen = resets;
            due = net->deadline();
        }
        const uint64_t now = now_ns();
        const int ms = more || due <= now ? 0 : due == kNever ? -1 : static_cast<int>((due - now + 999'999u) / 1'000'000u);
        poll(fds.data(), static_cast<nfds_t>(fds.size()), ms);
        if (listeners) card->accept_connections(fds.data() + 1);
        Guard guard(mutex);
        const pollfd* ready = fds.data() + 1 + listeners;
        if (card->running() && seen == resets) net->service(ready, now_ns());
    }
}

bool VirtioNet::Lane::room() const {
    if (!card->running()) return false;
    Virtqueue& q = card->receiving(index);
    Guard guard(q.mutex);
    return q.waiting(card->_vm) != 0;
}

// Without mergeable buffers the frame has to fit into the first one.
bool VirtioNet::Lane::send(const Frame& f) {
    if (!card->running()) return false;
    Vm& vm = card->_vm;
    Virtqueue& q = card->receiving(index);
    Guard guard(q.mutex);
    const size_t head = card->header(), all = head + f.head_bytes + f.bytes;
    size_t at = head;
    auto fill = [&](Chain& chain, size_t from) { // with the rest of the frame
        const size_t start = at;
        while (from < chain.writable() && at < all) {
            const size_t done = at - head;
            const bool data = done >= f.head_bytes;
            const size_t left = data ? all - at : f.head_bytes - done, room = chain.writable() - from, n = left < room ? left : room;
            chain.write(from, data ? f.data + (done - f.head_bytes) : f.head + done, n);
            from += n, at += n;
        }
        return at - start;
    };
    if (!q.pop(vm, first)) return false;
    used.clear();
    used.push({first.head(), static_cast<uint32_t>(first.writable() > head ? head + fill(first, head) : 0)});
    while (at < all && card->accepted(kVirtioNetFMergeable) && used[0].len && q.pop(vm, more)) used.push({more.head(), static_cast<uint32_t>(fill(more, 0))});
    if (at < all) {
        q.unpop(static_cast<uint16_t>(used.size()));
        return false;
    }
    VirtioNetHdr h{};
    if (f.checksum_at) {
        constexpr uint16_t kTcpChecksum = 16;
        h.flags = kVirtioNetHdrNeedsCsum, h.csum_start = f.checksum_at, h.csum_offset = kTcpChecksum;
    } else if (completes_checksums()) {
        h.flags = kVirtioNetHdrDataValid;
    }
    if (f.segment) h.gso_type = kVirtioNetGsoTcp4, h.gso_size = f.segment, h.hdr_len = static_cast<uint16_t>(f.head_bytes);
    first.put(0, h);
    if (head > sizeof(h)) first.put(sizeof(h), static_cast<uint16_t>(used.size()));
    for (const VirtqUsedElem& u : used) q.put(vm, static_cast<uint16_t>(u.id), u.len);
    q.publish(vm);
    return true;
}

} // namespace vrtl
