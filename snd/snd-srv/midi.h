// /dev/snd/midi: the first open has the real port if there is one, the others a synthesizer each
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "snd-srv/card.h"
#include "snd-srv/midi_synth.h"
#include "snd-srv/timed_synth.h"

namespace snd {

struct MidiByte {
    uint32_t at_us; // when it came
    uint8_t value;
};

class MidiVoice final : public TimedSynth<MidiByte, MidiVoice> {
public:
    uint32_t id = 0;
    MidiDev* port = nullptr; // nullptr: emulated

    void take(const MidiByte& b) { _synth.write(b.value); }
    void make(int16_t* out, size_t frames) { _synth.render(out, frames); }
    bool silent() const { return _synth.silent(); }

private:
    MidiSynth _synth{};
};

class Midi {
public:
    // Without a card only the real port plays.
    void init(MidiDev* port, Card* card) { _port = port, _card = card; }
    bool available() const { return _port || _card; }

    int32_t open();
    void close(uint32_t id);
    int32_t write(abi::IoRing& ring, uint32_t id, const uint8_t* p, size_t n, uint64_t now);
    int32_t read(uint32_t id, uint8_t* p, size_t n);

private:
    MidiVoice* find(uint32_t id) const;

    MidiDev* _port = nullptr;
    Card* _card = nullptr;
    uint32_t _last_id = 0;
    usr::Vec<MidiVoice*> _voices{};
};

} // namespace snd
