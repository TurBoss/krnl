// Dynamically scaled O(1) hash-indexed LRU block and metadata cache
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifndef KRNL_LRU_CACHE_HOST_TEST
#include "common/ring_client.h"
#endif

namespace usr {

struct CacheStats {
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t evictions = 0;
    uint64_t dirty_writes = 0;
    uint64_t capacity_bytes = 0;
    uint32_t slots = 0;
    uint32_t used_slots = 0;
    uint32_t dirty_slots = 0;
};

inline constexpr uint32_t kCacheNil = 0xFFFFFFFFu;

constexpr size_t cache_align_up(size_t v, size_t align) {
    return (v + align - 1u) & ~(align - 1u);
}

inline uint32_t cache_floor_pow2(uint32_t v) {
    if (v <= 1u) return v;
    uint32_t p = 1u;
    while (p <= (v >> 1)) p <<= 1;
    return p;
}

inline uint32_t cache_hash_u64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return static_cast<uint32_t>(k);
}

// Compute a power-of-two slot count scaled to (ram_bytes * num_256ths / 256),
// clamped to [min_bytes, max_bytes]. Uses only bit shifts and 32-bit division
// so 32-bit targets never emit __udivdi3.
inline uint32_t calc_scaled_slots(uint64_t ram_bytes, uint32_t entry_bytes,
                                  uint32_t num_256ths, size_t min_bytes, size_t max_bytes) {
    if (entry_bytes == 0) return 0;
    uint64_t target = (ram_bytes >> 8) * static_cast<uint64_t>(num_256ths);
    if (target < min_bytes) target = min_bytes;
    if (target > max_bytes) target = max_bytes;
    const uint32_t clamped = (target > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : static_cast<uint32_t>(target);
    uint32_t slots = clamped / entry_bytes;
    if (slots == 0) slots = 1u;
    return cache_floor_pow2(slots);
}

#ifndef KRNL_LRU_CACHE_HOST_TEST

inline uint64_t query_system_ram_bytes(abi::IoRing& ring) {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    constexpr uint64_t kFallbackRam = 64ULL * 1024u * 1024u;
#else
    constexpr uint64_t kFallbackRam = 32ULL * 1024u * 1024u;
#endif
    const int32_t fd = p9_open(ring, "/proc/meminfo", abi::kOpenRead);
    if (fd < 0) return kFallbackRam;
    char buf[256]{};
    const int32_t n = p9_read(ring, fd, buf, sizeof(buf) - 1u);
    ring_call(ring, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 290));
    if (n <= 0) return kFallbackRam;
    buf[n] = '\0';

    auto parse_key = [&](const char* key) -> uint64_t {
        const size_t klen = cstr_len(key);
        for (int32_t i = 0; i + static_cast<int32_t>(klen) < n; ++i) {
            bool match = true;
            for (size_t j = 0; j < klen; ++j) {
                if (buf[i + static_cast<int32_t>(j)] != key[j]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                uint64_t val = 0;
                for (int32_t p = i + static_cast<int32_t>(klen);
                     p < n && buf[p] >= '0' && buf[p] <= '9'; ++p) {
                    val = val * 10ULL + static_cast<uint64_t>(buf[p] - '0');
                }
                return val;
            }
        }
        return 0;
    };

    uint64_t pages = parse_key("total_pages=");
    if (pages == 0) pages = parse_key("free_pages=");
    if (pages == 0) return kFallbackRam;
    return pages << 12;
}

inline void* cache_kmap_alloc(abi::IoRing& ring, size_t bytes, size_t* mapped_out) {
    const size_t aligned = cache_align_up(bytes, 4096u);
    if (aligned == 0 || aligned > 0x7FFFFFFFu) return nullptr;
    uint64_t va = 0;
    abi::Sqe sqe = make_sqe(abi::OpCode::kMap, 0, 0, static_cast<uint32_t>(aligned),
                            abi::kProtRead | abi::kProtWrite | abi::kMapLazy, 291);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&va);
    if (ring_call(ring, sqe) != abi::kErrOk || va == 0) return nullptr;
    if (mapped_out) *mapped_out = aligned;
    return reinterpret_cast<void*>(static_cast<uintptr_t>(va));
}

