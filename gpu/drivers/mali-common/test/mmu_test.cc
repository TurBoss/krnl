// Host test of the Mali page table builder against an independent table walk, and of the lock region encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "fake-kernel.h"
#include "drivers/mali-common/mmu.h"

#include <map>
#include <random>

namespace mc = fb::mali_common;

namespace {

struct Pool {
    std::map<uint64_t, uint8_t*> pages; // bus address to memory, as the GPU would see it
    uint64_t next_bus = 0x100000000ull;
    size_t budget = ~size_t(0), released = 0;

    static bool alloc(void* ctx, mc::TablePage& out) {
        auto& p = *static_cast<Pool*>(ctx);
        if (!p.budget) return false;
        --p.budget;
        auto* m = static_cast<uint8_t*>(aligned_alloc(4096, 4096));
        memset(m, 0, 4096);
        out = {reinterpret_cast<uint64_t*>(m), p.next_bus};
        p.pages[p.next_bus] = m;
        p.next_bus += 0x3000u; // not contiguous, so that walking by bus address is checked
        return true;
    }
    static void release(void* ctx, const mc::TablePage& page) {
        auto& p = *static_cast<Pool*>(ctx);
        auto it = p.pages.find(page.bus);
        if (it == p.pages.end() || reinterpret_cast<uint64_t*>(it->second) != page.cpu) abort();
        free(it->second);
        p.pages.erase(it);
        ++p.released;
    }

    // Little-endian descriptor at the bus address
    uint64_t read(uint64_t bus) const {
        auto it = pages.find(bus & ~0xFFFull);
        if (it == pages.end()) return 0;
        return abi::rd_le64(it->second + (bus & 0xFF8u));
    }

    // The GPU's walk through four levels
    uint64_t walk(uint64_t root, uint64_t va) const {
        uint64_t table = root;
        for (uint32_t level = 0; level < 4; ++level) {
            const uint64_t e = read(table + ((va >> (39 - 9 * level)) & 0x1FFu) * 8u);
            if ((e & 3u) != 3u) return 0;
            if (level == 3) return e;
            table = e & mc::kPteAddrMask;
        }
        return 0;
    }
};

constexpr uint64_t kAttrs = mc::kPteAccess | mc::kPteShInner | mc::kPteUnpriv | mc::pte_attr_index(1);

void four_levels() {
    Pool pool;
    mc::PageTable pt;
    CHECK(pt.init(Pool::alloc, Pool::release, &pool));
    CHECK(pt.table_pages() == 1 && pool.pages.count(pt.root_bus()));
    // 3 MiB across a 1 GiB and a 2 MiB boundary
    const uint64_t va = 0x3FF00000ull, pa = 0x80000000ull;
    CHECK(pt.map(va, pa, 3u << 20, kAttrs));
    CHECK(pt.table_pages() == 1 + 1 + 2 + 2); // root, one level 1, two level 2 and two level 3 tables
    bool ok = true;
    for (uint64_t off = 0; off < (3u << 20); off += 4096)
        ok &= pool.walk(pt.root_bus(), va + off) == ((pa + off) | kAttrs | 3u);
    CHECK(ok);
    CHECK(pool.walk(pt.root_bus(), va - 4096) == 0 && pool.walk(pt.root_bus(), va + (3u << 20)) == 0);

    // The last page below 2^48, and refused ranges
    const uint64_t top = (1ull << 48) - 4096u;
    CHECK(pt.map(top, 0x7000, 4096, kAttrs));
    CHECK(pool.walk(pt.root_bus(), top) == (0x7000u | kAttrs | 3u));
    CHECK(!pt.map(top, 0x7000, 8192, kAttrs));
    CHECK(!pt.map(1ull << 48, pa, 4096, kAttrs));
    CHECK(!pt.map(va + 0x800, pa, 4096, kAttrs));
    CHECK(!pt.map(va, pa + 0x800, 4096, kAttrs));

    const size_t n = pt.table_pages();
    pt.destroy();
    CHECK(pool.released == n && pool.pages.empty());
}

void pages_and_unmap() {
    Pool pool;
    mc::PageTable pt;
    CHECK(pt.init(Pool::alloc, Pool::release, &pool));
    const uint64_t va = 0x7FFFFFC000ull; // over a 512 GiB boundary
    const uint64_t list[8] = {0x5000, 0x123456000ull, 0xFFFFF000ull, 0x7000, 0x1000, 0x2000, 0xABC000, 0x3000};
    constexpr uint64_t ro = kAttrs | mc::kPteReadOnly | mc::kPteNoExec;
    CHECK(pt.map_pages(va, list, 8, ro));
    bool ok = true;
    for (unsigned i = 0; i < 8; ++i) ok &= pool.walk(pt.root_bus(), va + i * 4096u) == (list[i] | ro | 3u);
    CHECK(ok && pt.table_pages() == 7);
    const uint64_t odd[1] = {0x1234};
    CHECK(!pt.map_pages(0, odd, 1, kAttrs));
    CHECK(!pt.map_pages((1ull << 48) - 4096u, list, 2, kAttrs));
    pt.unmap(va + 4096, 8192);
    CHECK(pool.walk(pt.root_bus(), va + 4096) == 0 && pool.walk(pt.root_bus(), va + 8192) == 0);
    CHECK(pool.walk(pt.root_bus(), va) != 0 && pool.walk(pt.root_bus(), va + 12288) != 0);
    pt.unmap(0x100000000000ull, 4096); // nothing mapped there
}

void lock_regions() {
    CHECK(mc::lock_region(0x1000, 0x1000) == 14);                      // 32 KiB at 0
    CHECK(mc::lock_region(0x12345000, 0x10000) == (0x12340000ull | 16)); // 128 KiB block
    CHECK(mc::lock_region(0, 0) == 0);
    std::mt19937_64 rng(7);
    bool ok = true;
    for (unsigned i = 0; i < 20000; ++i) {
        const uint64_t start = rng() & 0xFFFFFFFFF000ull;
        const uint64_t bytes = (1 + (rng() % (1u << (rng() % 30)))) * 4096u;
        if (start + bytes > (1ull << 48)) continue;
        const uint64_t v = mc::lock_region(start, bytes);
        const uint32_t log2 = uint32_t(v & 0x3F) + 1;
        const uint64_t base = v & ~0x3Full, size = 1ull << log2;
        ok &= log2 >= 15 && (base & (size - 1)) == 0 && base <= start && start + bytes <= base + size;
        if (log2 > 15) { // the aligned half cannot hold the range
            const uint64_t half = size / 2, hb = start & ~(half - 1);
            ok &= start + bytes > hb + half;
        }
    }
    CHECK(ok);
}

void out_of_tables() {
    Pool pool;
    pool.budget = 4;
    mc::PageTable pt;
    CHECK(pt.init(Pool::alloc, Pool::release, &pool));
    CHECK(pt.map(0, 0, 2u << 20, kAttrs));    // root and three levels below
    CHECK(!pt.map(2u << 20, 0, 4096, kAttrs)); // a fourth table page is needed
    CHECK(pool.walk(pt.root_bus(), 0x1000) != 0);
    pt.destroy();
    CHECK(pool.pages.empty());
}

} // namespace

int main() {
    four_levels();
    pages_and_unmap();
    lock_regions();
    out_of_tables();
    return fake::result("mali-common mmu");
}
