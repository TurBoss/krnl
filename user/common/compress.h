// Zstandard (RFC 8878) compressor for buffers of up to 128 KiB: a frame with one block, no checksum
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "common/decompress.h"
#include "common/sort.h"
#include "common/vec.h"

namespace usr {

namespace detail {

inline uint32_t high_bit(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); } // of a number that is not 0

// The decoder reads these bits from the end.
class ZstdBitWriter {
public:
    ZstdBitWriter(uint8_t* out, size_t room) : out_(out), room_(room) {}

    void add(uint32_t value, uint32_t count) {
        bits_ |= uint64_t{value & ((1ULL << count) - 1u)} << used_;
        used_ += count;
        if (used_ < 32u) return;
        if (room_ - size_ >= 4u) abi::wr_le32(out_ + size_, static_cast<uint32_t>(bits_)), size_ += 4u;
        else full_ = true;
        used_ -= 32u, bits_ >>= 32u;
    }
    // Returns the size, 0 without enough room.
    size_t close() {
        add(1u, 1u);
        return finish();
    }
    size_t finish() {
        const size_t bytes = (used_ + 7u) / 8u;
        if (full_ || room_ - size_ < bytes) return 0;
        for (size_t i = 0; i < bytes; ++i) out_[size_++] = static_cast<uint8_t>(bits_ >> (8u * i));
        return size_;
    }

private:
    uint8_t* out_;
    size_t   room_, size_ = 0;
    uint64_t bits_ = 0;
    uint32_t used_ = 0;
    bool     full_ = false;
};

// Finite state entropy coder for up to 53 symbols
struct ZstdFseEncoder {
    uint32_t log = 0; // 0: only one symbol, which takes no bits
    uint16_t next[512];
    struct {
        int32_t  start;
        uint32_t bits;
    } symbols[64];

    // Shares of the symbols, which sum up to 1 << log. Each symbol that occurs has one.
    static void normalize(const uint32_t* counts, uint32_t n, uint32_t total, uint32_t log, int16_t* shares) {
        int32_t left = 1 << log;
        uint32_t most = 0;
        for (uint32_t s = 0; s < n; ++s) {
            const auto share = static_cast<uint32_t>(((uint64_t{counts[s]} << log) + total / 2u) / total);
            shares[s] = static_cast<int16_t>(counts[s] ? share ? share : 1u : 0u);
            left -= shares[s];
            if (shares[s] > shares[most]) most = s;
        }
        while (left < 0) { // the largest ones have the least to lose
            for (uint32_t s = 0; s < n; ++s) if (shares[s] > shares[most]) most = s;
            --shares[most], ++left;
        }
        shares[most] = static_cast<int16_t>(shares[most] + left);
    }

    static uint32_t log_for(const uint32_t* counts, uint32_t n, uint32_t total, uint32_t lowest, uint32_t highest) {
        uint32_t different = 0, log = high_bit(total | 1u);
        for (uint32_t s = 0; s < n; ++s) different += counts[s] != 0;
        log = log > lowest + 2u ? log - 2u : lowest;
        while ((1u << log) < different) ++log;
        return log < highest ? log : highest;
    }

    void build(const int16_t* shares, uint32_t n, uint32_t table_log) {
        log = table_log;
        const uint32_t size = 1u << log, step = (size >> 1) + (size >> 3) + 3u;
        uint8_t table[512];
        uint16_t place[65]{};
        uint32_t high = size - 1u, pos = 0;
        for (uint32_t s = 0; s < n; ++s) {
            place[s + 1u] = static_cast<uint16_t>(place[s] + (shares[s] < 0 ? 1 : shares[s]));
            if (shares[s] < 0) table[high--] = static_cast<uint8_t>(s);
        }
        for (uint32_t s = 0; s < n; ++s) {
            for (int32_t i = 0; i < shares[s]; ++i) {
                table[pos] = static_cast<uint8_t>(s);
                do pos = (pos + step) & (size - 1u);
                while (pos > high);
            }
            const auto share = static_cast<uint32_t>(shares[s] < 0 ? 1 : shares[s]);
            if (share == 0) continue;
            const uint32_t most = share == 1u ? log : log - high_bit(share - 1u);
            symbols[s] = {static_cast<int32_t>(place[s]) - static_cast<int32_t>(share), (most << 16) - (share << most)};
        }
        for (uint32_t i = 0; i < size; ++i) next[place[table[i]]++] = static_cast<uint16_t>(size + i);
    }