inline void cache_kmap_free(abi::IoRing& ring, void* ptr, size_t mapped_bytes) {
    if (!ptr || mapped_bytes == 0) return;
    ring_call(ring, make_sqe(abi::OpCode::kUnmap, 0, reinterpret_cast<uintptr_t>(ptr),
                             static_cast<uint32_t>(mapped_bytes), 0, 292));
}

#endif // !KRNL_LRU_CACHE_HOST_TEST

class LruCacheCore {
public:
    static constexpr uint8_t kFlagValid = 1u << 0;
    static constexpr uint8_t kFlagDirty = 1u << 1;

    struct SlotMeta {
        uint64_t key;
        uint32_t lru_prev;
        uint32_t lru_next;
        uint32_t hash_next;
        uint8_t  flags;
        uint8_t  pad[3];
    };

    static size_t required_bytes(uint32_t slot_count, uint32_t entry_size, size_t data_align = 64u) {
        if (slot_count == 0 || entry_size == 0) return 0;
        const size_t bucket_bytes = static_cast<size_t>(slot_count) * 2u * sizeof(uint32_t);
        const size_t slots_off = cache_align_up(bucket_bytes, alignof(SlotMeta));
        const size_t slots_bytes = static_cast<size_t>(slot_count) * sizeof(SlotMeta);
        const size_t data_off = cache_align_up(slots_off + slots_bytes, data_align);
        return data_off + static_cast<size_t>(slot_count) * static_cast<size_t>(entry_size);
    }

    bool init_buffer(void* buf, size_t buf_bytes, uint32_t slot_count,
                     uint32_t entry_size, size_t data_align = 64u) {
        if (!buf || slot_count == 0 || (slot_count & (slot_count - 1u)) != 0 || entry_size == 0) {
            return false;
        }
        const size_t need = required_bytes(slot_count, entry_size, data_align);
        if (buf_bytes < need) return false;

        auto* base = reinterpret_cast<uint8_t*>(buf);
        const uint32_t bucket_count = slot_count * 2u;
        const size_t bucket_bytes = static_cast<size_t>(bucket_count) * sizeof(uint32_t);
        const size_t slots_off = cache_align_up(bucket_bytes, alignof(SlotMeta));
        const size_t slots_bytes = static_cast<size_t>(slot_count) * sizeof(SlotMeta);
        const size_t data_off = cache_align_up(slots_off + slots_bytes, data_align);

        buckets_ = reinterpret_cast<uint32_t*>(base);
        slots_ = reinterpret_cast<SlotMeta*>(base + slots_off);
        data_ = base + data_off;
        slot_count_ = slot_count;
        bucket_mask_ = bucket_count - 1u;
        entry_size_ = entry_size;
        stats_ = CacheStats{};
        stats_.slots = slot_count;
        stats_.capacity_bytes = static_cast<uint64_t>(slot_count) * static_cast<uint64_t>(entry_size);

        reset_index();
        return true;
    }

#ifndef KRNL_LRU_CACHE_HOST_TEST
    bool init_kmap(abi::IoRing& ring, uint32_t target_slots, uint32_t min_slots,
                   uint32_t entry_size, size_t data_align = 64u) {
        if (entry_size == 0) return false;
        if (min_slots == 0) min_slots = 1u;
        uint32_t slots = cache_floor_pow2(target_slots);
        if (slots < min_slots) slots = cache_floor_pow2(min_slots);
        if (slots == 0) slots = 1u;

        while (slots >= min_slots) {
            const size_t need = required_bytes(slots, entry_size, data_align);
            size_t mapped = 0;
            void* mem = cache_kmap_alloc(ring, need, &mapped);
            if (mem) {
                map_base_ = mem;
                map_bytes_ = mapped;
                if (init_buffer(mem, mapped, slots, entry_size, data_align)) {
                    return true;
                }
                cache_kmap_free(ring, mem, mapped);
                map_base_ = nullptr;
                map_bytes_ = 0;
                return false;
            }
            if (slots == 1u) break;
            slots >>= 1;
        }
        return false;
    }

    void destroy_kmap(abi::IoRing& ring) {
        if (map_base_) {
            cache_kmap_free(ring, map_base_, map_bytes_);
            map_base_ = nullptr;
            map_bytes_ = 0;
        }
        buckets_ = nullptr;
        slots_ = nullptr;
        data_ = nullptr;
        slot_count_ = 0;
        bucket_mask_ = 0;
        entry_size_ = 0;
        lru_head_ = kCacheNil;
        lru_tail_ = kCacheNil;
        free_head_ = kCacheNil;
    }
#endif

