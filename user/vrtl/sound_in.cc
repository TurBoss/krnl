// vrtl: what the host records, for a device that takes its samples by the clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "sound_in.h"

#include "libc/fcntl.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace vrtl {

// The card says in which format it records.
bool SoundIn::open() {
    snd::PcmFormat format{};
    constexpr char kState[] = "/dev/snd/controlC0", kDevice[] = "/dev/snd/pcmC0D0c", kFormat[] = "capture=";
    char text[1024] = {};
    const int state = ::open(kState, O_RDONLY | O_CLOEXEC);
    if (state >= 0) (void)!read(state, text, sizeof(text) - 1u), close(state);
    const char* at = strstr(text, kFormat);
    char* end = nullptr;
    if (at) format.rate = static_cast<uint32_t>(strtoul(at + sizeof(kFormat) - 1u, &end, 10));
    if (at && *end == '/') format.channels = static_cast<uint32_t>(strtoul(end + 1, &end, 10));
    if (at && *end == '/') format.bits = static_cast<uint32_t>(strtoul(end + 1, &end, 10));
    if (!at || !format.rate || !format.channels || !format.frame() || format.frame() > 64u) return false;
    if ((_fd = ::open(kDevice, O_RDONLY | O_CLOEXEC)) < 0) return false;
    Guard guard(_mutex);
    _format = format, _ready = true;
    return true;
}

void SoundIn::work() {
    if (!open()) return;
    uint8_t bytes[4096];
    for (ssize_t n; (n = read(_fd, bytes, sizeof(bytes))) > 0;) {
        Guard guard(_mutex);
        const size_t most = _format.bytes(1000); // what nobody takes within a second is lost
        if (_recorded.size() + static_cast<size_t>(n) > most) _recorded.consume(_recorded.size() < static_cast<size_t>(n) ? _recorded.size() : static_cast<size_t>(n));
        (void)_recorded.append(bytes, static_cast<size_t>(n));
    }
}

void SoundIn::fill(uint32_t rate) {
    _count = _next = 0;
    if (!_started) _started = true, (void)_thread.start<SoundIn, &SoundIn::work>(*this);
    {
        Guard guard(_mutex);
        if (rate != _rate && _ready) _rate = rate, (void)_reader.set(_format, rate, 2);
        const size_t n = _recorded.size() < sizeof(_raw) - _have ? _recorded.size() : sizeof(_raw) - _have;
        if (n) memcpy(_raw + _have, _recorded.data(), n), _recorded.consume(n);
        _have += n;
    }
    if (!_rate) {
        _wait = rate / 200u;
        return;
    }
    memset(_made, 0, sizeof(_made));
    size_t used = 0;
    _count = _reader.add(_raw, _have, 100, _made, kFrames, used);
    memmove(_raw, _raw + used, _have - used);
    _have -= used;
    if (!_count) _wait = rate / 200u; // 5 ms
}

void SoundIn::frame(uint32_t rate, int16_t (&sides)[2]) {
    if (_next == _count && (!_wait || !--_wait)) fill(rate);
    const bool any = _next < _count;
    for (size_t side = 0; side < 2; ++side) sides[side] = any ? static_cast<int16_t>(_made[_next * 2u + side] >> (snd::kSumBits - 16u)) : 0;
    _next += any;
}

} // namespace vrtl
