// vrtl: a Sound Blaster 16 with DSP 4.05
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "sb16.h"

namespace vrtl {

using namespace hw;

constexpr uint64_t kNsPerSecond = 1'000'000'000;

Sb16::Sb16(Vm& vm, Dma& dma) : _dma(dma), _out(vm.ring()) {
    _mixer[kSbMixerIrq] = 0x02, _mixer[kSbMixerDma] = 0x22; // interrupt 5, channels 1 and 5
    mixer_defaults();
}

// --- Ports ---

void Sb16::io(uint16_t port, bool in, uint8_t& v, uint64_t now) {
    run(now);
    if (port >= kAdLibBase) return _opl.io(port - kAdLibBase, in, v, now);
    const uint32_t reg = port - kBase;
    if (reg < kOplPorts) return _opl.io(reg, in, v, now);
    if (reg >= 8u && reg < 10u) return _opl.io(reg - 8u, in, v, now);
    if (in) v = 0xFF;
    switch (reg) {
    case kSbMixerAddr:
        if (in) v = _mixer_index;
        else _mixer_index = v;
        break;
    case kSbMixerData:
        if (!in) mixer_write(v);
        else v = _mixer_index == kSbMixerIrqStatus ? _interrupts : _mixer[_mixer_index];
        break;
    case kSbDspReset:
        if (in) break;
        if (!(v & 1u) && _resetting) reset(), answer(kSbDspReady);
        _resetting = v & 1u;
        break;
    case kSbDspRead:
        if (!in) break;
        if (_answers.size()) _last_answer = *_answers.data(), _answers.consume(1);
        v = _last_answer;
        break;
    case kSbDspWrite:
        if (in) v = 0x7F; // ready
        else command(v);
        break;
    case kSbDspStat:
        if (in) v = _answers.size() ? 0xFF : 0x7F, _interrupts &= static_cast<uint8_t>(~kSbIrq8);
        break;
    case kSbDspAck16:
        if (in) _interrupts &= static_cast<uint8_t>(~kSbIrq16);
        break;
    default: break;
    }
}

// --- Mixer ---

void Sb16::mixer_defaults() {
    _mixer[kSbMixerOutput] = 0;
    constexpr uint8_t kLevel = 24u << 3;
    for (const uint8_t reg : {kSbMixerMasterLeft, kSbMixerVoiceLeft, kSbMixerFmLeft}) _mixer[reg] = _mixer[reg + 1] = kLevel;
    _mixer[kSbMixerMaster] = _mixer[kSbMixerVoice] = _mixer[kSbMixerFm] = 0xCC;
    set_gains();
}

void Sb16::mixer_write(uint8_t v) {
    const uint8_t reg = _mixer_index;
    if (reg == kSbMixerReset) return mixer_defaults();
    if (reg == kSbMixerIrqStatus) return;
    _mixer[reg] = v;
    if (reg == kSbMixerOutput) _right = false;
    // The registers of the Sound Blaster Pro and the new ones set the same levels.
    constexpr uint8_t kPairs[][2] = {{kSbMixerMaster, kSbMixerMasterLeft}, {kSbMixerVoice, kSbMixerVoiceLeft}, {kSbMixerFm, kSbMixerFmLeft}};
    for (const auto& [both, left] : kPairs) {
        if (reg == both) _mixer[left] = static_cast<uint8_t>((v & 0xF0u) | (v >> 1 & 8u)), _mixer[left + 1] = static_cast<uint8_t>(v << 4 | (v & 8u));
        if (reg == left) _mixer[both] = static_cast<uint8_t>((_mixer[both] & 0x0Fu) | (v & 0xF0u));
        if (reg == left + 1) _mixer[both] = static_cast<uint8_t>((_mixer[both] & 0xF0u) | v >> 4);
    }
    if (reg == kSbMixerIrq)
        for (uint32_t i = 0; i < sizeof(kSbIrqs); ++i)
            if (v >> i & 1u) _irq_line = kSbIrqs[i];
    set_gains();
}

// The levels at reset are the full volume of the host here: the card has an amplifier behind them.
void Sb16::set_gains() {
    constexpr int32_t kUnit = 65536, kNormal = 24;
    for (uint32_t side = 0; side < 2; ++side) {
        const int32_t master = _mixer[kSbMixerMasterLeft + side] >> 3, voice = _mixer[kSbMixerVoiceLeft + side] >> 3;
        int32_t gain = kUnit;
        for (int32_t steps = 2 * kNormal - master - voice; steps > 0; --steps) gain = gain * 794 / 1000; // -2 dB
        _gain[side] = master && voice ? gain : 0;
    }
}

uint32_t Sb16::channel(bool wide) const {
    const uint32_t set = _mixer[kSbMixerDma], high = set & 0xE0u, low = set & 0x0Bu;
    const uint32_t from = wide && high ? high : low;
    return from ? static_cast<uint32_t>(__builtin_ctz(from)) : 1u;
}

// --- DSP ---

void Sb16::reset() {
    _answers.consume(_answers.size());
    _missing = 0, _transfer = {}, _interrupts = 0, _speaker = _right = false;
}

uint32_t Sb16::arguments(uint8_t c) const {
    if (c >= kSbDma16 && c < kSbPause8) return 3;
    switch (c) {
    case kSbDirectOut:
    case kSbMidiOut:
    case kSbTimeConstant:
    case kSbIdentify:
    case kSbWriteTest: return 1;
    case kSbPlay8:
    case kSbPlay8 + 1:
    case 0x16: // ADPCM of 2 bits, and with a first sample
    case 0x17:
    case kSbRecord8:
    case kSbPlayRate:
    case kSbRecordRate:
    case kSbBlockSize:
    case 0x74: // of 4 and 2.6 bits
    case 0x75:
    case 0x76:
    case 0x77:
    case kSbSilence: return 2;
    default: return 0;
    }
}

void Sb16::command(uint8_t v) {
    if (_missing) {
        _args[_arg_count++] = v;
        if (--_missing) return;
    } else {
        _command = v, _arg_count = 0, _missing = arguments(v);
        if (_missing) return;
    }
    carry_out(_now);
}

void Sb16::carry_out(uint64_t now) {
    static constexpr char kOwner[] = "COPYRIGHT (C) CREATIVE TECHNOLOGY LTD, 1992.";
    const uint32_t size = (_args[0] | static_cast<uint32_t>(_args[1]) << 8) + 1u;
    const auto play = [&](bool automatic, bool record, uint32_t units, uint32_t packed = 1) {
        // A Sound Blaster 16 has no such switch, but programs that set it send both sides.
        const bool stereo = packed == 1 && (_mixer[kSbMixerOutput] & kSbProStereo);
        begin({.record = record, .automatic = automatic, .stereo = stereo, .packed = packed}, units, stereo ? _sample_rate / 2u : _sample_rate);
    };
    if (_command >= kSbDma16 && _command < kSbPause8) {
        const uint32_t units = (_args[1] | static_cast<uint32_t>(_args[2]) << 8) + 1u;
        Transfer t{};
        t.wide = _command < kSbDma8, t.automatic = _command & kSbDmaAuto, t.record = _command & kSbDmaRecord;
        t.is_signed = _args[0] & kSbFormatSigned, t.stereo = _args[0] & kSbFormatStereo;
        return begin(t, units, _by_constant && t.stereo ? _sample_rate / 2u : _sample_rate);
    }
    switch (_command) {
    case kSbDirectOut:
        _level[0] = _level[1] = (_args[0] - 128) * 256;
        if (!_active) activate(_rate ? _rate : 22050u);
        _last_sound = now;
        break;
    case kSbDirectIn: answer(0x80); break;
    case kSbPlay8:
    case kSbPlay8 + 1: play(false, false, size); break;
    case kSbPlay8Auto: play(true, false, _block); break;
    case kSbPlay8FastAuto: play(true, false, _block); break;
    case kSbPlay8Fast: play(false, false, _block); break;
    case kSbRecord8: play(false, true, size); break;
    case kSbRecord8Auto:
    case kSbRecord8FastAuto: play(true, true, _block); break;
    case kSbRecord8Fast: play(false, true, _block); break;
    case 0x16:
    case 0x17: play(false, false, size, 4); break;
    case 0x1F: play(true, false, _block, 4); break;
    case 0x74:
    case 0x75: play(false, false, size, 2); break;
    case 0x7D: play(true, false, _block, 2); break;
    case 0x76:
    case 0x77: play(false, false, size, 3); break;
    case 0x7F: play(true, false, _block, 3); break;
    case kSbTimeConstant: _sample_rate = 1'000'000u / (256u - _args[0]), _by_constant = true; break;
    case kSbPlayRate:
    case kSbRecordRate: {
        const uint32_t rate = static_cast<uint32_t>(_args[0]) << 8 | _args[1];
        _sample_rate = rate < 5000u ? 5000u : rate > 45454u ? 45454u : rate, _by_constant = false;
        break;
    }
    case kSbBlockSize: _block = size; break;
    case kSbSilence: { // a block without DMA
        Transfer t{};
        t.packed = 0;
        begin(t, size, _sample_rate);
        break;
    }
    case kSbPause8:
    case kSbPause16: _transfer.paused = true; break;
    case kSbContinue8:
    case kSbContinue16:
        _transfer.paused = false;
        if (_transfer.on) activate(_rate);
        break;
    case kSbSpeakerOn: _speaker = true; break;
    case kSbSpeakerOff: _speaker = false; break;
    case kSbSpeaker: answer(_speaker ? 0xFF : 0); break;
    case kSbEndAuto16:
    case kSbEndAuto8: _transfer.automatic = false; break;
    case kSbIdentify: answer(static_cast<uint8_t>(~_args[0])); break;
    case kSbVersion: answer(4), answer(5); break;
    case kSbCopyright:
        for (const char c : kOwner) answer(static_cast<uint8_t>(c));
        break;
    case kSbWriteTest: _test = _args[0]; break;
    case kSbReadTest: answer(_test); break;
    case kSbInterrupt8: _interrupts |= kSbIrq8; break;
    case kSbInterrupt16: _interrupts |= kSbIrq16; break;
    case 0xF8: answer(0); break;
    default: break; // MIDI, and what the card does not have
    }
}

// --- Playing ---

void Sb16::activate(uint32_t rate) {
    if (_active && rate == _rate) return;
    _rate = rate, _active = true, _time = _last_sound = _now;
    _out.start(rate);
}

void Sb16::begin(const Transfer& t, uint32_t units, uint32_t rate) {
    if (rate < abi::kPcmMinRate) rate = abi::kPcmMinRate;
    _transfer = t;
    _transfer.on = true, _transfer.paused = false;
    _transfer.block = _transfer.left = units;
    activate(rate);
}

void Sb16::end_block() {
    _interrupts |= _transfer.wide ? kSbIrq16 : kSbIrq8;
    if (_transfer.automatic) _transfer.left = _transfer.block;
    else _transfer.on = false;
}

void Sb16::frame(int32_t* sides) {
    Transfer& t = _transfer;
    const uint32_t dma = channel(t.wide);
    for (uint32_t i = t.stereo && _right; i < t.samples(); ++i) {
        _right = i == 1;
        if (!t.on) return;
        uint16_t raw = 0;
        if (t.packed) {
            uint8_t bytes[2] = {};
            // 16 bits by an 8-bit channel take two transfers.
            const uint32_t need = t.wide && dma < kDmaPerController ? 2 : 1;
            const uint8_t silence = t.wide || t.is_signed ? 0 : 0x80;
            if ((t.record ? _dma.fill(dma, silence, need) : _dma.read(dma, bytes, need)) != need) return;
            raw = static_cast<uint16_t>(bytes[0] | bytes[1] << 8);
        }
        if (--t.left == 0) end_block();
        if (t.record || t.packed != 1) {
            sides[0] = sides[1] = 0;
            continue;
        }
        const int32_t v = t.wide ? static_cast<int16_t>(t.is_signed ? raw : raw ^ 0x8000u) : static_cast<int16_t>((t.is_signed ? raw : raw ^ 0x80u) << 8);
        sides[i] = v;
        if (!t.stereo) sides[1] = v;
    }
    _right = false;
}

void Sb16::make(int16_t* to, uint32_t frames) {
    for (uint32_t i = 0; i < frames; ++i) {
        // A byte of ADPCM has several samples.
        const bool plays = _transfer.on && !_transfer.paused;
        if (plays && (_transfer.packed < 2u || i % _transfer.packed == 0)) frame(_level);
        for (uint32_t side = 0; side < 2; ++side) {
            if (!plays) _level[side] -= _level[side] / 1024; // to silence, without a click
            *to++ = static_cast<int16_t>(static_cast<int64_t>(_level[side]) * _gain[side] >> 16);
        }
    }
}

void Sb16::run(uint64_t now) {
    constexpr uint64_t kLongest = kNsPerSecond / 10, kPause = kNsPerSecond / 2;
    _now = now;
    _opl.run(now);
    if (!_active || now <= _time) return;
    if (now - _time > kLongest) _time = now - kLongest; // the guest was stopped
    int16_t samples[256 * 2];
    constexpr uint32_t kMost = sizeof(samples) / sizeof(samples[0]) / 2u;
    for (uint32_t left = _out.frames_in(now - _time); left;) {
        const uint32_t n = left < kMost ? left : kMost;
        make(samples, n);
        _out.play(samples, n);
        left -= n;
    }
    _time = now;
    if (_transfer.on && !_transfer.paused) _last_sound = now;
    if (now - _last_sound > kPause) _active = false, _level[0] = _level[1] = 0;
}

uint64_t Sb16::due() const {
    constexpr uint64_t kStep = kNsPerSecond / 100;
    uint64_t at = _active ? _time + kStep : kNever;
    if (_active && _transfer.on && !_transfer.paused) {
        const uint64_t frames = uint64_t{_transfer.left} * (_transfer.packed ? _transfer.packed : 1u) / _transfer.samples() + 1u, end = _time + frames * kNsPerSecond / _rate;
        if (end < at) at = end;
    }
    return at < _opl.due() ? at : _opl.due();
}

} // namespace vrtl
