// vrtl: MIDI output of the guest, by the sound server of the host, and the MPU-401 in front of it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "clock.h"
#include "common/byte_queue.h"
#include "hw/mpu401.h"

namespace vrtl {

inline constexpr char kMidiPath[] = "/dev/snd/midi";

class MidiOut {
public:
    ~MidiOut();
    void put(uint8_t byte, uint64_t now);
    void run(uint64_t now) {
        if (now >= _due) flush();
    }
    uint64_t due() const { return _due; } // bytes are collected until then

private:
    void flush();

    static constexpr uint64_t kCollectNs = 2'000'000;
    int _fd = -1;
    bool _failed = false;
    usr::ByteQueue _bytes;
    uint64_t _due = kNever;
};

// It knows the UART mode only, as on a Sound Blaster 16. Nothing comes in but its acknowledgments.
class Mpu401 {
public:
    explicit Mpu401(MidiOut& out) : _out(out) {}
    static bool has(uint16_t port) { return port >= hw::kMpuBase && port < hw::kMpuBase + hw::kMpuPorts; }
    void io(uint16_t port, bool in, uint8_t& v, uint64_t now);

private:
    MidiOut& _out;
    bool _uart = false, _answers = false;
};

} // namespace vrtl
