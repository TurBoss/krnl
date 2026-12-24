// exFAT on-disk format 1.0, as the specification of Microsoft describes it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include <stddef.h>
#include <stdint.h>

namespace exfat {

using abi::rd_le16;
using abi::rd_le32;
using abi::rd_le64;
using abi::wr_le16;
using abi::wr_le32;
using abi::wr_le64;

// Boot sector
constexpr char     kFsName[]        = "EXFAT   ";
constexpr size_t   kFsNameSize      = 8;
constexpr size_t   kBsFsName        = 3;
constexpr size_t   kBsPartition     = 64; // its first sector
constexpr size_t   kBsLength        = 72;
constexpr size_t   kBsFatOffset     = 80;
constexpr size_t   kBsFatLength     = 84;
constexpr size_t   kBsHeapOffset    = 88;
constexpr size_t   kBsClusters      = 92;
constexpr size_t   kBsRootCluster   = 96;
constexpr size_t   kBsSerial        = 100;
constexpr size_t   kBsRevision      = 104;
constexpr size_t   kBsFlags         = 106;
constexpr size_t   kBsSectorBits    = 108;
constexpr size_t   kBsClusterBits   = 109; // sectors of a cluster
constexpr size_t   kBsFats          = 110;
constexpr size_t   kBsDrive         = 111;
constexpr size_t   kBsPercent       = 112;
constexpr size_t   kBsCode          = 120;
constexpr size_t   kBsSignature     = 510;
constexpr size_t   kBootSize        = 512;
constexpr uint16_t kBootSignature   = 0xAA55;
constexpr uint32_t kExtSignature    = 0xAA550000; // at the end of the extended boot sectors
constexpr uint16_t kFlagSecondFat   = 1u << 0;
constexpr uint16_t kFlagDirty       = 1u << 1;
constexpr uint16_t kFlagMediaFailed = 1u << 2;
constexpr uint8_t  kPercentUnknown  = 0xFF;

// A boot region: boot sector, 8 extended ones, OEM parameters, a reserved one, checksum. The backup follows.
constexpr uint32_t kBootSectors     = 12;
constexpr uint32_t kBootSumSector   = 11;
constexpr uint32_t kBootExtended    = 8;

constexpr uint32_t kFreeCluster     = 0;
constexpr uint32_t kFirstCluster    = 2;
constexpr uint32_t kMostClusters    = 0xFFFFFFF5;
constexpr uint32_t kBadCluster      = 0xFFFFFFF7;
constexpr uint32_t kMedia           = 0xFFFFFFF8; // the first entry of the FAT
constexpr uint32_t kLastCluster     = 0xFFFFFFFF;

// Directory entries
constexpr size_t   kEntrySize       = 32;
constexpr uint32_t kMostDirBytes    = 256u << 20;
constexpr uint8_t  kTypeEnd         = 0x00;
constexpr uint8_t  kTypeBitmap      = 0x81;
constexpr uint8_t  kTypeUpcase      = 0x82;
constexpr uint8_t  kTypeLabel       = 0x83;
constexpr uint8_t  kTypeFile        = 0x85;
constexpr uint8_t  kTypeStream      = 0xC0;
constexpr uint8_t  kTypeName        = 0xC1;
constexpr uint8_t  kTypeVendorExtension  = 0xE0;
constexpr uint8_t  kTypeVendorAllocation = 0xE1;
constexpr uint8_t  kTypeInUse       = 0x80;
constexpr uint8_t  kTypeSecondary   = 0x40;
constexpr uint8_t  kTypeBenign      = 0x20;
constexpr bool is_benign_secondary(uint8_t type) { return (type & 0xE0) == 0xE0; }

constexpr size_t   kFileSecondaries = 1;
constexpr size_t   kFileSum         = 2;
constexpr size_t   kFileAttr        = 4;
constexpr size_t   kFileCreateTime  = 8;
constexpr size_t   kFileWriteTime   = 12;
constexpr size_t   kFileAccessTime  = 16;
constexpr size_t   kFileWriteTenMs  = 21;
constexpr size_t   kFileWriteZone   = 23;
constexpr uint8_t  kMostSecondaries = 18;
constexpr uint8_t  kAttrReadOnly    = 0x01;
constexpr uint8_t  kAttrDir         = 0x10;
constexpr uint8_t  kAttrArchive     = 0x20;

// The first cluster and the length are at the same place in all entries that have them.
constexpr size_t   kEntryFlags      = 1;
constexpr size_t   kEntryCluster    = 20;
constexpr size_t   kEntryLength     = 24;
constexpr uint8_t  kCanAllocate     = 1u << 0;
constexpr uint8_t  kNoFatChain      = 1u << 1;
constexpr size_t   kStreamNameLen   = 3;
constexpr size_t   kStreamNameHash  = 4;
constexpr size_t   kStreamValid     = 8;
constexpr size_t   kNameChars       = 2;
constexpr uint32_t kEntryChars      = 15;
constexpr uint32_t kMostNameChars   = 255;
constexpr size_t   kUpcaseSum       = 4;
constexpr uint32_t kMostUpcaseBytes = 0x20000;
constexpr size_t   kLabelLen        = 1;
constexpr size_t   kLabelChars      = 2;
constexpr uint32_t kMostLabelChars  = 11;

constexpr uint32_t add32(uint32_t sum, uint8_t byte) { return ((sum >> 1) | (sum << 31)) + byte; }
constexpr uint16_t add16(uint16_t sum, uint8_t byte) { return static_cast<uint16_t>(((sum >> 1) | (sum << 15)) + byte); }

// The checksum of a boot region leaves out what changes in use. "at" counts from the start of the region.
inline uint32_t boot_sum(uint32_t sum, const uint8_t* p, size_t len, size_t at) {
    for (size_t i = 0; i < len; ++i) {
        if (at + i != kBsFlags && at + i != kBsFlags + 1 && at + i != kBsPercent) sum = add32(sum, p[i]);
    }
    return sum;
}

// Of an entry set, which begins with its primary entry
inline uint16_t entry_sum(uint16_t sum, const uint8_t* e, bool is_primary) {
    for (size_t i = 0; i < kEntrySize; ++i) {
        if (!is_primary || (i != kFileSum && i != kFileSum + 1)) sum = add16(sum, e[i]);
    }
    return sum;
}

constexpr uint16_t name_hash(uint16_t hash, uint16_t upper) { return add16(add16(hash, static_cast<uint8_t>(upper)), static_cast<uint8_t>(upper >> 8)); }

constexpr bool is_name_char(uint32_t c) {
    return c >= 32 && c != '"' && c != '*' && c != '/' && c != ':' && c != '<' && c != '>' && c != '?' && c != '\\' && c != '|';
}

struct Geometry {
    uint64_t length = 0; // in sectors, as the next three
    uint32_t fat_offset = 0, fat_length = 0, heap_offset = 0;
    uint32_t clusters = 0, root = 0;
    uint32_t sector_bits = 0, cluster_bits = 0; // of their sizes in bytes
    uint32_t fats = 0, active_fat = 0;