    void build_one() { log = 0; }

    uint32_t first_state(uint32_t s) const {
        if (log == 0) return 0;
        const uint32_t bits = (symbols[s].bits + (1u << 15)) >> 16;
        return next[static_cast<int32_t>(((bits << 16) - symbols[s].bits) >> bits) + symbols[s].start];
    }
    uint32_t encode(ZstdBitWriter& out, uint32_t state, uint32_t s) const {
        if (log == 0) return 0;
        const uint32_t bits = (state + symbols[s].bits) >> 16;
        out.add(state, bits);
        return next[static_cast<int32_t>(state >> bits) + symbols[s].start];
    }

    // Description of the shares, for the decoder
    static size_t write_shares(const int16_t* shares, uint32_t n, uint32_t log, uint8_t* to, size_t room) {
        ZstdBitWriter out(to, room);
        int32_t left = (1 << log) + 1, threshold = 1 << log;
        uint32_t bits = log + 1u;
        bool was_none = false;
        out.add(log - 5u, 4u);
        for (uint32_t s = 0; s < n && left > 1;) {
            if (was_none) {
                uint32_t none = 0;
                while (s < n && shares[s] == 0) ++s, ++none;
                for (; none >= 3u; none -= 3u) out.add(3u, 2u);
                out.add(none, 2u);
            }
            int32_t value = shares[s++];
            const int32_t most = 2 * threshold - 1 - left;
            left -= value < 0 ? -value : value;
            was_none = ++value == 1;
            if (value >= threshold) value += most;
            out.add(static_cast<uint32_t>(value), bits - (value < most ? 1u : 0u));
            while (left < threshold) --bits, threshold >>= 1;
        }
        return out.finish();
    }
};

// Codes of up to 11 bits for bytes
struct ZstdHuffEncoder {
    static constexpr uint32_t kMostBits = 11;
    uint16_t code[256];
    uint8_t  length[256];
    uint32_t last = 0, longest = 0; // byte and length

    // False for less than two different bytes.
    bool build(const uint32_t* counts) {
        struct Node {
            uint32_t count;
            uint16_t parent;
            uint16_t byte;
        } nodes[511];
        uint32_t n = 0;
        for (uint32_t b = 0; b < 256; ++b) {
            length[b] = 0;
            if (counts[b]) nodes[n++] = {counts[b], 0, static_cast<uint16_t>(b)}, last = b;
        }
        if (n < 2) return false;
        usr::sort(nodes, n, [](const Node& a, const Node& b) { return a.count < b.count; });
        for (longest = kMostBits + 1u; longest > kMostBits;) {
            // The two rarest nodes of both queues, leaves and those that are made, get a parent.
            for (uint32_t leaf = 0, inner = n, end = n; end < 2u * n - 1u; ++end) {
                const auto rarest = [&] { return inner == end || (leaf < n && nodes[leaf].count <= nodes[inner].count) ? leaf++ : inner++; };
                const uint32_t a = rarest(), b = rarest();
                nodes[end].count = nodes[a].count + nodes[b].count;
                nodes[a].parent = nodes[b].parent = static_cast<uint16_t>(end);
            }
            uint8_t depth[511];
            depth[2u * n - 2u] = 0;
            longest = 0;
            for (uint32_t i = 2u * n - 2u; i-- > 0;) depth[i] = static_cast<uint8_t>(depth[nodes[i].parent] + 1u);
            for (uint32_t i = 0; i < n; ++i) {
                length[nodes[i].byte] = depth[i];
                if (depth[i] > longest) longest = depth[i];
            }
            if (longest > kMostBits) {
                for (uint32_t i = 0; i < n; ++i) nodes[i].count = (nodes[i].count + 1u) / 2u; // less different ones make a lower tree
            }
        }
        uint16_t first[kMostBits + 2u]{}, have[kMostBits + 2u]{};
        for (uint32_t b = 0; b <= last; ++b) ++have[length[b]];
        for (uint32_t bits = longest, low = 0; bits > 0; --bits) {
            first[bits] = static_cast<uint16_t>(low);
            low = (low + have[bits]) >> 1;
        }
        for (uint32_t b = 0; b <= last; ++b) if (length[b]) code[b] = first[length[b]]++;
        return true;
    }