    bool ready() const { return slots_ != nullptr && slot_count_ > 0; }
    uint32_t entry_size() const { return entry_size_; }
    uint32_t slot_count() const { return slot_count_; }
    const CacheStats& stats() const { return stats_; }

    uint32_t peek(uint64_t key) const {
        if (!ready()) return kCacheNil;
        const uint32_t b = cache_hash_u64(key) & bucket_mask_;
        uint32_t idx = buckets_[b];
        while (idx != kCacheNil) {
            if (slots_[idx].key == key) return idx;
            idx = slots_[idx].hash_next;
        }
        return kCacheNil;
    }

    uint32_t lookup(uint64_t key) {
        if (!ready()) return kCacheNil;
        const uint32_t idx = peek(key);
        if (idx != kCacheNil) {
            move_to_mru(idx);
            ++stats_.hits;
            return idx;
        }
        ++stats_.misses;
        return kCacheNil;
    }

    template <typename EvictCb>
    uint32_t insert_or_acquire(uint64_t key, EvictCb&& evict_cb, bool* existed = nullptr) {
        if (!ready()) {
            if (existed) *existed = false;
            return kCacheNil;
        }
        const uint32_t existing = peek(key);
        if (existing != kCacheNil) {
            move_to_mru(existing);
            if (existed) *existed = true;
            return existing;
        }
        if (existed) *existed = false;

        uint32_t idx = kCacheNil;
        if (free_head_ != kCacheNil) {
            idx = free_head_;
            free_head_ = slots_[idx].lru_next;
            ++stats_.used_slots;
        } else {
            idx = lru_tail_;
            // What cannot be written stays; the oldest clean slot goes instead.
            if (idx != kCacheNil && is_dirty(idx) && !write_back(idx, evict_cb)) {
                while (idx != kCacheNil && is_dirty(idx)) idx = slots_[idx].lru_prev;
            }
            if (idx == kCacheNil) return kCacheNil;
            hash_remove(idx);
            lru_remove(idx);
            ++stats_.evictions;
        }

        SlotMeta& sm = slots_[idx];
        sm.key = key;
        sm.flags = kFlagValid;
        hash_insert(idx);
        lru_push_front(idx);
        return idx;
    }

    void mark_dirty(uint32_t slot) {
        if (slot >= slot_count_ || (slots_[slot].flags & kFlagValid) == 0) return;
        if ((slots_[slot].flags & kFlagDirty) == 0) {
            slots_[slot].flags |= kFlagDirty;
            ++stats_.dirty_slots;
        }
    }

    void clear_dirty(uint32_t slot) {
        if (slot >= slot_count_) return;
        if ((slots_[slot].flags & kFlagDirty) != 0) {
            slots_[slot].flags &= static_cast<uint8_t>(~kFlagDirty);
            if (stats_.dirty_slots > 0) --stats_.dirty_slots;
        }
    }

    void mark_flushed(uint32_t slot) {
        if (slot >= slot_count_ || (slots_[slot].flags & kFlagDirty) == 0) return;
        clear_dirty(slot);
        ++stats_.dirty_writes;
    }

    bool is_dirty(uint32_t slot) const {
        return slot < slot_count_ && (slots_[slot].flags & kFlagDirty) != 0;
    }

    bool is_valid(uint32_t slot) const {
        return slot < slot_count_ && (slots_[slot].flags & kFlagValid) != 0;
    }

    uint64_t slot_key(uint32_t slot) const {
        return (slot < slot_count_) ? slots_[slot].key : 0;
    }

    uint8_t* slot_data(uint32_t slot) {
        return data_ + static_cast<size_t>(slot) * static_cast<size_t>(entry_size_);
    }

    const uint8_t* slot_data(uint32_t slot) const {
        return data_ + static_cast<size_t>(slot) * static_cast<size_t>(entry_size_);
    }

