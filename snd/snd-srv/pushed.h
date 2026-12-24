// A stream over a driver that has a buffer of its own and takes samples by write_pcm
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/snd_drv.h"

namespace snd {

class Pushed {
public:
    bool open(SndDev* drv, abi::IoRing& ring, const PcmFormat& f, const PlayRing& mem, uint32_t from) {
        if (f.rate != drv->sample_rate && drv->set_rate) (void)drv->set_rate(drv, ring, f.rate);
        if (!(f == PcmFormat{drv->sample_rate, drv->channels, drv->bits})) return false;
        _mem = mem, _at = from, _format = f, _failed = false;
        return true;
    }

    // Writes what is ready while the driver has less than kAheadMs, and returns the offset behind it
    uint32_t position(SndDev* drv, abi::IoRing& ring, uint64_t now, uint32_t ready) {
        if (_full_us < now) _full_us = now;
        const uint32_t frame = _format.frame(), unit = _format.bytes(kUnitMs);
        for (ready -= ready % frame; ready && !_failed && _full_us - now < kAheadMs * 1000u;) {
            uint32_t n = ready < unit ? ready : unit;
            if (n > _mem.bytes - _at) n = _mem.bytes - _at;
            const int32_t r = drv->write_pcm(drv, ring, _mem.data + _at, n);
            _failed = r < 0;
            if (r <= 0) break;
            _at = (_at + static_cast<uint32_t>(r)) % _mem.bytes, ready -= static_cast<uint32_t>(r);
            // The clock of the card may be faster than ours: 0.5 % less keeps its buffer from running empty.
            _full_us += uint64_t{static_cast<uint32_t>(r) / frame} * 995000u / _format.rate;
            if (static_cast<uint32_t>(r) < n) break;
        }
        return _at;
    }
    bool failed() const { return _failed; }
    bool empty(uint64_t now) const { return _full_us <= now; }

private:
    static constexpr uint32_t kAheadMs = 100, kUnitMs = 10;
    PlayRing _mem{};
    PcmFormat _format{};
    uint32_t _at = 0;
    uint64_t _full_us = 0; // when all that was written has been heard
    bool _failed = false;
};

} // namespace snd
