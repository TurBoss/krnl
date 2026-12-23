// vrtl: what is behind the network card of the guest
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "libc/poll.h"

#include <stddef.h>
#include <stdint.h>

namespace vrtl {

// An Ethernet frame for the guest, of two parts
struct Frame {
    const uint8_t* head;
    size_t head_bytes;
    const uint8_t* data;
    size_t bytes;
    uint16_t checksum_at = 0; // the TCP header: the guest completes its checksum, which has the sum of the pseudo header
    uint16_t segment = 0;     // the frame stands for TCP segments of that many bytes of data
};

// The network card of the guest
class Link {
public:
    // Whether send() can take a frame of the MTU now
    virtual bool room() const = 0;
    // False if the guest has not enough buffers for it
    virtual bool send(const Frame& f) = 0;
    virtual bool completes_checksums() const = 0;
    virtual bool takes_segments() const = 0;

protected:
    ~Link() = default;
};

// The network. Its user locks a mutex.
class Net {
public:
    virtual ~Net() = default;
    // A frame from the guest; flush() after the last one of a batch
    virtual void input(const uint8_t* frame, size_t n) = 0;
    virtual void flush() = 0;
    virtual void reset() = 0; // the guest starts over

    virtual void add_fds(usr::Vec<pollfd>& fds) = 0;
    // The descriptors that add_fds() added, after a poll()
    virtual void service(const pollfd*& fds, uint64_t now) = 0;
    virtual uint64_t deadline() const = 0;
};

} // namespace vrtl