    // The last byte follows from the others. Returns the size, 0 if there is no way to describe the codes.
    size_t write_lengths(uint8_t* to, size_t room) const {
        uint8_t weights[256];
        uint32_t counts[kMostBits + 1u]{};
        for (uint32_t b = 0; b < last; ++b) {
            weights[b] = static_cast<uint8_t>(length[b] ? longest + 1u - length[b] : 0u);
            ++counts[weights[b]];
        }
        const size_t plain = last <= 128u ? 1u + (last + 1u) / 2u : 0u;
        const size_t packed = room > 1u ? pack(weights, counts, to + 1u, room - 1u < 127u ? room - 1u : 127u) : 0u;
        if (packed && (!plain || packed + 1u < plain)) {
            to[0] = static_cast<uint8_t>(packed);
            return packed + 1u;
        }
        if (!plain || plain > room) return 0;
        to[0] = static_cast<uint8_t>(127u + last);
        for (uint32_t b = 0; b < last; b += 2u) to[1u + b / 2u] = static_cast<uint8_t>(weights[b] << 4 | (b + 1u < last ? weights[b + 1u] : 0u));
        return plain;
    }

    size_t write(const uint8_t* data, size_t size, uint8_t* to, size_t room) const {
        ZstdBitWriter out(to, room);
        while (size-- > 0) out.add(code[data[size]], length[data[size]]);
        return out.close();
    }

private:
    size_t pack(const uint8_t* weights, const uint32_t* counts, uint8_t* to, size_t room) const {
        uint32_t n = kMostBits + 1u, different = 0;
        while (n > 0 && counts[n - 1u] == 0) --n;
        for (uint32_t w = 0; w < n; ++w) different += counts[w] != 0;
        if (different < 2 || last < 3u) return 0;
        int16_t shares[kMostBits + 1u];
        ZstdFseEncoder fse;
        const uint32_t log = ZstdFseEncoder::log_for(counts, n, last, 5, 6);
        ZstdFseEncoder::normalize(counts, n, last, log, shares);
        fse.build(shares, n, log);
        const size_t head = ZstdFseEncoder::write_shares(shares, n, log, to, room);
        if (head == 0) return 0;
        ZstdBitWriter out(to + head, room - head);
        uint32_t state[2], i = last; // for the weights at even and odd places
        for (int k = 0; k < 2; ++k) --i, state[i & 1u] = fse.first_state(weights[i]);
        while (i-- > 0) state[i & 1u] = fse.encode(out, state[i & 1u], weights[i]);
        out.add(state[1], log);
        out.add(state[0], log);
        const size_t size = out.close();
        return size ? head + size : 0;
    }
};

} // namespace detail

class ZstdCompressor {
public:
    static constexpr size_t kMostInput = 131072;

