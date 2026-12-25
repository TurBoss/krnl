// vrtl: MIDI of the guest, by the sound server of the host, and the MPU-401 in front of it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "clock.h"
#include "common/byte_queue.h"
#include "hw/mpu401.h"

namespace vrtl {

inline constexpr char kMidiPath[] = "/dev/snd/midi";

class MidiPort {
public:
    ~MidiPort();
    void put(uint8_t byte, uint64_t now);
    // What comes in, once the guest listens: only a real port of the host has something
    void listen() { _listens = true; }
    bool pending(uint64_t now) { return poll(now), _in.size() != 0; }
    bool take(uint8_t& byte, uint64_t now);
    void run(uint64_t now) {
        if (now >= _due) flush();
    }
    // Bytes are collected until then, and the host is asked for more
    uint64_t due() const { return _due < _next_poll || !_listens ? _due : _next_poll; }

private:
    bool open();
    void flush();
    void poll(uint64_t now);

    static constexpr uint64_t kCollectNs = 2'000'000, kPollNs = 1'000'000;
    int _fd = -1;
    bool _failed = false, _listens = false;
    usr::ByteQueue _bytes, _in;
    uint64_t _due = kNever, _next_poll = 0;
};

// It knows the UART mode only, as on a Sound Blaster 16.
class Mpu401 {
public:
    explicit Mpu401(MidiPort& port) : _port(port) {}
    static bool has(uint16_t port) { return port >= hw::kMpuBase && port < hw::kMpuBase + hw::kMpuPorts; }
    void io(uint16_t port, bool in, uint8_t& v, uint64_t now);
    bool irq(uint64_t now) { return _uart && _port.pending(now); } // it has a byte for the guest

private:
    MidiPort& _port;
    bool _uart = false, _answers = false;
};

} // namespace vrtl
