// /dev/snd/opl3: each open has an FM chip of its own, the first one the real chip if there is one
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "snd-srv/card.h"
#include "snd-srv/opl3.h"

namespace snd {

class FmVoice final : public Source {
public:
    uint32_t id = 0;
    Opl3Dev* chip = nullptr; // nullptr: emulated

    // By the distances between the times of the writes
    bool add(const abi::OplWrite* w, size_t n);
    void set(uint32_t bank, uint8_t reg, uint8_t value); // at once
    void reset();
    void note(uint32_t channel, uint32_t hz, bool on);

    bool begin(uint32_t rate, uint32_t channels) override;
    bool mix(int32_t* sum, size_t frames, uint32_t gain) override;

private:
    static constexpr uint32_t kDelayUs = 25'000; // of a write, as the mixer asks for several ms at once
    static constexpr size_t kBlock = 64;         // frames
    void render(int16_t* out, size_t frames);

    Opl3Synth _synth{};
    PcmReader _reader{};
    uint32_t _channels = 2;
    usr::Vec<abi::OplWrite> _writes{};
    size_t _next = 0;          // of them
    uint32_t _now_us = 0, _part = 0; // time of the next frame, and its fraction in 1 / kRate us
    int16_t _block[kBlock * 2] = {};
    size_t _at = kBlock; // in it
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
