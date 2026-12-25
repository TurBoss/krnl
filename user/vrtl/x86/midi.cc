// vrtl: MIDI of the guest, by the sound server of the host, and the MPU-401 in front of it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "midi.h"

#include "libc/fcntl.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

MidiPort::~MidiPort() {
    if (_fd >= 0) close(_fd);
}

void MidiPort::put(uint8_t byte, uint64_t now) {
    if (_failed) return;
    if (!_bytes.size()) _due = now + kCollectNs;
    constexpr size_t kMost = 512;
    if (_bytes.size() < kMost) (void)_bytes.append(&byte, 1);
    if (_bytes.size() >= kMost) flush();
}

bool MidiPort::open() {
    if (_fd < 0 && !_failed) _failed = (_fd = ::open(kMidiPath, O_RDWR | O_CLOEXEC)) < 0;
    return !_failed;
}

void MidiPort::flush() {
    const ssize_t n = static_cast<ssize_t>(_bytes.size());
    if (open()) _failed = write(_fd, _bytes.data(), static_cast<size_t>(n)) != n;
    _bytes.clear();
    _due = kNever;
}

void MidiPort::poll(uint64_t now) {
    if (!_listens || now < _next_poll) return;
    _next_poll = now + kPollNs;
    uint8_t bytes[64];
    const ssize_t n = open() ? read(_fd, bytes, sizeof(bytes)) : 0;
    if (n > 0) (void)_in.append(bytes, static_cast<size_t>(n));
}

bool MidiPort::take(uint8_t& byte, uint64_t now) {
    if (!pending(now)) return false;
    byte = *_in.data();
    _in.consume(1);
    return true;
}

void Mpu401::io(uint16_t port, bool in, uint8_t& v, uint64_t now) {
    const bool data = port - kMpuBase == kMpuData;
    if (in && data) {
        if (_answers) v = kMpuAck, _answers = false;
        else if (!_uart || !_port.take(v, now)) v = 0;
    } else if (in) {
        v = _answers || (_uart && _port.pending(now)) ? 0u : kMpuNoInput;
    } else if (data) {
        if (_uart) _port.put(v, now);
    } else if (v == kMpuReset || (v == kMpuUart && !_uart)) {
        _uart = v == kMpuUart, _answers = true;
        if (_uart) _port.listen();
    }
}

} // namespace vrtl
