// Block buffering, padding and length shared by MD4, MD5, SHA-1 and SHA-2
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "wipe.h"

namespace crypto {

inline uint32_t rotl(uint32_t x, unsigned n) { return (x << n) | (x >> (32 - n)); }
template <class Word> Word rotr(Word x, unsigned n) { return (x >> n) | (x << (8 * sizeof(Word) - n)); }

// `Core` has the initial state kIv, the byte order kBigEndian and the compression function block().
template <class Core> class BlockHash {
public:
    using Word = decltype(+Core::kIv[0]);
    static constexpr size_t kHash = sizeof(Core::kIv), kBlock = 16 * sizeof(Word);

    BlockHash() { __builtin_memcpy(h_, Core::kIv, sizeof(h_)); }
    ~BlockHash() { wipe(this, sizeof(*this)); }
    BlockHash(const BlockHash&) = default;
    BlockHash& operator=(const BlockHash&) = default;

    BlockHash& update(const void* data, size_t len) {
        auto* p = static_cast<const uint8_t*>(data);
        size_t n = total_ % kBlock;
        total_ += len;
        while (len) {
            if (!n && len >= kBlock) {
                Core::block(h_, p);
                p += kBlock, len -= kBlock;
                continue;
            }
            const size_t part = len < kBlock - n ? len : kBlock - n;
            __builtin_memcpy(buf_ + n, p, part);
            n += part, p += part, len -= part;
            if (n == kBlock) Core::block(h_, buf_), n = 0;
        }
        return *this;
    }

    void final(uint8_t out[kHash]) {
        size_t n = total_ % kBlock;
        buf_[n++] = 0x80;
        __builtin_memset(buf_ + n, 0, kBlock - n);
        if (n > kBlock - 2 * sizeof(Word)) {
            Core::block(h_, buf_);
            __builtin_memset(buf_, 0, kBlock);
        }
        Core::kBigEndian ? abi::wr_be64(buf_ + kBlock - 8, total_ * 8) : abi::wr_le64(buf_ + kBlock - 8, total_ * 8);
        Core::block(h_, buf_);
        for (size_t i = 0; i < kHash / sizeof(Word); ++i) {
            if constexpr (sizeof(Word) == 8) abi::wr_be64(out + 8 * i, h_[i]);
            else Core::kBigEndian ? abi::wr_be32(out + 4 * i, h_[i]) : abi::wr_le32(out + 4 * i, h_[i]);
        }
    }

private:
    Word h_[kHash / sizeof(Word)];
    uint64_t total_ = 0;
    uint8_t buf_[kBlock];
};

} // namespace crypto
