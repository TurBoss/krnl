// vrtl: translates hot code of the guest to RIR for rivr's native JIT
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "jit_state.h"
#include "x86_decode.h"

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
    uint8_t direct = 0;          // non-paged direct_ram fast path available
    bool operator==(const JitShape&) const = default;
};

// Code reached from one address by direct branches
struct Region {
    Region();
    ~Region();
    void drop(); // the translation

    struct Chunk { // code that must not have changed, within a page
        uint32_t va, at, bytes;
        const uint8_t* host;
    };
    struct Field { // of patched instructions
        uint32_t va;
        uint8_t bytes;
        int64_t* value;
        const uint8_t* host;
    };

    uint32_t rip = 0, base = 0, last = 0; // the entry, of the code segment, and the highest address used in it
    JitShape shape{};
    std::vector<JitInsn> insns{};
    std::vector<JitBlock> blocks{};
    std::vector<Chunk> chunks{};
    std::vector<uint8_t> bytes{};
    std::vector<Field> fields{};
    std::unique_ptr<JitImage> image;
    void (*code)(JitState*) = nullptr;
    uint32_t changed = 0, wait = 0; // how often its code has, and the requests until it is translated again
    uint64_t verified_gen = 0;
};

enum class Flow { kPlain, kBranch, kJump, kLeave, kStop };
Flow flow(const Insn& in); // kStop: not for translated code
uint32_t branch_target(const Insn& in, uint32_t rip);

// Sets the region's code; false if it cannot be compiled.
bool compile(Region& r);

class Jit {
public:
    static constexpr int32_t kBudget = 1024, kSoftBudget = 65536;
    static constexpr uint32_t kCodeGranuleShift = 4; // 16-byte granularity in code_map

    explicit Jit(Interpreter& interpreter) : _i(interpreter) {}

    int32_t budget() const;
    const uint8_t* code_map();

    // The region at RIP, if there is one that is translated for the present shape
    Region* find(uint32_t va);
    Region* translate(uint32_t va);
    // Checks its code and prepares the state.
    bool enter(Region& r);

    void patched(uint32_t va) {
        if (_patched.size() < kMaxPatched) _patched.insert(va);
    }
    void invalidate_code() { ++_code_gen; }
    void clear();
    bool code_page(uint64_t gpa) const { return gpa / kPage < _code_pages.size() && _code_pages[gpa / kPage]; }
    struct Counts {
        uint32_t translated = 0, failed = 0;
        uint64_t entered = 0;
    };
    const Counts& counts() const { return _counts; }
    // Whether the running region has code there
    static bool overlaps(const Region& r, const uint8_t* host, uint32_t bytes);

private:
    static constexpr uint32_t kPage = 1u << JitState::kPageShift, kRegionInsns = 256, kCacheSize = 256;
    static constexpr size_t kMaxRegions = 1024, kMaxPatched = 2048;

    struct Key {
        uint32_t va, base;
        JitShape shape;
        bool operator==(const Key&) const = default;
    };
    struct Hash {
        size_t operator()(const Key& k) const;
    };
    struct CacheEntry {
        Key key{};
        Region* region = nullptr;
        uint64_t gen = 0;
    };

    static uint32_t cache_index(const Key& k) { return ((k.va - k.base) ^ (k.base >> 4)) & (kCacheSize - 1u); }
    Key key(uint32_t va) const;
    bool explore(Region& r);
    void connect(Region& r, const std::unordered_map<uint32_t, uint32_t>& at);
    void keep_code(Region& r);
    void mark_code_page(uint64_t gpa);
    void mark_code_range(uint64_t gpa, uint32_t bytes);
    void changed(Region& r);

    Interpreter& _i;
    Counts _counts{};
    uint64_t _code_gen = 1;
    CacheEntry _cache[kCacheSize]{};
    std::unordered_map<Key, std::unique_ptr<Region>, Hash> _regions{};
    std::unordered_set<uint32_t> _patched{}; // addresses of such instructions
    std::vector<uint8_t> _code_pages{};      // by guest physical page
    std::vector<uint8_t> _code_map{};        // 16-byte code map for [0, Vga::kWindow)
};

} // namespace vrtl
