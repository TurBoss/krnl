// /dev/snd/opl3: each open has an FM chip of its own, the first one the real chip if there is one
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "snd-srv/fm.h"

namespace snd {

// --- One chip ---

void FmVoice::set(uint32_t bank, uint8_t reg, uint8_t value) {
    if (!chip) _synth.write(bank, reg, value);
    else if (!bank || chip->is_opl3) chip->write_reg(chip, static_cast<uint8_t>(bank), reg, value);
}

bool FmVoice::add(const abi::OplWrite* w, size_t n) {
    if (chip) {
        for (size_t i = 0; i < n; ++i) set(w[i].bank, w[i].reg, w[i].value);
        return true;
    }
    if (!n) return true;
    if (_next == _writes.size()) _writes.clear(), _next = 0;
    // The first write, one that comes too late, and one from a clock that runs ahead set the time.
    const int32_t ahead = static_cast<int32_t>(w[0].at_us - _now_us);
    if (!playing || ahead < 0 || ahead > static_cast<int32_t>(4 * kDelayUs)) _now_us = w[0].at_us - kDelayUs;
    return _writes.append(w, n);
}

void FmVoice::reset() {
    _writes.clear(), _next = 0;
    if (!chip) {
        _synth = Opl3Synth{};
        return;
    }
    set(1, 0x05, 1);
    for (uint32_t bank = 0; bank < 2u; ++bank)
        for (uint32_t reg = 0x20; reg < 0xF6u; ++reg) set(bank, static_cast<uint8_t>(reg), 0);
    set(1, 0x04, 0), set(1, 0x05, 0); // an OPL2 until software sets the NEW bit
    set(0, 0x01, 0x20);               // whose operators can have other waves than a sine
    set(0, 0x04, 0x60), set(0, 0x04, 0x80);
}

// An electric piano of two operators
void FmVoice::note(uint32_t channel, uint32_t hz, bool on) {
    constexpr uint32_t kBankChannels = 9;
    channel %= 2u * kBankChannels;
    const uint32_t bank = channel / kBankChannels, local = channel % kBankChannels, slot = local / 3u * 8u + local % 3u;
    const auto put = [&](uint32_t reg, uint32_t v) { set(bank, static_cast<uint8_t>(reg), static_cast<uint8_t>(v)); };
    if (!on || !hz) return put(0xB0u + local, 0);
    if (bank) set(1, 0x05, 1);
    constexpr uint8_t kPatch[5][3] = {{0x20, 0x01, 0x01}, {0x40, 0x10, 0x00}, {0x60, 0xF0, 0xF2}, {0x80, 0x77, 0x77}, {0xE0, 0x00, 0x00}}; // register, modulator, carrier
    for (const auto& r : kPatch) put(r[0] + slot, r[1]), put(r[0] + slot + 3u, r[2]);
    put(0xC0u + local, 0x30);
    uint32_t block = 0, fnum = 0;
    while ((fnum = static_cast<uint32_t>((uint64_t{hz} << (20u - block)) / Opl3Synth::kRate)) > 1023u && block < 7u) ++block;
    if (fnum > 1023u) fnum = 1023u;
    put(0xA0u + local, fnum & 0xFFu), put(0xB0u + local, 0x20u | block << 2 | fnum >> 8);
}

bool FmVoice::begin(uint32_t rate, uint32_t channels) {
    _channels = channels, _at = kBlock;
    return playing = _reader.set({Opl3Synth::kRate, 2, 16}, rate, channels);
}

void FmVoice::render(int16_t* out, size_t frames) {
    while (frames) {
        size_t n = frames;
        for (; _next < _writes.size(); ++_next) {
            const abi::OplWrite& w = _writes[_next];
            const int32_t left = static_cast<int32_t>(w.at_us - _now_us);
            if (left > 0) {
                const uint64_t until = uint64_t{static_cast<uint32_t>(left)} * Opl3Synth::kRate / 1'000'000u + 1u;
                if (until < n) n = static_cast<size_t>(until);
                break;
            }
            _synth.write(w.bank, w.reg, w.value);
        }
        _synth.render(out, n);
        out += n * 2u, frames -= n;
        const uint64_t us = uint64_t{n} * 1'000'000u + _part;
        _now_us += static_cast<uint32_t>(us / Opl3Synth::kRate), _part = static_cast<uint32_t>(us % Opl3Synth::kRate);
    }
}

bool FmVoice::mix(int32_t* sum, size_t frames, uint32_t gain) {
    while (frames) {
        if (_at == kBlock) render(_block, kBlock), _at = 0;
        size_t used = 0;
        const size_t n = _reader.add(reinterpret_cast<const uint8_t*>(_block + _at * 2u), (kBlock - _at) * 4u, gain, sum, frames, used);
        _at += used / 4u, sum += n * _channels, frames -= n;
    }
    return playing = _next < _writes.size() || !_synth.silent();
}

// --- All ---

FmVoice* Fm::find(uint32_t id) const {
    for (FmVoice* v : _voices)
        if (v->id == id) return v;
    return nullptr;
}

int32_t Fm::open() {
    bool taken = false;
    for (const FmVoice* v : _voices) taken |= v->chip != nullptr;
    const bool real = _chip && !taken && (_chip->is_opl3 || !_card); // rather an emulated OPL3 than a real OPL2
    if (!real && !_card) return abi::kErrBusy;
    FmVoice* const v = usr::make<FmVoice>();
    if (!v || !_voices.push(v)) {
        if (v) usr::destroy(v);
        return abi::kErrNoMem;
    }
    v->id = _last_id = _last_id < INT32_MAX ? _last_id + 1u : 1u;
    v->chip = real ? _chip : nullptr;
    v->reset();
    return static_cast<int32_t>(v->id);
}

void Fm::close(abi::IoRing& /*ring*/, uint32_t id) {
    for (size_t i = 0; i < _voices.size(); ++i) {
        FmVoice* const v = _voices[i];
        if (v->id != id) continue;
        if (v->chip) v->reset();
        else _card->leave(*v);
        usr::destroy(v);
        _voices[i] = _voices.back(), _voices.pop();
        return;
    }
}

int32_t Fm::write(abi::IoRing& ring, uint32_t id, const char* p, size_t n) {
    FmVoice* const v = find(id);
    if (!v || !n) return abi::kErrInval;
    if (static_cast<uint8_t>(p[0]) < 2u) {
        if (n % sizeof(abi::OplWrite)) return abi::kErrInval;
        usr::Vec<abi::OplWrite> w;
        if (!w.resize(n / sizeof(abi::OplWrite))) return abi::kErrNoMem;
        __builtin_memcpy(w.data(), p, n);
        if (!v->add(w.data(), w.size())) return abi::kErrNoMem;
    } else {
        constexpr size_t kNumbers = 3;
        uint32_t number[kNumbers]{};
        size_t at = 0, found = 0;
        while (at < n && p[at] >= 'a' && p[at] <= 'z') ++at;
        const auto is = [&](const char* word) { return at == usr::cstr_len(word) && !__builtin_memcmp(p, word, at); };
        const bool reset = is("reset"), reg = is("reg"), note = is("note");
        for (; found < kNumbers; ++found) {
            while (at < n && p[at] == ' ') ++at;
            const size_t first = at;
            for (; at < n && p[at] >= '0' && p[at] <= '9'; ++at) number[found] = number[found] * 10u + static_cast<uint32_t>(p[at] - '0');
            if (at == first) break;
        }
        if (reset) v->reset();
        else if (reg && found == kNumbers && number[0] < 2u && number[1] < 256u && number[2] < 256u) v->set(number[0], static_cast<uint8_t>(number[1]), static_cast<uint8_t>(number[2]));
        else if (note && found == kNumbers) v->note(number[0], number[1], number[2] != 0);
        else return abi::kErrInval;
    }
    if (!v->chip && !v->playing && !_card->mix_in(ring, *v)) return abi::kErrIo;
    return static_cast<int32_t>(n);
}

size_t Fm::status(uint32_t id, char* out, size_t room) const {
    const FmVoice* const v = find(id);
    if (v && v->chip) return usr::fmt_buf(out, room, "chip=%s io=0x%x open=%u\n", v->chip->name, static_cast<unsigned>(v->chip->io_base), static_cast<unsigned>(_voices.size()));
    return usr::fmt_buf(out, room, "chip=emulated-opl3 open=%u\n", static_cast<unsigned>(_voices.size()));
}

} // namespace snd