    // Returns the size, 0 if the data does not get smaller or fit into the room, the input is too large or there is no memory.
    size_t compress(const uint8_t* src, size_t size, uint8_t* dst, size_t room) {
        constexpr size_t kFrameHeader = 9, kBlockHeader = 3;
        if (size == 0 || size > kMostInput || room <= kFrameHeader + kBlockHeader || !prepare()) return 0;
        abi::wr_le32(dst, 0xFD2FB528u);
        dst[4] = 2u << 6 | 1u << 5; // one segment, with its size in 4 bytes
        abi::wr_le32(dst + 5, static_cast<uint32_t>(size));
        uint8_t* const block = dst + kFrameHeader;
        find_matches(src, size);
        const size_t left = room - kFrameHeader - kBlockHeader; // a block must not be larger than its content
        const size_t packed = write_block(block + kBlockHeader, left < size - 1u ? left : size - 1u);
        if (packed == 0) return 0;
        const auto head = static_cast<uint32_t>(packed << 3 | 2u << 1 | 1u); // compressed, and the last one
        block[0] = static_cast<uint8_t>(head), block[1] = static_cast<uint8_t>(head >> 8), block[2] = static_cast<uint8_t>(head >> 16);
        return kFrameHeader + kBlockHeader + packed;
    }

private:
    static constexpr uint32_t kLongBits = 15, kShortBits = 14;
    static constexpr size_t kLeastMatch = 4;

    struct Sequence {
        uint32_t literals, match;
        uint32_t offset; // 1 to 3: one of the last ones, others are 3 more
    };

    static uint32_t hash_long(const uint8_t* p) { return static_cast<uint32_t>((abi::rd_le64(p) * 0xCF1BBCDCB7A56463ULL) >> (64u - kLongBits)); }
    static uint32_t hash_short(const uint8_t* p) { return static_cast<uint32_t>(((abi::rd_le64(p) << 24) * 0xCF1BBCDCBBULL) >> (64u - kShortBits)); }

    static size_t same_bytes(const uint8_t* a, const uint8_t* b, const uint8_t* end) {
        const uint8_t* const start = a;
        while (a + 8 <= end) {
            const uint64_t differ = abi::rd_le64(a) ^ abi::rd_le64(b);
            if (differ) return static_cast<size_t>(a - start) + static_cast<size_t>(__builtin_ctzll(differ)) / 8u;
            a += 8, b += 8;
        }
        while (a < end && *a == *b) ++a, ++b;
        return static_cast<size_t>(a - start);
    }

    bool prepare() {
        literals_.clear();
        sequences_.clear();
        if (base_ > UINT32_MAX - 2u * kMostInput) longs_.clear(), shorts_.clear();
        if (longs_.empty() || shorts_.empty()) base_ = 1;
        return longs_.resize(size_t{1} << kLongBits) && shorts_.resize(size_t{1} << kShortBits) && literals_.reserve(kMostInput) &&
               sequences_.reserve(kMostInput / kLeastMatch + 1u);
    }

    void add_sequence(const uint8_t* from, size_t count, size_t match, uint32_t offset) {
        (void)literals_.append(from, count);
        uint32_t code = offset + 3u, place = 2; // of the offset among the last ones
        for (uint32_t i = 0; i < 3; ++i) {
            if (count ? last_[i] == offset : (i < 2 ? last_[i + 1u] == offset : last_[0] - 1u == offset)) {
                code = i + 1u;
                place = count ? i : i < 2 ? i + 1u : 2u;
                break;
            }
        }
        if (place == 2) last_[2] = last_[1];
        if (place != 0) last_[1] = last_[0];
        last_[0] = offset;
        (void)sequences_.push(Sequence{static_cast<uint32_t>(count), static_cast<uint32_t>(match), code});
    }

