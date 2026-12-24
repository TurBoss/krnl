// A General MIDI synthesizer of 18 voices on an emulated OPL3
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "snd-srv/gm_bank.h"
#include "snd-srv/opl3.h"

namespace snd {

class MidiSynth {
public:
    MidiSynth() { reset(); }

    void write(uint8_t byte); // of a stream of messages
    void render(int16_t* out, size_t frames) { _chip.render(out, frames); } // stereo at Opl3Synth::kRate
    bool silent() const { return _chip.silent(); }

private:
    static constexpr uint32_t kChannels = 16, kDrums = 9, kBankVoices = 9, kVoices = 2 * kBankVoices;
    static constexpr int32_t kNote = 64; // steps of the pitch in a semitone

    struct Channel {
        uint8_t program = 0, volume = 100, expression = 127, pan = 64, modulation = 0;
        uint8_t parameter[2] = {127, 127}, bend_range = 2; // parameter: the registered one that is set, high byte first
        int16_t bend = 0;                                  // -8192 to 8191
        bool sustain = false;
    };
    struct Voice {
        const GmPatch* patch = nullptr;
        uint8_t channel = 0, note = 0, velocity = 0;
        int16_t pitch = 0; // the note that sounds
        bool on = false, held = false; // held: by the pedal, its key is up
        uint32_t since = 0;
    };

    void reset();
    void message();
    void note_on(uint32_t channel, uint8_t note, uint8_t velocity);
    void note_off(uint32_t channel, uint8_t note);
    void control(uint32_t channel, uint8_t number, uint8_t value);
    void release(uint32_t voice);
    void set_pitch(uint32_t voice, bool on);
    void set_level(uint32_t voice);
    template <class F> void each_voice(uint32_t channel, F&& f) {
        for (uint32_t i = 0; i < kVoices; ++i)
            if (_voices[i].on && _voices[i].channel == channel) f(i);
    }
    void put(uint32_t voice, uint32_t reg, uint32_t v) { _chip.write(voice / kBankVoices, static_cast<uint8_t>(reg + voice % kBankVoices), static_cast<uint8_t>(v)); }
    void put_operator(uint32_t voice, bool carrier, uint32_t reg, uint32_t v) {
        const uint32_t n = voice % kBankVoices;
        _chip.write(voice / kBankVoices, static_cast<uint8_t>(reg + n / 3u * 8u + n % 3u + (carrier ? 3u : 0u)), static_cast<uint8_t>(v));
    }

    Opl3Synth _chip{};
    Channel _channels[kChannels]{};
    Voice _voices[kVoices]{};
    uint32_t _count = 0; // of notes
    uint8_t _status = 0, _data[2] = {};
    uint32_t _have = 0;
};

} // namespace snd
