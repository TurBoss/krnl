// vrtl: legacy VirtIO PCI devices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hw/virtio.h"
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
    size_t readable() const { return readable_; }
    size_t writable() const { return writable_; }
    // Copies from the readable or to the writable bytes at an offset; returns how many there were.
    size_t read(size_t at, void* to, size_t n) const;
    size_t write(size_t at, const void* from, size_t n);
    // Calls f(data, size) for each piece of n bytes at an offset, until f returns false.
    template <class F> bool each(bool writable, size_t at, size_t n, F&& f) const {
        for (size_t i = writable ? first_writable_ : 0, end = writable ? spans_.size() : first_writable_; i < end && n; ++i) {
            const Span& s = spans_[i];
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
    usr::Vec<Span> spans_;
    size_t first_writable_ = 0, readable_ = 0, writable_ = 0;
    uint16_t head_ = 0;
};

class Virtqueue {
public:
    static constexpr uint16_t kSize = 256;

    void set_pfn(uint32_t pfn);
    uint32_t pfn() const { return pfn_; }
    bool ready() const { return pfn_ != 0; }

    // The next request, or false: none, or the queue is broken
    bool pop(Vm& vm, Chain& chain);
    void unpop() { --next_; } // it stays with the guest
    void push(Vm& vm, const Chain& chain, uint32_t written);
    bool wants_irq(Vm& vm) const;

private:
    uint64_t avail() const { return static_cast<uint64_t>(pfn_) * hw::kVringPage + kSize * sizeof(hw::VirtqDesc); }
    uint64_t used() const { return (avail() + hw::kVringEntries + (kSize + 1u) * 2u + hw::kVringPage - 1u) & ~static_cast<uint64_t>(hw::kVringPage - 1u); }

    uint32_t pfn_ = 0;
    uint16_t next_ = 0, used_ = 0;
};

class VirtioDevice : public PciDevice {
public:
    VirtioDevice(Vm& vm, const PciId& id, uint32_t features, uint32_t queues);

    void bar_io(uint32_t at, bool in, uint32_t size, uint32_t& v) final;
    bool irq() const final { return isr_ != 0; }

protected:
    virtual void notify(uint32_t queue) = 0;
    virtual void reset() {}
    // The device's own registers
    virtual const uint8_t* config(size_t& size) const = 0;

    Virtqueue& queue(uint32_t i) { return queues_[i]; }
    bool running() const { return status_ & hw::kVirtioStatusDriverOk; }
    void complete(uint32_t queue, const Chain& chain, size_t written);
    // After one or more complete()
    void interrupt(uint32_t queue);

    Vm& vm_;

private:
    static constexpr uint32_t kBarSize = 128;
    uint32_t offered_, accepted_ = 0;
    usr::Vec<Virtqueue> queues_;
    uint16_t selected_ = 0;
    uint8_t status_ = 0, isr_ = 0;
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
        size = sizeof(config_);
        return reinterpret_cast<const uint8_t*>(&config_);
    }
    uint8_t request(Chain& chain, size_t& written);

    int fd_;
    bool read_only_;
    hw::VirtioBlkConfig config_{};
    Chain chain_;
};

} // namespace vrtl