    // Takes the first match that is found, long ones first. Input without any is passed in growing steps.
    void find_matches(const uint8_t* src, size_t size) {
        const uint8_t *at = src, *done = src;
        const uint8_t* const end = src + size;
        const uint32_t base = base_;
        base_ += static_cast<uint32_t>(size);
        last_[0] = 1, last_[1] = 4, last_[2] = 8;
        const auto candidate = [&](uint32_t place) { return place >= base ? src + (place - base) : nullptr; };
        const auto place_of = [&](const uint8_t* p) { return base + static_cast<uint32_t>(p - src); };
        while (at + 9 <= end) {
            const uint32_t h_long = hash_long(at), h_short = hash_short(at);
            const uint8_t* const far = candidate(longs_[h_long]);
            const uint8_t* const near = candidate(shorts_[h_short]);
            longs_[h_long] = shorts_[h_short] = place_of(at);
            const uint8_t *from = at, *match = nullptr;
            if (static_cast<size_t>(at + 1 - src) >= last_[0] && abi::rd_le32(at + 1) == abi::rd_le32(at + 1 - last_[0])) {
                from = at + 1, match = from - last_[0];
            } else if (far && abi::rd_le64(far) == abi::rd_le64(at)) {
                match = far;
            } else if (near && abi::rd_le32(near) == abi::rd_le32(at)) {
                match = near;
                const uint32_t h_next = hash_long(at + 1);
                const uint8_t* const next = candidate(longs_[h_next]);
                longs_[h_next] = place_of(at + 1);
                if (next && abi::rd_le64(next) == abi::rd_le64(at + 1)) from = at + 1, match = next;
            } else {
                at += (static_cast<size_t>(at - done) >> 8) + 1u;
                continue;
            }
            const auto offset = static_cast<uint32_t>(from - match);
            const uint8_t* const stop = from + 4 + same_bytes(from + 4, match + 4, end);
            while (from > done && match > src && from[-1] == match[-1]) --from, --match;
            add_sequence(done, static_cast<size_t>(from - done), static_cast<size_t>(stop - from), offset);
            const uint8_t* const inside = at + 2;
            at = done = stop;
            if (at + 9 > end) break;
            longs_[hash_long(inside)] = shorts_[hash_short(inside)] = place_of(inside);
            longs_[hash_long(at - 2)] = shorts_[hash_short(at - 2)] = place_of(at - 2);
            shorts_[hash_short(at - 1)] = place_of(at - 1);
            // What follows is often the same as before the last change.
            while (at + 9 <= end && static_cast<size_t>(at - src) >= last_[1] && abi::rd_le32(at) == abi::rd_le32(at - last_[1])) {
                const uint32_t again = last_[1];
                const size_t len = 4u + same_bytes(at + 4, at + 4 - again, end);
                longs_[hash_long(at)] = shorts_[hash_short(at)] = place_of(at);
                add_sequence(at, 0, len, again);
                at += len;
                done = at;
            }
        }
        (void)literals_.append(done, static_cast<size_t>(end - done));
    }

    static size_t write_literal_header(uint8_t* to, uint32_t type, size_t size) { // of bytes as they are
        const auto n = static_cast<uint32_t>(size);
        if (n < 32u) return to[0] = static_cast<uint8_t>(type | n << 3), 1;
        if (n < 4096u) return abi::wr_le16(to, static_cast<uint16_t>(type | 1u << 2 | n << 4)), 2;
        to[0] = static_cast<uint8_t>(type | 3u << 2 | n << 4), to[1] = static_cast<uint8_t>(n >> 4), to[2] = static_cast<uint8_t>(n >> 12);
        return 3;
    }