    bool invalidate(uint64_t key) {
        if (!ready()) return false;
        const uint32_t idx = peek(key);
        if (idx == kCacheNil) return false;
        if ((slots_[idx].flags & kFlagDirty) != 0) {
            if (stats_.dirty_slots > 0) --stats_.dirty_slots;
        }
        hash_remove(idx);
        lru_remove(idx);
        slots_[idx].flags = 0;
        slots_[idx].lru_next = free_head_;
        free_head_ = idx;
        if (stats_.used_slots > 0) --stats_.used_slots;
        return true;
    }

    template <typename FlushCb>
    bool flush_key(uint64_t key, FlushCb&& flush_cb) {
        if (!ready() || stats_.dirty_slots == 0) return false;
        const uint32_t idx = peek(key);
        return idx != kCacheNil && is_dirty(idx) && write_back(idx, flush_cb);
    }

    // Stops at the first slot that cannot be written and returns false; it and the rest stay dirty.
    template <typename FlushCb>
    bool flush_all(FlushCb&& flush_cb) { return flush_if([](uint64_t) { return true; }, flush_cb); }

    // The same for the keys that `match` accepts
    template <typename Match, typename FlushCb>
    bool flush_if(Match&& match, FlushCb&& flush_cb) {
        if (!ready() || stats_.dirty_slots == 0) return true;
        uint32_t idx = lru_tail_;
        while (idx != kCacheNil && stats_.dirty_slots > 0) {
            const uint32_t prev = slots_[idx].lru_prev;
            if (is_dirty(idx) && match(slots_[idx].key) && !write_back(idx, flush_cb)) return false;
            idx = prev;
        }
        return true;
    }

    // Drops the keys that `match` accepts; returns how many of them were dirty.
    template <typename Match>
    uint32_t invalidate_if(Match&& match) {
        uint32_t lost = 0;
        for (uint32_t i = 0; i < slot_count_; ++i) {
            if (!is_valid(i) || !match(slots_[i].key)) continue;
            lost += is_dirty(i) ? 1u : 0u;
            (void)invalidate(slots_[i].key);
        }
        return lost;
    }

    template <typename FlushCb>
    void invalidate_all(FlushCb&& flush_cb) {
        if (!ready()) return;
        flush_all(flush_cb);
        reset_index();
    }

    void invalidate_all() {
        if (!ready()) return;
        reset_index();
    }

private:
    // The callback returns whether the data was written, or nothing if that cannot fail.
    template <typename WriteCb>
    bool write_back(uint32_t idx, WriteCb&& write) {
        if constexpr (__is_same(decltype(write(slots_[idx].key, slot_data(idx))), bool)) {
            if (!write(slots_[idx].key, slot_data(idx))) return false;
        } else {
            write(slots_[idx].key, slot_data(idx));
        }
        clear_dirty(idx);
        ++stats_.dirty_writes;
        return true;
    }

    void reset_index() {
        const uint32_t bucket_count = bucket_mask_ + 1u;
        for (uint32_t i = 0; i < bucket_count; ++i) buckets_[i] = kCacheNil;
        for (uint32_t i = 0; i < slot_count_; ++i) {
            slots_[i].key = 0;
            slots_[i].lru_prev = kCacheNil;
            slots_[i].lru_next = (i + 1u < slot_count_) ? (i + 1u) : kCacheNil;
            slots_[i].hash_next = kCacheNil;
            slots_[i].flags = 0;
        }
        lru_head_ = kCacheNil;
        lru_tail_ = kCacheNil;
        free_head_ = (slot_count_ > 0) ? 0u : kCacheNil;
        stats_.used_slots = 0;
        stats_.dirty_slots = 0;
    }

    void hash_insert(uint32_t idx) {
        const uint32_t b = cache_hash_u64(slots_[idx].key) & bucket_mask_;
        slots_[idx].hash_next = buckets_[b];
        buckets_[b] = idx;
    }

    void hash_remove(uint32_t idx) {
        const uint32_t b = cache_hash_u64(slots_[idx].key) & bucket_mask_;
        uint32_t cur = buckets_[b];
        uint32_t prev = kCacheNil;
        while (cur != kCacheNil) {
            if (cur == idx) {
                if (prev == kCacheNil) buckets_[b] = slots_[cur].hash_next;
                else slots_[prev].hash_next = slots_[cur].hash_next;
                slots_[cur].hash_next = kCacheNil;
                return;
            }
            prev = cur;
            cur = slots_[cur].hash_next;
        }
    }