    bool contains(uint32_t c) const { return c >= kFirstCluster && c - kFirstCluster < clusters; }
    uint32_t cluster_size() const { return 1u << cluster_bits; }
    uint64_t cluster_at(uint32_t c) const { return (uint64_t{heap_offset} << sector_bits) + (uint64_t{c - kFirstCluster} << cluster_bits); }
    uint64_t fat_at() const { return (fat_offset + uint64_t{active_fat} * fat_length) << sector_bits; }
    uint64_t bitmap_size() const { return (uint64_t{clusters} + 7) / 8; }

    // Without the checksum of the boot region
    bool parse(const uint8_t* boot) {
        if (__builtin_memcmp(boot + kBsFsName, kFsName, kFsNameSize) != 0 || rd_le16(boot + kBsSignature) != kBootSignature ||
            boot[kBsRevision + 1] != 1 || boot[kBsSectorBits] < 9 || boot[kBsSectorBits] > 12 || boot[kBsSectorBits] + boot[kBsClusterBits] > 25) return false;
        sector_bits = boot[kBsSectorBits];
        cluster_bits = sector_bits + boot[kBsClusterBits];
        length = rd_le64(boot + kBsLength);
        fat_offset = rd_le32(boot + kBsFatOffset);
        fat_length = rd_le32(boot + kBsFatLength);
        heap_offset = rd_le32(boot + kBsHeapOffset);
        clusters = rd_le32(boot + kBsClusters);
        root = rd_le32(boot + kBsRootCluster);
        fats = boot[kBsFats];
        active_fat = rd_le16(boot + kBsFlags) & kFlagSecondFat;
        return fats >= 1 && fats <= 2 && active_fat < fats && length <= ~0ULL >> sector_bits && clusters <= kMostClusters &&
               fat_offset >= 2 * kBootSectors && fat_offset + uint64_t{fat_length} * fats <= heap_offset && contains(root) &&
               (uint64_t{clusters} + kFirstCluster) * 4 <= uint64_t{fat_length} << sector_bits &&
               heap_offset + (uint64_t{clusters} << (cluster_bits - sector_bits)) <= length;
    }
};

// --- Names ---

// A character whose upper case is another one, as the volume defines it
struct Fold { uint16_t from, to; };

// "folds" are those beyond ASCII, in order.
inline uint16_t upper(const Fold* folds, size_t count, uint16_t c) {
    if (c < 128) return c >= 'a' && c <= 'z' ? static_cast<uint16_t>(c - 32) : c;
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (folds[mid].from < c) lo = mid + 1;
        else hi = mid;
    }
    return lo < count && folds[lo].from == c ? folds[lo].to : c;
}

