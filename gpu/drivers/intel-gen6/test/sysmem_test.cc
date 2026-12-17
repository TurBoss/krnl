// Host test of the Gen6 to Gen7.5 GTT: BOs in system memory behind a full pool
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-gen6/gen6.h"

#include <random>
#include <set>
#include <stdio.h>
#include <stdlib.h>

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
}

namespace fb::gen6 {
bool Device::wake() const { return power.awake = true; }
void Device::fifo_wait() const {}
bool display_used(const Device&, gpu::Vec<GttRange>&) { return true; }
}
namespace fb::intel {
void Io::log(const char*, uint64_t, const char*, uint64_t) const {}
bool Io::fail(const char*) { return false; }
}

namespace {

using namespace fb;
using namespace fb::gen6;
using xe::Card;
using xe::g_card;

constexpr uint64_t kGtt = 2ull << 30, kAperture = 256ull << 20, kMiB = 1ull << 20;
constexpr uint32_t kScratch = 0xabc001;

#define CHECK(c) do { if (!(c)) ++g_card.errors, printf("%s:%d: %s\n", __FILE__, __LINE__, #c); } while (0)

uint32_t entry(uint64_t gtt) { return g_card.regs[(Card::kPteBase + gtt / kPage * 4) / 4]; }
uint64_t entry_addr(const Device& d, uint64_t gtt) {
    const uint32_t v = entry(gtt);
    return (v & ~0xfffu) | static_cast<uint64_t>(v & (d.hsw() ? 0x7f0u : 0xff0u)) << 28;
}

struct Bo { uint64_t off, size; uint8_t* cpu; bool shared; std::vector<uint64_t> bus; };

struct Rig {
    Device d;
    Engine rcs, bcs;
    std::vector<Bo> bos;

    Rig(const Chip& chip, uint64_t limit) {
        g_card = Card{};
        d.chip = &chip, d.pte_base = Card::kPteBase, d.gtt_size = kGtt, d.scratch_pte = kScratch;
        d.power.awake = true, d.vram_bytes = kAperture - kMiB, d.sys_limit = limit;
        d.rcs = &rcs, d.bcs = &bcs;
        for (uint64_t a = 0; a < kGtt; a += kPage) g_card.regs[(Card::kPteBase + a / kPage * 4) / 4] = kScratch;
        CHECK(d.gtt_heap.init(kAperture, kGtt - kAperture - kPage));
        sys_hooks(d);
    }
    ~Rig() { d.gtt_heap.reset(); }

