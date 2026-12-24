// /dev/snd/opl3: each open has an FM chip of its own, the first one the real chip if there is one
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "snd-srv/card.h"
#include "snd-srv/timed_synth.h"

namespace snd {

class FmVoice final : public TimedSynth<abi::OplWrite, FmVoice> {
public:
    uint32_t id = 0;
    Opl3Dev* chip = nullptr; // nullptr: emulated

    bool write(const abi::OplWrite* w, size_t n); // by the distances between their times
    void set(uint32_t bank, uint8_t reg, uint8_t value); // at once
    void reset();
    void note(uint32_t channel, uint32_t hz, bool on);

    void take(const abi::OplWrite& w);
    void make(int16_t* out, size_t frames);
    bool silent() const { return _synth.silent(); }

private:
    Opl3Synth _synth{};
    uint8_t _level[2] = {255, 255}; // of both sides
};

class Fm {
public:
    // Without a card only the real chip plays.
    void init(Opl3Dev* chip, Card* card) { _chip = chip, _card = card; }
    bool available() const { return _chip || _card; }

    int32_t open();
    void close(abi::IoRing& ring, uint32_t id);
    int32_t write(abi::IoRing& ring, uint32_t id, const char* p, size_t n);
    size_t status(uint32_t id, char* out, size_t room) const;

private:
    FmVoice* find(uint32_t id) const;

    Opl3Dev* _chip = nullptr;
    Card* _card = nullptr;
    uint32_t _last_id = 0;
    usr::Vec<FmVoice*> _voices{};
};

} // namespace snd