// Takes the upper case table apart, in which 0xffff and a count stand for characters that stay.
struct FoldReader {
    uint32_t sum = 0, at = 0;
    bool skip = false;

    // The next two bytes; false if they are not valid, or emit() returns that.
    template<class Emit>
    bool take(const uint8_t* p, Emit& emit) {
        sum = add32(add32(sum, p[0]), p[1]);
        const uint16_t to = rd_le16(p);
        if (skip) at += to, skip = false;
        else if (to == 0xffff && at != 0xffff) skip = true;
        else {
            if (at > 0xffff || (at != to && at >= 128 && !emit(Fold{static_cast<uint16_t>(at), to}))) return false;
            ++at;
        }
        return true;
    }
};

// Takes one character off UTF-8 text; false if that is not valid.
inline bool take_utf8(const char*& p, const char* end, uint32_t& c) {
    c = static_cast<uint8_t>(*p++);
    if (c < 0x80) return true;
    const int tail = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
    if (c < 0xc2 || c > 0xf4 || end - p < tail) return false;
    c &= 0x3fu >> tail;
    for (int i = 0; i < tail; ++i) {
        const uint8_t next = static_cast<uint8_t>(*p++);
        if ((next & 0xc0) != 0x80) return false;
        c = c << 6 | (next & 0x3fu);
    }
    return c >= (tail == 1 ? 0x80u : tail == 2 ? 0x800u : 0x10000u) && c <= 0x10ffff && (c < 0xd800 || c > 0xdfff);
}

// Passes a character on as one or two units of UTF-16.
template<class Put>
bool put_utf16(uint32_t c, Put&& put) {
    if (c < 0x10000) return put(static_cast<uint16_t>(c));
    return put(static_cast<uint16_t>(0xd800 + ((c - 0x10000) >> 10))) && put(static_cast<uint16_t>(0xdc00 + (c & 0x3ff)));
}

// UTF-8 text of the units of a name
struct NameText {
    char name[kMostNameChars * 3];
    uint32_t used = 0, surrogate = 0;

    bool append(uint32_t c) {
        if (surrogate) {
            if (c < 0xdc00 || c > 0xdfff) return false;
            c = 0x10000 + ((surrogate - 0xd800) << 10) + (c - 0xdc00);
            surrogate = 0;
        } else if (c >= 0xd800 && c <= 0xdbff) {
            surrogate = c;
            return true;
        } else if ((c >= 0xdc00 && c <= 0xdfff) || c < 32 || c == '/' || c == '\\') return false;
        if (c < 128) name[used++] = static_cast<char>(c);
        else {
            const unsigned tail = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
            name[used++] = static_cast<char>((0xffu << (7 - tail)) | (c >> (6 * tail)));
            for (unsigned i = tail; i; --i) name[used++] = static_cast<char>(0x80 | ((c >> (6 * (i - 1))) & 63));
        }
        return true;
    }
};

} // namespace exfat
