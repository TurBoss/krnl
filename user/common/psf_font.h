// The console font: glyphs of 8 pixels a row by character, from a PSF2 file
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "abi/utf8.h"
#include "common/read_all.h"
#include "common/sort.h"
#include "common/vec.h"

namespace usr {

class PsfFont {
public:
    static constexpr uint32_t kNoGlyph = ~0u;

    bool load(abi::IoRing& ring) {
        constexpr const char* kPaths[] = {"/ext2/etc/console8x16.psf", "/boot/console8x16.psf"};
        for (const char* path : kPaths) {
            Vec<char> file;
            if (read_all(ring, path, file) && parse(reinterpret_cast<const uint8_t*>(file.data()), file.size())) return true;
        }
        return false;
    }

    uint32_t height() const { return height_; }
    uint32_t count() const { return count_; }
    const uint8_t* rows(uint32_t glyph) const { return &glyphs_[size_t{glyph} * height_]; }

    // Of a character, and of one with a combining mark
    uint32_t find(uint32_t c, uint32_t mark = 0) const {
        const Key key{c, mark, 0};
        size_t lo = 0, hi = keys_.size();
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (keys_[mid] < key) lo = mid + 1;
            else hi = mid;
        }
        return lo < keys_.size() && !(key < keys_[lo]) ? keys_[lo].glyph : kNoGlyph;
    }

    // Something to draw for each character, if there is a font at all
    uint32_t glyph(uint32_t c) const {
        const uint32_t choice[] = {c, utf8::kReplacement, '?'};
        for (const uint32_t to : choice) {
            if (const uint32_t g = find(to); g != kNoGlyph) return g;
        }
        return kNoGlyph;
    }

private:
    struct Key {
        uint32_t c, mark, glyph;
        bool operator<(const Key& o) const { return c != o.c ? c < o.c : mark < o.mark; }
    };

    bool parse(const uint8_t* p, size_t size) {
        constexpr uint32_t kMagic = 0x864AB572u, kHasTable = 1, kMostHeight = 32;
        constexpr char kSequence = '\xFE', kEnd = '\xFF';
        if (size < 32 || abi::rd_le32(p) != kMagic) return false;
        const uint32_t start = abi::rd_le32(p + 8), count = abi::rd_le32(p + 16), height = abi::rd_le32(p + 24);
        if (!(abi::rd_le32(p + 12) & kHasTable) || abi::rd_le32(p + 20) != height || abi::rd_le32(p + 28) != 8 || height < 8 || height > kMostHeight) return false;
        if (start > size || count == 0 || count > 0xFFFEu || uint64_t{count} * height > size - start) return false;
        glyphs_.clear();
        keys_.clear();
        if (!glyphs_.append(p + start, size_t{count} * height)) return false;
        const char *at = reinterpret_cast<const char*>(p) + start + size_t{count} * height, *const end = reinterpret_cast<const char*>(p) + size;
        for (uint32_t g = 0; g < count && at < end; ++g, ++at) {
            while (at < end && *at != kSequence && *at != kEnd) if (!keys_.push({utf8::take(at, end), 0, g})) return false;
            while (at < end && *at == kSequence) {
                uint32_t c[2]{};
                size_t n = 0;
                for (++at; at < end && *at != kSequence && *at != kEnd; ++n) {
                    const uint32_t next = utf8::take(at, end);
                    if (n < 2) c[n] = next;
                }
                if (n == 2 && !keys_.push({c[0], c[1], g})) return false;
            }
        }
        sort(keys_, [](const Key& a, const Key& b) { return a < b; });
        count_ = count;
        height_ = height;
        return true;
    }

    Vec<uint8_t> glyphs_;
    Vec<Key> keys_; // in order
    uint32_t count_ = 0, height_ = 0;
};

} // namespace usr
