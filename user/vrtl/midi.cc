// vrtl: MIDI output of the guest, by the sound server of the host, and the MPU-401 in front of it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "midi.h"

#include "libc/fcntl.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

MidiOut::~MidiOut() {
    if (_fd >= 0) close(_fd);
}

void MidiOut::put(uint8_t byte, uint64_t now) {
    if (_failed) return;
    if (!_bytes.size()) _due = now + kCollectNs;
    (void)_bytes.append(&byte, 1);
}

void MidiOut::flush() {
    if (_fd < 0) _fd = open(kMidiPath, O_WRONLY | O_CLOEXEC);
    const ssize_t n = static_cast<ssize_t>(_bytes.size());
    _failed = _fd < 0 || write(_fd, _bytes.data(), static_cast<size_t>(n)) != n;
    _bytes.clear();
    _due = kNever;
}

void Mpu401::io(uint16_t port, bool in, uint8_t& v, uint64_t now) {
    const bool data = port - kMpuBase == kMpuData;
    if (in && data) {
        v = kMpuAck, _answers = false;
    } else if (in) {
        v = _answers ? 0u : kMpuNoInput;
    } else if (data) {
        if (_uart) _out.put(v, now);
    } else if (v == kMpuReset || (v == kMpuUart && !_uart)) {
        _uart = v == kMpuUart, _answers = true;
    }
}

} // namespace vrtl
