// Samples through a PWM block of the BCM2835 to BCM2711, which a DMA channel feeds from a ring
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers: BCM2835 ARM Peripherals 4.2 and 9.6, BCM2711 ARM Peripherals 4.2 and 8.6

#include "drivers/bcm-pwm/player.h"

#include "abi/endian.h"
#include "common/hwio.h"

namespace snd::bcm {
namespace {

constexpr uint32_t kPwmControl = 0x00, kPwmStatus = 0x04, kPwmDma = 0x08, kPwmRange1 = 0x10, kPwmRange2 = 0x20;
constexpr uint32_t kPlay = 1u << 0 | 1u << 5 | 1u << 8 | 1u << 13; // both channels, from the FIFO
constexpr uint32_t kClearFifo = 1u << 6, kPwmErrors = 0x13Cu;
constexpr uint32_t kDmaOn = 1u << 31 | 7u << 8 | 7u; // panic and request below 8 words

constexpr uint32_t kDmaControl = 0x00, kDmaBlock = 0x04, kDmaSource = 0x0C;
constexpr uint32_t kActive = 1u << 0, kDmaError = 1u << 8, kPriority = 8u << 16, kPanic = 15u << 20, kWaitWrites = 1u << 28, kReset = 1u << 31;
constexpr uint32_t kWaitResponse = 1u << 3, kDestRequest = 1u << 6, kSourceStep = 1u << 8, kNoWideBursts = 1u << 26;

constexpr uint32_t kMargin = 256; // bytes the DMA may have read ahead of its position
constexpr uint32_t kRampMs = 20;  // from 0 V to the middle

} // namespace

void Player::put(uint32_t at, uint32_t first, uint32_t second) {
    abi::wr_le32(_c.ring + at, first);
    abi::wr_le32(_c.ring + at + 4u, second);
}

void Player::silence(uint32_t from, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes; i += kFrame) put((from + i) % kBytes, _range / 2u, _range / 2u);
}

uint32_t Player::position() const {
    const uint32_t at = usr::mmio_le_r32(_c.dma + kDmaSource) - _c.ring_bus;
    return at < kBytes ? at & ~(kFrame - 1u) : _heard;
}

void Player::halt() {
    usr::mmio_le_w32(_c.dma + kDmaControl, kReset);
    for (uint32_t i = 0; i < 1000u && (usr::mmio_le_r32(_c.dma + kDmaControl) & (kReset | kActive)); ++i) {}
    usr::mmio_le_w32(_c.pwm + kPwmDma, 0u);
    usr::mmio_le_w32(_c.pwm + kPwmControl, 0u);
    _running = false;
}

void Player::start(bool ramp) {
    halt();
    _heard = 0, _ready = 0, _error[0] = _error[1] = 0;
    silence(0, kBytes);
    const uint32_t steps = ramp ? _rate * kRampMs / 1000u : 0u;
    for (uint32_t i = 0; i < steps; ++i) {
        const uint32_t v = static_cast<uint32_t>(uint64_t{_range / 2u} * i / steps);
        put(i * kFrame, v, v);
    }
    _ready = steps * kFrame, _dry = !steps, _quiet = kSoon;

    uint8_t* const control = _c.ring + kBytes;
    for (uint32_t i = 0; i < kBlocks; ++i) {
        const uint32_t words[8] = {kNoWideBursts | _c.request << 16 | kSourceStep | kDestRequest | kWaitResponse,
                                   _c.ring_bus + i * kBlock, _c.fifo_bus, kBlock, 0u, _c.ring_bus + kBytes + (i + 1u) % kBlocks * 32u, 0u, 0u};
        for (uint32_t w = 0; w < 8u; ++w) abi::wr_le32(control + i * 32u + w * 4u, words[w]);
    }
    usr::dma_wmb();

    usr::mmio_le_w32(_c.pwm + kPwmRange1, _range);
    usr::mmio_le_w32(_c.pwm + kPwmRange2, _range);
    usr::mmio_le_w32(_c.pwm + kPwmStatus, kPwmErrors);
    usr::mmio_le_w32(_c.pwm + kPwmControl, kPlay | kClearFifo);
    usr::mmio_le_w32(_c.pwm + kPwmDma, kDmaOn);
    usr::mmio_le_w32(_c.dma + kDmaBlock, _c.ring_bus + kBytes);
    usr::mmio_le_w32(_c.dma + kDmaControl, kWaitWrites | kPanic | kPriority | kActive);
    _running = true;
}

bool Player::init(const Config& c) {
    _c = c;
    usr::mmio_le_w32(_c.pwm + kPwmRange1, 1234u);
    // QEMU has no such block, some of its machines have RAM there: the bit that clears the FIFO always reads as 0.
    usr::mmio_le_w32(_c.pwm + kPwmControl, kClearFifo);
    return usr::mmio_le_r32(_c.pwm + kPwmRange1) == 1234u && !(usr::mmio_le_r32(_c.pwm + kPwmControl) & kClearFifo) && set_rate(48000u);
}

bool Player::set_rate(uint32_t hz) {
    if (hz < 8000u || hz > 48000u) return false;
    if (hz == _rate) return true;
    _rate = hz, _range = (_c.clock_hz + hz / 2u) / hz;
    if (_running) start(false);
    return true;
}

void Player::advance() {
    const uint32_t at = position(), done = (at + kBytes - _heard) % kBytes;
    silence(_heard, done);
    _heard = at;
    if (done < _ready) return void(_ready -= done);
    _quiet = _dry ? _quiet + done : done - _ready;
    if (_quiet > kSoon) _quiet = kSoon;
    _dry = true, _ready = 0;
}

bool Player::poll() {
    if (!_running) return false;
    if (usr::mmio_le_r32(_c.dma + kDmaControl) & kDmaError) {
        ++_underruns;
        start(false);
    }
    advance();
    return !_dry || _quiet < kSoon;
}

uint32_t Player::write(const uint8_t* pcm, uint32_t frames, uint8_t volume) {
    if (!_running) start(true);
    advance();
    if (_dry) {
        _underruns += _quiet < kSoon;
        _ready = kMargin; // of silence
    }
    const uint32_t room = (kBytes - _ready - 2u * kMargin) / kFrame, n = kBytes - _ready <= 2u * kMargin ? 0u : frames < room ? frames : room;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t v[2];
        for (uint32_t ch = 0; ch < 2u; ++ch) {
            const int32_t s = static_cast<int16_t>(abi::rd_le16(pcm + i * 4u + ch * 2u)) * int32_t{volume} / 100;
            const uint32_t x = static_cast<uint32_t>(s + 32768) * _range + _error[ch];
            v[ch] = x >> 16, _error[ch] = x & 0xFFFFu;
        }
        put((_heard + _ready) % kBytes, v[_c.right_first], v[!_c.right_first]);
        _ready += kFrame;
    }
    usr::dma_wmb();
    if (n) _dry = false;
    return n;
}

} // namespace snd::bcm
