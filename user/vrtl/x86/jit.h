// vrtl: translates hot code of the guest to RIR for rivr's native JIT
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "jit_state.h"
#include "x86_decode.h"

#include <array>
#include <deque>
#include <memory>
#include <stdint.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct JitImage; // rivr's

namespace vrtl {

class Interpreter;

struct JitInsn {
    uint32_t rip = 0;
    bool patched = false; // the program changes its immediate and displacement, which are read from here
    Insn in{};
};

struct JitBlock {
    uint32_t first = 0, count = 0;  // of the region's instructions
    int32_t taken = -1, next = -1;  // blocks, or outside of the region
    uint32_t taken_rip = 0, next_rip = 0;
    uint32_t edges = 0; // that lead here
    uint32_t loop = 0;  // instructions of the largest loop that starts here
};

// What the code is translated for besides its address
struct JitShape {
    uint8_t mode = 0, stack = 0; // bytes of addresses in the code and stack segments
    uint8_t flat = 0;            // the segments with all of the address space
    uint8_t direct = 0;          // bit 0: low RAM (<0xA0000) direct, bit 1: high RAM (>=1 MiB) direct
    bool operator==(const JitShape&) const = default;
};

// Code reached from one address by direct branches
struct Region {
    Region();
    ~Region();
    void drop(); // the translation

    struct Chunk { // code that must not have changed, within a page
        uint32_t va, at, bytes;
        uint64_t gpa;
        const uint8_t* host;
    };
    struct Field { // of patched instructions
        uint32_t va;
        uint8_t bytes;
        int64_t* value;
        const uint8_t* host;
    };

    uint32_t rip = 0, base = 0, last = 0, gpa_page = 0; // the entry, of the code segment, highest address, and physical page
    JitShape shape{};
    std::vector<JitInsn> insns{};
    std::vector<JitBlock> blocks{};
    std::vector<Chunk> chunks{};
    std::vector<uint8_t> bytes{};
    std::vector<Field> fields{};
    std::unique_ptr<JitImage> image;
    void (*code)(JitState*) = nullptr;
    uint32_t changed = 0, wait = 0, entries = 0, retries = 0; // how often its code has, requests until retranslate, tier-1 entries, and direct-RAM bailouts
    uint64_t executed = 0;
    uint8_t tier = 0;
    bool no_bail = false;
    uint64_t verified_gen = 0;
};

enum class Flow { kPlain, kBranch, kJump, kLeave, kStop };
Flow flow(const Insn& in); // kStop: not for translated code
uint32_t branch_target(const Insn& in, uint32_t rip);

struct CodeArena {
    static constexpr size_t kChunk = 65536;
    struct Chunk {
        uint8_t* base = nullptr;
        size_t size = 0, used = 0;
    };
    std::vector<Chunk> chunks{};
    bool unavailable = false;

    ~CodeArena();
    uint8_t* alloc(size_t bytes, size_t align = 16);
    void reset();
};

class Jit;
struct CompileCache;
// Sets the region's code; false if it cannot be compiled.
bool compile(Region& r, uint32_t opt_level = 2, CodeArena* arena = nullptr, Jit* jit = nullptr);

class Jit {
public:
    static constexpr int32_t kBudget = 1024, kSoftBudget = 65536;
    static constexpr uint32_t kCodeGranuleShift = 4; // 16-byte granularity in code_map

    explicit Jit(Interpreter& interpreter);
    ~Jit();
    CompileCache* compile_cache() { return _compile_cache.get(); }
    void set_compile_cache(std::unique_ptr<CompileCache> c);

    int32_t budget() const;
    const uint8_t* code_map(uint64_t ram_size);
    const uint8_t* page_map(uint64_t ram_size);
    JitState::Dispatch* dispatch_table() { return _dispatch; }
    static uint32_t dispatch_index(uint32_t rip) { return (rip ^ (rip >> JitState::kDispatchShift)) & (JitState::kDispatchSize - 1u); }
    void clear_dispatch();
    void (**alloc_link(uint32_t target_rip))(JitState*);
    void unlink_rip(uint32_t rip);
    void evict_dispatch(const Region& r) {
        JitState::Dispatch& d = _dispatch[dispatch_index(r.rip)];
        if (d.code == r.code) d = JitState::Dispatch{};
        unlink_rip(r.rip);
    }
    void account(Region& entry, const Region* last, uint32_t insns) {
        Region& r = last ? *const_cast<Region*>(last) : entry;
        r.executed += insns;
        if (r.tier == 1 && r.executed >= kTier2Insns) evict_dispatch(r);
    }
    uintptr_t dispatch_tag_for(uint32_t base, uint32_t limit, const JitShape& shape);
    void register_dispatch(const Region& r, uint32_t cs_limit);

    // The region at RIP, if there is one that is translated for the present shape
    bool maybe_has_va(uint32_t va) const {
        const uint32_t b1 = bloom_bit1(va), b2 = bloom_bit2(va);
        return ((_va_bloom[b1 >> 6] >> (b1 & 63u)) & (_va_bloom[b2 >> 6] >> (b2 & 63u)) & 1u) != 0;
    }
    Region* find(uint32_t va);
    inline Region* enter_fast(uint32_t va, uint32_t base, const JitShape& shape, uint32_t cr3, uint32_t cs_limit, int32_t budget_val, JitState& state) {
        const CacheEntry& e = _cache[cache_index(va, base)];
        Region* const r = e.region;
        if (e.gen != _code_gen || e.cr3 != cr3 || !r || e.key.va != va || e.key.base != base || !(e.key.shape == shape) || r->verified_gen != _code_gen || r->last > cs_limit) return nullptr;
        if (r->tier == 1 && r->executed >= kTier2Insns) return nullptr; // promote to Tier 2 via enter()
        if (!r->no_bail && (r->shape.direct & 3u) == 3u && r->retries >= 256u) return nullptr; // recompile with inline slow calls via enter()
        JitState::Dispatch& d = _dispatch[dispatch_index(r->rip)];
        d.tag = state.dispatch_tag | r->rip;
        d.code = r->code;
        state.region = r;
        state.budget = budget_val;
        state.retry = 0;
        ++_counts.entered;
        return r;
    }
    Region* translate(uint32_t va);
    // Checks its code and prepares the state.
    bool enter(Region& r);