    bool take(uint64_t size) {
        Bo b{0, size, nullptr, false, {}};
        const uint64_t used = d.sys_used, held = g_card.held;
        rcs.stale_tlb = bcs.stale_tlb = false;
        if (!d.hw_sys_take(&d, size, b.off, b.cpu)) {
            CHECK(d.sys_used == used && g_card.held == held);
            return false;
        }
        b.size = (size + kPage - 1) / kPage * kPage;
        b.bus = g_card.pages.rbegin()->second.bus;
        CHECK(!g_card.stale && rcs.stale_tlb && bcs.stale_tlb && d.sys_used == used + b.size);
        return add(b);
    }
    bool share(uint32_t pages) {
        Bo b{0, uint64_t{pages} * kPage, reinterpret_cast<uint8_t*>(0x1000), true, {}};
        for (uint32_t i = 0; i < pages; ++i) b.bus.push_back(0x7000000000ull + i * 2ull * kPage);
        return d.hw_sys_map(&d, b.bus.data(), pages, kPage, b.cpu, b.off) && add(b);
    }
    bool add(const Bo& b) {
        CHECK(b.off >= d.vram_bytes && d.pool + b.off + b.size <= kGtt);
        for (const Bo& o : bos) CHECK(b.off >= o.off + o.size || o.off >= b.off + b.size);
        bos.push_back(b);
        check(b);
        return true;
    }
    void check(const Bo& b) {
        for (uint64_t i = 0; i < b.size; i += kPage) {
            if (entry_addr(d, d.pool + b.off + i) == b.bus[i / kPage] && (entry(d.pool + b.off + i) & 0xf) == 5) continue;
            CHECK(!"entry of a page");
            break;
        }
        CHECK(pool_has(d, b.off, b.size) && !pool_has(d, b.off, b.size + 1) && pool_has(d, b.off + b.size - 1, 1));
        CHECK(pool_cpu(d, b.off + b.size - 1) == b.cpu + b.size - 1);
    }
    void give(size_t i) {
        const Bo b = bos[i];
        bos.erase(bos.begin() + static_cast<long>(i));
        (b.shared ? d.hw_sys_unmap : d.hw_sys_give)(&d, b.off);
        CHECK(!pool_has(d, b.off, 1) && entry(d.pool + b.off) == kScratch && entry(d.pool + b.off + b.size - kPage) == kScratch);
    }
    // Nothing is left: all pages are back, and the addresses are one range again
    void empty() {
        while (bos.size()) give(bos.size() - 1);
        CHECK(!d.sys_used && !g_card.held && g_card.pages.empty() && !d.sys_maps.size());
        const uint64_t all = d.gtt_heap.alloc(kGtt - kAperture - kPage, kPage);
        CHECK(all == kAperture);
        if (all) d.gtt_heap.release(all, kGtt - kAperture - kPage);
    }
};

void random_sizes(const Chip& chip) {
    Rig r(chip, 1344 * kMiB);
    std::mt19937 rnd(1);
    uint32_t taken = 0, refused = 0;
    for (int i = 0; i < 3000; ++i) {
        if (r.bos.size() && rnd() % 5 < 2) r.give(rnd() % r.bos.size());
        else if (rnd() % 8 == 0) (void)r.share(1 + rnd() % 2000);
        else if (r.take(1 + (uint64_t{rnd()} << 4 >> rnd() % 24) % (256 * kMiB))) ++taken;
        else ++refused;
    }
    for (const Bo& b : r.bos) r.check(b);
    CHECK(taken > 500 && refused > 50);
    r.empty();
    printf("%s: %u taken, %u refused\n", chip.name, taken, refused);
}

void budget(const Chip& chip) {
    Rig r(chip, 100 * kMiB);
    CHECK(!r.take(0) && !r.take(101 * kMiB) && !r.take(~0ull) && r.take(60 * kMiB) && !r.take(41 * kMiB) && r.take(40 * kMiB));
    CHECK(!r.take(1));
    r.give(0);
    CHECK(r.take(60 * kMiB));
    g_card.most = g_card.held + 1; // the system runs out before the budget
    r.give(0);
    CHECK(!r.take(41 * kMiB) && r.take(8));
    r.empty();
}

void addresses(const Chip& chip) {
    Rig r(chip, ~0ull);
    while (r.take(64 * kMiB)) {}
    CHECK(r.bos.size() == 27 && !r.take(64 * kMiB));
    while (r.take(kMiB)) {}
    while (r.take(kPage)) {}
    CHECK(!r.take(1) && r.d.sys_used == kGtt - kAperture - kPage);
    r.give(3);
    CHECK(r.take(64 * kMiB) && !r.take(1));
    r.empty();
}

void fragments(const Chip& chip) {
    Rig r(chip, ~0ull);
    while (r.take(kMiB)) {}
    for (size_t i = 0; i < r.bos.size(); ++i) r.give(i); // every second one
    CHECK(r.d.sys_used < kGtt / 2 && !r.take(2 * kMiB) && r.take(kMiB));
    r.give(5);
    CHECK(r.take(3 * kMiB)); // neighbours join
    r.empty();
}

} // namespace

void xe::Sys::dma_free(uint32_t handle) const {
    const auto it = g_card.pages.find(handle);
    CHECK(it != g_card.pages.end() && !g_card.stale);
    if (it == g_card.pages.end()) return;
    munmap(it->second.cpu, it->second.bus.size() * Card::kPage);
    g_card.held -= it->second.bus.size();
    g_card.pages.erase(it);
}

int main() {
    uint32_t errors = 0;
    for (const Chip& c : {Chip{0x0116, 60, 2, "Sandy Bridge"}, Chip{0x0a26, 75, 3, "Haswell"}})
        for (auto* test : {random_sizes, budget, addresses, fragments}) test(c), errors += g_card.errors;
    printf("%s, %u errors\n", errors ? "FAIL" : "PASS", errors);
    return errors != 0;
}