    size_t write_literals(uint8_t* to, size_t room) {
        const uint8_t* const data = literals_.data();
        const size_t n = literals_.size();
        if (room < 5u) return 0;
        uint32_t counts[256]{}, most = 0;
        for (size_t i = 0; i < n; ++i) ++counts[data[i]];
        for (const uint32_t c : counts) if (c > most) most = c;
        if (n > 4u && most == n) {
            const size_t head = write_literal_header(to, 1, n);
            to[head] = data[0];
            return head + 1u;
        }
        if (n >= 64u && most > (n >> 7) + 4u && huff_.build(counts)) {
            const bool one = n < 256u;
            const uint32_t format = one ? 0u : n < 1024u ? 1u : n < 16384u ? 2u : 3u, bits = format < 2u ? 10u : format == 2u ? 14u : 18u;
            const size_t head = format < 2u ? 3u : format + 2u, less = n - n / 32u, most_room = room < less ? room : less;
            size_t at = head < most_room ? huff_.write_lengths(to + head, most_room - head) : 0;
            const size_t streams = at ? head + at : 0;
            if (at && one) {
                const size_t len = huff_.write(data, n, to + streams, most_room - streams);
                at = len ? streams + len : 0;
            } else if (at && streams + 6u < most_room) {
                const size_t part = (n + 3u) / 4u;
                at = streams + 6u;
                for (size_t i = 0; i < 4u && at; ++i) {
                    const size_t len = huff_.write(data + i * part, i < 3u ? part : n - 3u * part, to + at, most_room - at);
                    if (i < 3u) abi::wr_le16(to + streams + i * 2u, static_cast<uint16_t>(len));
                    at = len && len < 65536u ? at + len : 0;
                }
            } else {
                at = 0;
            }
            if (at) {
                const uint64_t value = 2u | format << 2 | uint64_t{n} << 4 | uint64_t{at - head} << (4u + bits);
                for (size_t i = 0; i < head; ++i) to[i] = static_cast<uint8_t>(value >> (8u * i));
                return at;
            }
        }
        if (n + 3u > room) return 0;
        const size_t head = write_literal_header(to, 0, n);
        __builtin_memcpy(to + head, data, n);
        return head + n;
    }

    // Bits that the symbols take with some shares, in 1/256; UINT64_MAX if one of them has none.
    static uint64_t cost(const uint32_t* counts, uint32_t n, const int16_t* shares, uint32_t shares_n, uint32_t log) {
        uint64_t sum = 0;
        for (uint32_t s = 0; s < n; ++s) {
            if (counts[s] == 0) continue;
            if (s >= shares_n || shares[s] == 0) return UINT64_MAX;
            const auto share = static_cast<uint32_t>(shares[s] < 0 ? 1 : shares[s]);
            const uint32_t whole = detail::high_bit(share); // a line between the powers of two is close to the logarithm
            sum += uint64_t{counts[s]} * ((log << 8) - (whole << 8) - (((share << 8) >> whole) - 256u));
        }
        return sum;
    }

    // Chooses how to encode the symbols and describes it. Returns how; false without enough room.
    static bool choose(const uint32_t* counts, uint32_t n, uint32_t total, const int16_t* usual, uint32_t usual_n, uint32_t usual_log, uint32_t highest,
                       detail::ZstdFseEncoder& fse, uint32_t* mode, uint8_t* to, size_t room, size_t* at) {
        int16_t shares[64]{};
        for (uint32_t s = 0; s < n; ++s) {
            if (counts[s] != total) continue;
            if (total < 3u && s < usual_n) break; // the usual shares take less than a byte more
            if (*at >= room) return false;
            to[(*at)++] = static_cast<uint8_t>(s);
            *mode = 1;
            fse.build_one();
            return true;
        }
        const uint32_t log = detail::ZstdFseEncoder::log_for(counts, n, total, 5, highest);
        detail::ZstdFseEncoder::normalize(counts, n, total, log, shares);
        const uint64_t as_usual = cost(counts, n, usual, usual_n, usual_log);
        const size_t size = detail::ZstdFseEncoder::write_shares(shares, n, log, to + *at, room - *at);
        if (as_usual != UINT64_MAX && (size == 0 || as_usual <= cost(counts, n, shares, n, log) + size * 2048u)) {
            *mode = 0;
            fse.build(usual, usual_n, usual_log);
            return true;
        }
        *mode = 2;
        *at += size;
        fse.build(shares, n, log);
        return size != 0;
    }