    void patched(uint32_t va) {
        if (_patched.size() < kMaxPatched) _patched.insert(va);
    }
    void invalidate_code() { ++_code_gen, ++_counts.invalidations, clear_dispatch(); }
    uint32_t translate_gen() const { return _translate_gen; }
    void invalidate_page(uint64_t gpa);
    void clear();
    bool code_page(uint64_t gpa) const { return gpa / kPage < _code_pages.size() && _code_pages[gpa / kPage]; }
    bool has_code_va(uint32_t va) const {
        const uint32_t pg = va >> JitState::kPageShift;
        if (!((_code_va_bloom[(pg & 4095u) >> 6] >> (pg & 63u)) & 1u)) return false;
        return _code_vas.count(pg) != 0;
    }
    const std::unordered_map<uint32_t, uint64_t>& code_vas() const { return _code_vas; }
    bool has_code_bytes(uint64_t gpa, uint32_t bytes) const;
    struct Counts {
        uint32_t translated = 0, failed = 0;
        uint64_t entered = 0, invalidations = 0;
    };
    const Counts& counts() const { return _counts; }
    // Whether the running region has code there
    static bool overlaps(const Region& r, const uint8_t* host, uint32_t bytes);
    static bool direct_field(const JitShape& shape, uint32_t va) {
        return ((shape.direct & 1u) && va < 0xA0000u - 4u) || ((shape.direct & 2u) && va >= 0x100000u);
    }

private:
    static constexpr uint32_t kPage = 1u << JitState::kPageShift, kTier1Insns = 48, kRegionInsns = 128, kCacheSize = 8192;
    static constexpr uint64_t kTier2Insns = 4194304;
    static constexpr size_t kMaxRegions = 16384, kMaxPatched = 2048;

    struct Key {
        uint32_t va, gpa_page, base;
        JitShape shape;
        bool operator==(const Key&) const = default;
    };
    struct Hash {
        size_t operator()(const Key& k) const;
    };
    struct CacheEntry {
        Key key{};
        uint32_t cr3 = 0;
        Region* region = nullptr;
        uint64_t gen = 0;
    };

    static uint32_t cache_index(uint32_t va, uint32_t base) { return (va ^ (va >> 14) ^ (base >> 4)) & (kCacheSize - 1u); }
    static uint32_t cache_index(const Key& k) { return cache_index(k.va, k.base); }
    uint32_t active_cr3() const;
    Key key(uint32_t va) const;
    bool explore(Region& r, uint32_t max_insns = kRegionInsns);
    void connect(Region& r, const std::unordered_map<uint32_t, uint32_t>& at, const std::unordered_map<uint32_t, uint32_t>& inlined_calls,
                 const std::unordered_map<uint32_t, uint32_t>& inlined_rets);
    void keep_code(Region& r);
    void mark_code_page(uint64_t gpa);
    void mark_code_range(Region& r, uint64_t gpa, uint32_t bytes);
    void rebuild_page_bits(uint32_t pg);
    void changed(Region& r);

    static uint32_t bloom_bit1(uint32_t va) { return (va ^ (va >> 13)) & 32767u; }
    static uint32_t bloom_bit2(uint32_t va) { return ((va * 0x9E3779B1u) >> 17) & 32767u; }
    void mark_va(uint32_t va) {
        const uint32_t b1 = bloom_bit1(va), b2 = bloom_bit2(va);
        _va_bloom[b1 >> 6] |= uint64_t{1} << (b1 & 63u);
        _va_bloom[b2 >> 6] |= uint64_t{1} << (b2 & 63u);
    }
    Region* ht_find(const Key& k) const;
    void ht_insert(Region* r);

    Interpreter& _i;
    Counts _counts{};
    uint64_t _code_gen = 1;
    uint32_t _translate_gen = 1;
    uint64_t _va_bloom[512]{};
    uint64_t _code_va_bloom[64]{};
    CacheEntry _cache[kCacheSize]{};
    struct DispatchCtx {
        uint32_t base, limit, id;
        JitShape shape;
    };
    JitState::Dispatch _dispatch[JitState::kDispatchSize]{};
    std::vector<DispatchCtx> _dispatch_ctxs{};
    uint32_t _next_dispatch_id = 1;
    std::vector<std::unique_ptr<Region>> _regions{};
    std::vector<Region*> _region_ht{};
    std::unordered_set<uint32_t> _patched{};
    std::unordered_map<uint32_t, uint64_t> _code_vas{}; // addresses of such instructions
    std::vector<uint8_t> _code_pages{};      // by guest physical page
    std::vector<uint8_t> _code_map{};        // 64-byte code map for direct RAM
    std::unordered_map<uint32_t, std::array<uint64_t, kPage / 64u>> _page_bits{}; // exact 1-bit-per-byte immutable code map
    std::unordered_map<uint32_t, std::vector<Region*>> _page_regions{};         // regions touching each physical page
    std::deque<void (*)(JitState*)> _link_pool{};
    std::unordered_map<uint32_t, std::vector<void (**)(JitState*)>> _links_by_rip{};
    CodeArena _cold_arena{}, _hot_arena{};
    std::unique_ptr<CompileCache> _compile_cache;
};

} // namespace vrtl
