// vrtl: legacy VirtIO PCI devices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hw/virtio.h"
#include "net.h"
#include "pci.h"
#include "vm.h"

namespace vrtl {

// One request of the guest: buffers the device reads, then those it writes
class Chain {
public:
    struct Span {
        uint8_t* data;
        uint32_t size;
    };

    // Bytes the device reads or writes
    size_t readable() const { return _readable; }
    size_t writable() const { return _writable; }
    // Copies from the readable or to the writable bytes at an offset; returns how many there were.
    size_t read(size_t at, void* to, size_t n) const;
    size_t write(size_t at, const void* from, size_t n);
    // Calls f(data, size) for each piece of n bytes at an offset, until f returns false.
    template <class F> bool each(bool writable, size_t at, size_t n, F&& f) const {
        for (size_t i = writable ? _first_writable : 0, end = writable ? _spans.size() : _first_writable; i < end && n; ++i) {
            const Span& s = _spans[i];
            if (at >= s.size) {
                at -= s.size;
                continue;
            }
            const size_t part = s.size - at < n ? s.size - at : n;
            if (!f(s.data + at, part)) return false;
            n -= part, at = 0;
        }
        return n == 0;
    }

private:
    friend class Virtqueue;
    usr::Vec<Span> _spans;
    size_t _first_writable = 0, _readable = 0, _writable = 0;
    uint16_t _head = 0;
};

class Virtqueue {
public:
    static constexpr uint16_t kSize = 256;

    void set_pfn(uint32_t pfn);
    uint32_t pfn() const { return _pfn; }
    bool ready() const { return _pfn != 0; }

    // The next request, or false: none, or the queue is broken
    bool pop(Vm& vm, Chain& chain);
    size_t waiting(Vm& vm) const { return ready() ? static_cast<uint16_t>(vm.get<uint16_t>(avail() + hw::kVringIdx) - _next) : 0; }
    void push(Vm& vm, const Chain& chain, uint32_t written);
    bool wants_irq(Vm& vm) const;

private:
    uint64_t avail() const { return static_cast<uint64_t>(_pfn) * hw::kVringPage + kSize * sizeof(hw::VirtqDesc); }
    uint64_t used() const { return (avail() + hw::kVringEntries + (kSize + 1u) * 2u + hw::kVringPage - 1u) & ~static_cast<uint64_t>(hw::kVringPage - 1u); }

    uint32_t _pfn = 0;
    uint16_t _next = 0, _used = 0;
};

class VirtioDevice : public PciDevice {
public:
    VirtioDevice(Vm& vm, const PciId& id, uint32_t features, uint32_t queues);

    void bar_io(uint32_t at, bool in, uint32_t size, uint32_t& v) final;
    bool irq() const final { return _isr != 0; }

protected:
    virtual void notify(uint32_t queue) = 0;
    virtual void reset() {}
    // The device's own registers
    virtual const uint8_t* config(size_t& size) const = 0;

    Virtqueue& queue(uint32_t i) { return _queues[i]; }
    const Virtqueue& queue(uint32_t i) const { return _queues[i]; }
    bool running() const { return _status & hw::kVirtioStatusDriverOk; }
    bool accepted(uint32_t feature) const { return _accepted & feature; }
    void complete(uint32_t queue, const Chain& chain, size_t written);
    // After one or more complete()
    void interrupt(uint32_t queue);

    Vm& _vm;

private:
    static constexpr uint32_t kBarSize = 128;
    uint32_t _offered, _accepted = 0;
    usr::Vec<Virtqueue> _queues;
    uint16_t _selected = 0;
    uint8_t _status = 0, _isr = 0;
};

// A disk image or block device
class VirtioBlk : public VirtioDevice {
public:
    VirtioBlk(Vm& vm, int fd, uint64_t bytes, bool read_only);
    ~VirtioBlk() override;

    // Opens an image, or prints why it cannot.
    static VirtioBlk* open(Vm& vm, const char* path, bool read_only);

private:
    void notify(uint32_t queue) override;
    const uint8_t* config(size_t& size) const override {
        size = sizeof(_config);
        return reinterpret_cast<const uint8_t*>(&_config);
    }
    uint8_t request(Chain& chain, size_t& written);

    int _fd;
    bool _read_only;
    hw::VirtioBlkConfig _config{};
    Chain _chain;
};

// A network card on the Nat
class VirtioNet : public VirtioDevice, private Link {
public:
    explicit VirtioNet(Vm& vm);

    void add_fds(usr::Vec<pollfd>& fds) override { _nat.add_fds(fds); }
    bool service(const pollfd*& fds, uint64_t now) override { return _nat.service(fds, now); }
    uint64_t deadline() const override { return _nat.deadline(); }

private:
    enum { kReceive, kSend, kQueues };

    void notify(uint32_t queue) override;
    void reset() override { _nat.reset(); }
    const uint8_t* config(size_t& size) const override {
        size = sizeof(_config);
        return reinterpret_cast<const uint8_t*>(&_config);
    }
    size_t room() const override { return running() ? queue(kReceive).waiting(_vm) : 0; }
    void send(const uint8_t* head, size_t head_bytes, const uint8_t* data, size_t bytes) override;
    bool trusts_checksums() const override { return accepted(hw::kVirtioNetFGuestCsum); }

    hw::VirtioNetConfig _config{{0x52, 0x54, 0x00, 0x12, 0x34, 0x57}, hw::kVirtioNetLinkUp};
    Chain _chain, _received;
    usr::Vec<uint8_t> _frame;
    Nat _nat{*this};
};

} // namespace vrtl