    void lru_push_front(uint32_t idx) {
        slots_[idx].lru_prev = kCacheNil;
        slots_[idx].lru_next = lru_head_;
        if (lru_head_ != kCacheNil) slots_[lru_head_].lru_prev = idx;
        else lru_tail_ = idx;
        lru_head_ = idx;
    }

    void lru_remove(uint32_t idx) {
        const uint32_t prev = slots_[idx].lru_prev;
        const uint32_t next = slots_[idx].lru_next;
        if (prev != kCacheNil) slots_[prev].lru_next = next;
        else lru_head_ = next;
        if (next != kCacheNil) slots_[next].lru_prev = prev;
        else lru_tail_ = prev;
        slots_[idx].lru_prev = kCacheNil;
        slots_[idx].lru_next = kCacheNil;
    }

    void move_to_mru(uint32_t idx) {
        if (idx == lru_head_) return;
        lru_remove(idx);
        lru_push_front(idx);
    }

    uint32_t* buckets_ = nullptr;
    SlotMeta* slots_ = nullptr;
    uint8_t*  data_ = nullptr;
#ifndef KRNL_LRU_CACHE_HOST_TEST
    void*     map_base_ = nullptr;
    size_t    map_bytes_ = 0;
#endif
    uint32_t  slot_count_ = 0;
    uint32_t  bucket_mask_ = 0;
    uint32_t  entry_size_ = 0;
    uint32_t  lru_head_ = kCacheNil;
    uint32_t  lru_tail_ = kCacheNil;
    uint32_t  free_head_ = kCacheNil;
    CacheStats stats_{};
};

class BlockLruCache {
public:
    static size_t required_bytes(uint32_t slot_count, uint32_t block_size) {
        return LruCacheCore::required_bytes(slot_count, block_size, 4096u);
    }

    bool init_buffer(void* buf, size_t buf_bytes, uint32_t slot_count, uint32_t block_size) {
        return core_.init_buffer(buf, buf_bytes, slot_count, block_size, 4096u);
    }

#ifndef KRNL_LRU_CACHE_HOST_TEST
    bool init_kmap(abi::IoRing& ring, uint32_t target_slots, uint32_t min_slots, uint32_t block_size) {
        return core_.init_kmap(ring, target_slots, min_slots, block_size, 4096u);
    }

    bool init_scaled(abi::IoRing& ring, uint32_t block_size, uint32_t num_256ths,
                     size_t min_bytes, size_t max_bytes, uint32_t min_slots = 16u) {
        const uint64_t ram = query_system_ram_bytes(ring);
        const uint32_t target = calc_scaled_slots(ram, block_size, num_256ths, min_bytes, max_bytes);
        return core_.init_kmap(ring, target, min_slots, block_size, 4096u);
    }

    void destroy_kmap(abi::IoRing& ring) { core_.destroy_kmap(ring); }
#endif

    bool ready() const { return core_.ready(); }
    uint32_t block_size() const { return core_.entry_size(); }
    uint32_t slot_count() const { return core_.slot_count(); }
    const CacheStats& stats() const { return core_.stats(); }

    uint32_t peek(uint64_t key) const { return core_.peek(key); }
    uint32_t lookup(uint64_t key) { return core_.lookup(key); }

    template <typename EvictCb>
    uint32_t insert_or_acquire(uint64_t key, EvictCb&& evict_cb, bool* existed = nullptr) {
        return core_.insert_or_acquire(key, evict_cb, existed);
    }

    void mark_dirty(uint32_t slot) { core_.mark_dirty(slot); }
    void clear_dirty(uint32_t slot) { core_.clear_dirty(slot); }
    void mark_flushed(uint32_t slot) { core_.mark_flushed(slot); }
    bool is_dirty(uint32_t slot) const { return core_.is_dirty(slot); }
    bool is_valid(uint32_t slot) const { return core_.is_valid(slot); }
    uint64_t slot_key(uint32_t slot) const { return core_.slot_key(slot); }
    uint8_t* slot_data(uint32_t slot) { return core_.slot_data(slot); }
    const uint8_t* slot_data(uint32_t slot) const { return core_.slot_data(slot); }

    bool invalidate(uint64_t key) { return core_.invalidate(key); }

