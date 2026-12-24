// /dev/snd/midi: the first open has the real port if there is one, the others a synthesizer each
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "snd-srv/midi.h"

#include "common/mem.h"

namespace snd {

MidiVoice* Midi::find(uint32_t id) const {
    for (MidiVoice* v : _voices)
        if (v->id == id) return v;
    return nullptr;
}

int32_t Midi::open() {
    bool taken = false;
    for (const MidiVoice* v : _voices) taken |= v->port != nullptr;
    const bool real = _port && !taken;
    if (!real && !_card) return abi::kErrBusy;
    MidiVoice* const v = usr::make<MidiVoice>();
    if (!v || !_voices.push(v)) {
        if (v) usr::destroy(v);
        return abi::kErrNoMem;
    }
    v->id = _last_id = _last_id < INT32_MAX ? _last_id + 1u : 1u;
    v->port = real ? _port : nullptr;
    return static_cast<int32_t>(v->id);
}

void Midi::close(uint32_t id) {
    for (size_t i = 0; i < _voices.size(); ++i) {
        MidiVoice* const v = _voices[i];
        if (v->id != id) continue;
        if (!v->port) _card->leave(*v);
        usr::destroy(v);
        _voices[i] = _voices.back(), _voices.pop();
        return;
    }
}

int32_t Midi::write(abi::IoRing& ring, uint32_t id, const uint8_t* p, size_t n, uint64_t now) {
    MidiVoice* const v = find(id);
    if (!v || !n) return abi::kErrInval;
    if (v->port) return v->port->write(v->port, p, n);
    usr::Vec<MidiByte> bytes;
    if (!bytes.resize(n)) return abi::kErrNoMem;
    for (size_t i = 0; i < n; ++i) bytes[i] = {static_cast<uint32_t>(now), p[i]};
    if (!v->add(bytes.data(), n)) return abi::kErrNoMem;
    if (!v->playing && !_card->mix_in(ring, *v)) return abi::kErrIo;
    return static_cast<int32_t>(n);
}

int32_t Midi::read(uint32_t id, uint8_t* p, size_t n) {
    const MidiVoice* const v = find(id);
    if (!v) return abi::kErrInval;
    return v->port ? v->port->read(v->port, p, n) : 0; // the synthesizer says nothing
}

} // namespace snd
