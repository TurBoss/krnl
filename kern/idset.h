// Sets of CPUs and of task slots, sized at boot
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace kern {

// The words are provided by the owner, so a set can live in any boot-time array. Single-bit operations are
// atomic; whole-set ones need the owner's lock.
class IdSet {
public:
    using Word = uintptr_t;
    static constexpr uint32_t kWordBits = sizeof(Word) * 8u;
    static constexpr uint32_t kNone = 0xFFFFFFFFu;

    static size_t words_for(uint32_t cpus) { return (cpus + kWordBits - 1u) / kWordBits; }

    void attach(Word* words, size_t n) { w_ = words, n_ = n; }

    bool test(uint32_t c) const {
        const size_t i = c / kWordBits;
        return i < n_ && ((__atomic_load_n(&w_[i], __ATOMIC_ACQUIRE) >> (c % kWordBits)) & 1u) != 0;
    }
    void set(uint32_t c) {
        if (c / kWordBits < n_) __atomic_fetch_or(&w_[c / kWordBits], Word{1} << (c % kWordBits), __ATOMIC_ACQ_REL);
    }
    void clear(uint32_t c) {
        if (c / kWordBits < n_) __atomic_fetch_and(&w_[c / kWordBits], ~(Word{1} << (c % kWordBits)), __ATOMIC_ACQ_REL);
    }

    void reset() {
        for (size_t i = 0; i < n_; ++i) __atomic_store_n(&w_[i], Word{0}, __ATOMIC_RELEASE);
    }
    void assign(const IdSet& o) {
        for (size_t i = 0; i < n_; ++i) __atomic_store_n(&w_[i], o.word(i), __ATOMIC_RELEASE);
    }
    uint32_t count() const {
        uint32_t n = 0;
        for_each([&](uint32_t) { ++n; });
        return n;
    }

    // Lowest member >= from, kNone past the last one.
    uint32_t next(uint32_t from) const {
        for (size_t i = from / kWordBits; i < n_; ++i) {
            Word w = word(i);
            if (i == from / kWordBits) w &= ~Word{0} << (from % kWordBits);
            if (w != 0) return static_cast<uint32_t>(i * kWordBits) + lowest(w);
        }
        return kNone;
    }

    // Members in ascending order. The loop may remove the one it is at.
    struct Iterator {
        const IdSet* set;
        uint32_t at;
        uint32_t operator*() const { return at; }
        Iterator& operator++() {
            at = set->next(at + 1u);
            return *this;
        }
        bool operator!=(const Iterator& o) const { return at != o.at; }
    };
    Iterator begin() const { return {this, next(0)}; }
    Iterator end() const { return {this, kNone}; }

    template <typename F>
    void for_each(F f) const {
        for (uint32_t c = next(0); c != kNone; c = next(c + 1u)) f(c);
    }

    // Visits the members of both sets until f returns true.
    template <typename F>
    static void for_each_common(const IdSet& a, const IdSet& b, F f) {
        for (size_t i = 0; i < a.n_ && i < b.n_; ++i) {
            for (Word w = a.word(i) & b.word(i); w != 0; w &= w - 1u) {
                if (f(static_cast<uint32_t>(i * kWordBits) + lowest(w))) return;
            }
        }
    }

    // Bits [32 * i, 32 * i + 32), the unit of the user interface and of the printed form.
    uint32_t bits32(size_t i) const {
        const size_t w = i * 32u / kWordBits;
        return w < n_ ? static_cast<uint32_t>(static_cast<uint64_t>(word(w)) >> (i * 32u % kWordBits)) : 0u;
    }

private:
    Word word(size_t i) const { return __atomic_load_n(&w_[i], __ATOMIC_ACQUIRE); }
    static uint32_t lowest(Word w) {
        if constexpr (sizeof(Word) == 8) return static_cast<uint32_t>(__builtin_ctzll(w));
        else return static_cast<uint32_t>(__builtin_ctz(static_cast<uint32_t>(w)));
    }

    Word* w_ = nullptr;
    size_t n_ = 0;
};

using CpuSet = IdSet;

// Set of up to millions of slots: each bit of a level above the first tells whether a word below it has members,
// so finding the next member takes a few steps however sparse the set is. Writers need the owner's lock; readers
// without it may miss a change in progress.
class TaskSet {
public:
    using Word = uintptr_t;
    static constexpr uint32_t kWordBits = sizeof(Word) * 8u;
    static constexpr uint32_t kNone = 0xFFFFFFFFu;

    static size_t words_for(uint32_t n) {
        size_t words = 0;
        for (size_t w = n;;) {
            w = (w + kWordBits - 1u) / kWordBits;
            words += w;
            if (w <= 1u) return words;
        }
    }
    void attach(Word* words, uint32_t n) {
        levels_ = 0;
        for (size_t w = n;;) {
            w = (w + kWordBits - 1u) / kWordBits;
            level_[levels_] = words;
            size_[levels_++] = w;
            words += w;
            if (w <= 1u) return;
        }
    }

    void set(uint32_t id) {
        for (uint32_t l = 0; l < levels_; ++l, id /= kWordBits)
            if (__atomic_fetch_or(&level_[l][id / kWordBits], Word{1} << (id % kWordBits), __ATOMIC_ACQ_REL) != 0) return;
    }
    void clear(uint32_t id) {
        for (uint32_t l = 0; l < levels_; ++l, id /= kWordBits)
            if (__atomic_and_fetch(&level_[l][id / kWordBits], ~(Word{1} << (id % kWordBits)), __ATOMIC_ACQ_REL) != 0) return;
    }

    bool test(uint32_t id) const { return ((__atomic_load_n(&level_[0][id / kWordBits], __ATOMIC_ACQUIRE) >> (id % kWordBits)) & 1u) != 0; }

    // Lowest member >= from, kNone past the last one.
    uint32_t next(uint32_t from) const {
        size_t at = from;
        for (uint32_t l = 0; l < levels_;) {
            const size_t i = at / kWordBits;
            const Word w = i < size_[l] ? __atomic_load_n(&level_[l][i], __ATOMIC_ACQUIRE) & (~Word{0} << (at % kWordBits)) : 0;
            if (w == 0) { // up, past this word
                at = i + 1u;
                ++l;
                continue;
            }
            at = i * kWordBits + static_cast<size_t>(__builtin_ctzll(w));
            if (l == 0) return static_cast<uint32_t>(at);
            --l;
            at *= kWordBits;
        }
        return kNone;
    }

    // Members in ascending order. The loop may remove the one it is at.
    struct Iterator {
        const TaskSet* set;
        uint32_t at;
        uint32_t operator*() const { return at; }
        Iterator& operator++() {
            at = set->next(at + 1u);
            return *this;
        }
        bool operator!=(const Iterator& o) const { return at != o.at; }
    };
    Iterator begin() const { return {this, next(0)}; }
    Iterator end() const { return {this, kNone}; }

private:
    static constexpr uint32_t kLevels = 7; // 32-bit ids with 32-bit words
    Word* level_[kLevels] = {};
    size_t size_[kLevels] = {};
    uint32_t levels_ = 0;
};

} // namespace kern