    template <typename FlushCb>
    bool flush_key(uint64_t key, FlushCb&& flush_cb) {
        return core_.flush_key(key, flush_cb);
    }

    template <typename FlushCb>
    bool flush_all(FlushCb&& flush_cb) { return core_.flush_all(flush_cb); }

    template <typename Match, typename FlushCb>
    bool flush_if(Match&& match, FlushCb&& flush_cb) { return core_.flush_if(match, flush_cb); }

    template <typename Match>
    uint32_t invalidate_if(Match&& match) { return core_.invalidate_if(match); }

    template <typename FlushCb>
    void invalidate_all(FlushCb&& flush_cb) { core_.invalidate_all(flush_cb); }

    void invalidate_all() { core_.invalidate_all(); }

private:
    LruCacheCore core_;
};

template <typename Key, typename Value>
class LruCache {
public:
    static constexpr size_t kAlign = (alignof(Value) > 8u) ? alignof(Value) : 8u;
    static constexpr uint32_t kStride = static_cast<uint32_t>(cache_align_up(sizeof(Value), kAlign));

    static size_t required_bytes(uint32_t slot_count) {
        return LruCacheCore::required_bytes(slot_count, kStride, kAlign);
    }

    bool init_buffer(void* buf, size_t buf_bytes, uint32_t slot_count) {
        return core_.init_buffer(buf, buf_bytes, slot_count, kStride, kAlign);
    }

#ifndef KRNL_LRU_CACHE_HOST_TEST
    bool init_kmap(abi::IoRing& ring, uint32_t target_slots, uint32_t min_slots = 32u) {
        return core_.init_kmap(ring, target_slots, min_slots, kStride, kAlign);
    }

    bool init_scaled(abi::IoRing& ring, uint32_t num_256ths,
                     uint32_t min_entries, uint32_t max_entries, uint32_t min_slots = 32u) {
        const uint64_t ram = query_system_ram_bytes(ring);
        const uint32_t target = calc_scaled_slots(
            ram, kStride, num_256ths,
            static_cast<size_t>(min_entries) * kStride,
            static_cast<size_t>(max_entries) * kStride);
        return core_.init_kmap(ring, target, min_slots, kStride, kAlign);
    }

    void destroy_kmap(abi::IoRing& ring) { core_.destroy_kmap(ring); }
#endif

    bool ready() const { return core_.ready(); }
    uint32_t slot_count() const { return core_.slot_count(); }
    const CacheStats& stats() const { return core_.stats(); }

    Value* peek(Key key) {
        const uint32_t s = core_.peek(static_cast<uint64_t>(key));
        return (s != kCacheNil) ? reinterpret_cast<Value*>(core_.slot_data(s)) : nullptr;
    }

    Value* lookup(Key key) {
        const uint32_t s = core_.lookup(static_cast<uint64_t>(key));
        return (s != kCacheNil) ? reinterpret_cast<Value*>(core_.slot_data(s)) : nullptr;
    }

    template <typename EvictCb>
    Value* insert_or_acquire(Key key, EvictCb&& evict_cb, bool* existed = nullptr, uint32_t* slot_out = nullptr) {
        const uint32_t s = core_.insert_or_acquire(
            static_cast<uint64_t>(key),
            [&](uint64_t old_k, uint8_t* old_d) {
                evict_cb(static_cast<Key>(old_k), reinterpret_cast<Value*>(old_d));
            },
            existed);
        if (slot_out) *slot_out = s;
        return (s != kCacheNil) ? reinterpret_cast<Value*>(core_.slot_data(s)) : nullptr;
    }

    Value* insert_or_acquire(Key key, bool* existed = nullptr, uint32_t* slot_out = nullptr) {
        return insert_or_acquire(key, [](Key, Value*) {}, existed, slot_out);
    }

    void mark_dirty(uint32_t slot) { core_.mark_dirty(slot); }
    bool invalidate(Key key) { return core_.invalidate(static_cast<uint64_t>(key)); }
    void invalidate_all() { core_.invalidate_all(); }

    template <typename FlushCb>
    void flush_all(FlushCb&& flush_cb) {
        core_.flush_all([&](uint64_t k, uint8_t* d) {
            flush_cb(static_cast<Key>(k), reinterpret_cast<Value*>(d));
        });
    }

private:
    LruCacheCore core_;
};

} // namespace usr