    static uint32_t code_of(const uint32_t* bases, uint32_t n, uint32_t value) {
        uint32_t lo = 0, hi = n;
        while (hi - lo > 1u) {
            const uint32_t mid = (lo + hi) / 2u;
            if (bases[mid] <= value) lo = mid;
            else hi = mid;
        }
        return lo;
    }
    static uint32_t literal_code(uint32_t n) { return n < 16u ? n : code_of(detail::kZstdLlBase, 36, n); }
    static uint32_t match_code(uint32_t n) { return n < 35u ? n - 3u : code_of(detail::kZstdMlBase, 53, n); }

    size_t write_block(uint8_t* to, size_t room) {
        using namespace detail;
        size_t at = write_literals(to, room);
        const size_t n = sequences_.size();
        if (at == 0 || at + 4u > room) return 0;
        if (n < 128u) to[at++] = static_cast<uint8_t>(n);
        else if (n < 0x7F00u) to[at++] = static_cast<uint8_t>((n >> 8) + 128u), to[at++] = static_cast<uint8_t>(n);
        else to[at] = 255, abi::wr_le16(to + at + 1u, static_cast<uint16_t>(n - 0x7F00u)), at += 3u;
        if (n == 0) return at;

        uint32_t ll[36]{}, of[32]{}, ml[53]{};
        for (const Sequence& s : sequences_) ++ll[literal_code(s.literals)], ++of[high_bit(s.offset)], ++ml[match_code(s.match)];
        const auto total = static_cast<uint32_t>(n);
        const size_t modes = at++;
        uint32_t ll_mode = 0, of_mode = 0, ml_mode = 0;
        if (!choose(ll, 36, total, kZstdPredefLL, 36, 6, 9, ll_fse_, &ll_mode, to, room, &at) ||
            !choose(of, 32, total, kZstdPredefOF, 29, 5, 8, of_fse_, &of_mode, to, room, &at) ||
            !choose(ml, 53, total, kZstdPredefML, 53, 6, 9, ml_fse_, &ml_mode, to, room, &at)) return 0;
        to[modes] = static_cast<uint8_t>(ll_mode << 6 | of_mode << 4 | ml_mode << 2);

        ZstdBitWriter out(to + at, room - at);
        uint32_t ll_state = 0, of_state = 0, ml_state = 0;
        for (size_t i = n; i-- > 0;) {
            const Sequence& s = sequences_[i];
            const uint32_t l = literal_code(s.literals), o = high_bit(s.offset), m = match_code(s.match);
            if (i + 1u == n) {
                ll_state = ll_fse_.first_state(l), of_state = of_fse_.first_state(o), ml_state = ml_fse_.first_state(m);
            } else {
                of_state = of_fse_.encode(out, of_state, o);
                ml_state = ml_fse_.encode(out, ml_state, m);
                ll_state = ll_fse_.encode(out, ll_state, l);
            }
            out.add(s.literals - kZstdLlBase[l], kZstdLlBits[l]);
            out.add(s.match - kZstdMlBase[m], kZstdMlBits[m]);
            out.add(s.offset, o);
        }
        out.add(ml_state, ml_fse_.log);
        out.add(of_state, of_fse_.log);
        out.add(ll_state, ll_fse_.log);
        const size_t size = out.close();
        return size ? at + size : 0;
    }

    Vec<uint8_t>  literals_{};
    Vec<Sequence> sequences_{};
    Vec<uint32_t> longs_{}, shorts_{}; // where bytes with a hash were seen last, from base_ on
    uint32_t      base_ = 1;
    uint32_t      last_[3]{};
    detail::ZstdHuffEncoder huff_{};
    detail::ZstdFseEncoder  ll_fse_{}, of_fse_{}, ml_fse_{};
};

} // namespace usr
