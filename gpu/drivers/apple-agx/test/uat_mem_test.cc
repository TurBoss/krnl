// Host test of the AGX UAT tables, handoff region and VM heaps against an independent table walker
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "drivers/apple-agx/test/fake_platform.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx;
using agx_fake::kPg;

namespace {

int g_checks = 0, g_failed = 0;
void check(bool ok, const char* what, unsigned long long a = 0, unsigned long long b = 0) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL %s (%#llx %#llx)\n", what, a, b);
    }
}

// Raw leaf bits from drm/asahi pgtable.rs:54-159: AP<<6 | memattr<<2 | AF | high<<52
struct ProtCase {
    const char* name;
    uat::Prot p;
    uint64_t bits;
};
const ProtCase kProts[] = {
    {"FW_MMIO_RW", uat::kFwMmioRw, 0x00C0000000000444ull},
    {"FW_MMIO_RO", uat::kFwMmioRo, 0x0080000000000444ull},
    {"FW_SHARED_RW", uat::kFwSharedRw, 0x00C0000000000448ull},
    {"FW_SHARED_RO", uat::kFwSharedRo, 0x0080000000000448ull},
    {"FW_PRIV_RW", uat::kFwPrivRw, 0x00C0000000000440ull},
    {"GPU_FW_SHARED_RW", uat::kGpuFwSharedRw, 0x00E0000000000408ull},
    {"GPU_FW_PRIV_RW", uat::kGpuFwPrivRw, 0x00E0000000000400ull},
    {"GPU_RO_FW_PRIV_RW", uat::kGpuRoFwPrivRw, 0x00E0000000000440ull},
    {"GPU_SHARED_RW", uat::kGpuSharedRw, 0x00C0000000000488ull},
    {"GPU_SHARED_RO", uat::kGpuSharedRo, 0x0080000000000488ull},
    {"GPU_SHARED_WO", uat::kGpuSharedWo, 0x00A0000000000488ull},
};

void test_prot_bits() {
    for (const auto& c : kProts) check(c.p.pte() == c.bits, c.name, c.p.pte(), c.bits);
}

void test_user_table() {
    agx_fake::Phys ph;
    Platform plat = agx_fake::platform(ph);
    TablePool pool;
    pool.init(plat);
    uat::PageTable pt;
    check(pt.init(pool.ops(), 0, true, 42), "user init");
    check(pt.ttb() && !(pt.ttb() & (kPg - 1)), "user root aligned", pt.ttb());
    check(pool.pages_in_use() == 1, "root only", pool.pages_in_use());

    // Scattered pages across a level 1 boundary (32 MiB per entry) and a level 2 one (64 GiB)
    const uint64_t vas[] = {kPg, 0x1FFC000ull, 0x2000000ull, 0x10'0000'0000ull - kPg, 0x10'0000'0000ull,
                            0x7F'FFFF'C000ull};
    const uint64_t pas[] = {0x8'0000'0000ull, 0x8'1234'4000ull, 0x8'0000'4000ull, 0x3FF'FFFF'C000ull,
                            0x9'0000'0000ull, 0xA'0000'0000ull};
    for (size_t i = 0; i < sizeof(vas) / 8; ++i) {
        const auto& pr = kProts[i % (sizeof(kProts) / sizeof(kProts[0]))];
        check(pt.map(vas[i], pas[i], kPg, pr.p), "map", vas[i]);
        auto w = agx_fake::walk(ph, pt.ttb(), vas[i] + 0x123, 42);
        check(w.ok && w.pa == pas[i] + 0x123, "walk pa", w.pa, pas[i]);
        check(w.pte == (pas[i] | pr.bits | 3 | (1ull << 11)), "leaf bits", w.pte, pas[i] | pr.bits);
        uint64_t pa = 0, pte = 0;
        check(pt.translate(vas[i] + 8, pa, &pte) && pa == pas[i] + 8 && pte == w.pte, "translate", pa);
    }
    check(!agx_fake::walk(ph, pt.ttb(), 2 * kPg, 42).ok, "neighbour");
    check(!agx_fake::walk(ph, pt.ttb(), 0x1FF8000ull, 42).ok, "neighbour 2");

    check(pt.map(0x4000'0000ull, 0x5'0000'0000ull, 5 * kPg, uat::kGpuSharedRw), "map range");
    for (int i = 0; i < 5; ++i) {
        auto w = agx_fake::walk(ph, pt.ttb(), 0x4000'0000ull + i * kPg, 42);
        check(w.ok && w.pa == 0x5'0000'0000ull + i * kPg, "range page", w.pa);
    }
    check(!agx_fake::walk(ph, pt.ttb(), 0x4000'0000ull + 5 * kPg, 42).ok, "range end");

    check(!pt.map(0x123, 0, kPg, uat::kGpuSharedRw), "unaligned va");
    check(!pt.map(0, 0x2000, kPg, uat::kGpuSharedRw), "unaligned pa");
    check(!pt.map(0, 0, 0, uat::kGpuSharedRw), "empty");

    // Output address limited to the chip's OAS
    check(pt.map(0x5000'0000ull, 0x400'0000'0000ull | 0x8000'0000ull, kPg, uat::kGpuSharedRw), "map oas");
    auto w = agx_fake::walk(ph, pt.ttb(), 0x5000'0000ull, 42);
    check(w.ok && w.pa == 0x8000'0000ull, "oas masked", w.pa);

    pt.unmap(0x4000'0000ull + kPg, 2 * kPg);
    check(agx_fake::walk(ph, pt.ttb(), 0x4000'0000ull, 42).ok, "unmap keeps head");
    check(!agx_fake::walk(ph, pt.ttb(), 0x4000'0000ull + kPg, 42).ok, "unmap 1");
    check(!agx_fake::walk(ph, pt.ttb(), 0x4000'0000ull + 2 * kPg, 42).ok, "unmap 2");
    check(agx_fake::walk(ph, pt.ttb(), 0x4000'0000ull + 3 * kPg, 42).ok, "unmap keeps tail");

    check(pool.pages_in_use() > 5, "tables allocated", pool.pages_in_use());
    pt.release();
    check(pool.pages_in_use() == 0, "release frees all tables", pool.pages_in_use());
}

void test_kernel_table() {
    agx_fake::Phys ph;
    Platform plat = agx_fake::platform(ph);
    TablePool pool;
    pool.init(plat);
    // Bootloader-owned root in reserved memory, with a level 1 table of its own for the kernel range
    std::vector<uint8_t> rootmem(3 * kPg);
    uint8_t* root = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(rootmem.data()) + kPg - 1) & ~(kPg - 1));
    uint8_t* l1 = root + kPg;
    std::memset(root, 0, 2 * kPg);
    const uint64_t root_pa = 0x8'7000'0000ull, l1_pa = root_pa + kPg;
    const uint64_t l1e = l1_pa | 3;
    std::memcpy(root + 2 * 8, &l1e, 8);
    ph.page[root_pa] = root;
    ph.page[l1_pa] = l1;
    ph.in_buf[root_pa] = ph.in_buf[l1_pa] = true;
    check(pool.adopt(root_pa, root) && pool.adopt(l1_pa, l1), "adopt");
    uat::PageTable kpt;
    check(kpt.init(pool.ops(), root_pa, false, 40), "kernel init");
    check(kpt.ttb() == root_pa, "kernel root");
    check(kpt.map(iova::kPriv, 0x8'0000'8000ull, kPg, uat::kFwPrivRw), "map priv");
    check(kpt.map(iova::kMmio + 0x4000, 0x2'04d0'0000ull, kPg, uat::kFwMmioRw), "map mmio");
    auto w = agx_fake::walk(ph, root_pa, iova::kPriv);
    check(w.ok && w.pa == 0x8'0000'8000ull, "kernel walk", w.pa);
    check(w.pte == (0x8'0000'8000ull | 0x00C0000000000440ull | 3), "kernel leaf global", w.pte);
    uint64_t top, mid;
    std::memcpy(&top, root + ((iova::kPriv >> 36) & 7) * 8, 8);
    check(top == l1e, "kernel top entry kept", top);
    std::memcpy(&mid, l1, 8);
    check((mid & 3) == 3, "bootloader level 1 table used", mid);
    w = agx_fake::walk(ph, root_pa, iova::kMmio + 0x4000);
    check(w.ok && w.pa == 0x2'04d0'0000ull, "mmio walk", w.pa);
    const uint32_t used = pool.pages_in_use();
    kpt.release();
    check(used == 2 && pool.pages_in_use() == used, "kernel release keeps tables", used, pool.pages_in_use());
    uint64_t pa = 0;
    check(!kpt.translate(iova::kPriv, pa), "kernel released");
    // Adopted pages are never handed out
    uat::PageTable other;
    check(other.init(pool.ops(), 0, true, 40) && other.ttb() != root_pa, "adopted page not allocated", other.ttb());
    other.release();
    check(pool.adopt(root_pa, root), "adopt again");
    pool.release();
    ph.page.erase(root_pa);
    ph.page.erase(l1_pa);
}

void test_heap() {
    agx_fake::Phys ph;
    Platform plat = agx_fake::platform(ph);
    TablePool pool;
    pool.init(plat);
    uat::PageTable pt;
    check(pt.init(pool.ops(), 0, true, 40), "heap pt");
    Heap h;
    check(h.init(plat, pt, 3, 0x1'0000'0000ull, 0x1'0100'0000ull, uat::kGpuSharedRw, false, 64 * 1024), "heap init");
    std::vector<std::pair<uint64_t, uint8_t*>> objs;
    for (uint32_t i = 0; i < 40; ++i) {
        uint8_t* cpu = nullptr;
        uint64_t va = 0;
        const uint32_t align = 1u << (8 + i % 7);
        const uint64_t bytes = 100 + i * 333;
        check(h.alloc(bytes, align, cpu, va), "heap alloc", i);
        check(!(va & (align - 1)), "heap align", va, align);
        check(h.contains(va) && va + bytes <= 0x1'0100'0000ull, "heap range", va);
        bool zero = true;
        for (uint64_t b = 0; b < bytes; ++b) zero &= cpu[b] == 0;
        check(zero, "heap zeroed", i);
        for (uint64_t b = 0; b < bytes; ++b) cpu[b] = static_cast<uint8_t>(i + b);
        bool same = true;
        for (uint64_t b = 0; b < bytes; b += 97) {
            auto w = agx_fake::walk(ph, pt.ttb(), va + b);
            same &= w.ok && ph.at(w.pa) == cpu + b;
        }
        check(same, "heap cpu view matches gpu mapping", va);
        check(h.cpu(va, bytes) == cpu, "heap cpu lookup", va);
        objs.push_back({va, cpu});
    }
    bool overlap = false;
    for (size_t i = 0; i < objs.size(); ++i)
        for (size_t j = i + 1; j < objs.size(); ++j) {
            const uint64_t ai = objs[i].first, bi = ai + 100 + i * 333;
            const uint64_t aj = objs[j].first, bj = aj + 100 + j * 333;
            overlap |= ai < bj && aj < bi;
        }
    check(!overlap, "heap disjoint");
    check(h.mapped_bytes() >= 64 * 1024, "heap grew", h.mapped_bytes());

    const uint64_t va5 = objs[5].first;
    h.free(va5, 100 + 5 * 333);
    uint8_t* cpu = nullptr;
    uint64_t va = 0;
    check(h.alloc(100 + 5 * 333, 1u << (8 + 5 % 7), cpu, va) && va == va5, "heap reuse", va, va5);
    check(cpu[0] == 0, "heap reuse zeroed");

    check(h.alloc(200 * 1024, 16384, cpu, va), "heap big");
    auto w0 = agx_fake::walk(ph, pt.ttb(), va), w1 = agx_fake::walk(ph, pt.ttb(), va + 200 * 1024 - 1);
    check(w0.ok && w1.ok && ph.at(w1.pa) == cpu + 200 * 1024 - 1, "heap big mapped");

    check(!h.alloc(32ull << 20, 16384, cpu, va), "heap exhausted");
    check(!h.alloc(64, 3, cpu, va), "heap bad align");

    const uint64_t live = ph.live_pages;
    const uint32_t tl = ph.tlbi_calls;
    h.release();
    check(ph.tlbi_calls > tl, "heap release tlbi");
    check(ph.tlbi_log.back().first == 3, "heap release asid", ph.tlbi_log.back().first);
    check(!agx_fake::walk(ph, pt.ttb(), va5).ok, "heap release unmapped");
    check(ph.live_pages < live, "heap release frees", ph.live_pages, live);

    Heap h2;
    check(h2.init(plat, pt, 3, 0x2'0000'0000ull, 0x2'0100'0000ull, uat::kGpuSharedRw, false), "heap2 init");
    ph.fail_after = ph.allocs;
    check(!h2.alloc(64, 256, cpu, va), "heap dma failure");
    ph.fail_after = ~0ull;
    check(h2.mapped_bytes() == 0, "heap failure unmapped");
    h2.release();
    pt.release();
    pool.release();
    check(ph.live_pages == 0, "all pages returned", ph.live_pages);
}

// Firmware side of the handoff region, offsets from mmu.rs:168-183
void test_handoff() {
    std::vector<uint64_t> mem(1608 / 8 + 1, 0xFFFFFFFFFFFFFFFFull);
    auto* p = reinterpret_cast<uint8_t*>(mem.data());
    p[17] = 0; // firmware not holding the lock
    std::memset(p + 20, 0, 4);
    uat::Handoff ho(p);
    int polls = 0;
    check(!ho.init(3, [&] { ++polls; }), "handoff timeout");
    check(polls == 3, "handoff polls", polls);
    uint64_t magic;
    std::memcpy(&magic, p + 0, 8);
    check(magic == 0x4b1d000000000002ull, "handoff magic_ap", magic);
    uint32_t cur;
    std::memcpy(&cur, p + 24, 4);
    check(cur == 0, "handoff cur_slot cleared");
    uint64_t unk3;
    std::memcpy(&unk3, p + 1600, 8);
    check(unk3 == 0, "handoff unk3 cleared");
    check(p[16] == 0, "handoff lock released");

    polls = 0;
    std::memset(p + 20, 0, 4);
    check(ho.init(5, [&] {
        if (++polls == 2) std::memcpy(p + 8, &magic, 8);
        std::memset(p + 20, 0, 4); // firmware passes the turn back
    }), "handoff up");
    check(polls == 2, "handoff up polls", polls);
    bool flush_zero = true;
    for (uint32_t i = 0; i < 65 * 3; ++i) {
        uint64_t v;
        std::memcpy(&v, p + 32 + i * 8, 8);
        flush_zero &= v == 0;
    }
    check(flush_zero, "handoff flush cleared");
    check(p[1592] == 0xFF, "handoff unk2 untouched", p[1592]);

    ho.lock();
    check(p[16] == 1, "handoff lock_ap");
    ho.unlock();
    uint32_t turn;
    std::memcpy(&turn, p + 20, 4);
    check(p[16] == 0 && turn == 1, "handoff unlock", p[16], turn);

    cur = 7;
    std::memcpy(p + 24, &cur, 4);
    check(ho.current_slot() == 7, "handoff current slot");
    cur = 0xFFFFFFFFu;
    std::memcpy(p + 24, &cur, 4);
    check(ho.current_slot() == -1, "handoff no slot");

    ho.begin_flush(64, 0xffffffa012340000ull, 0x8000);
    uint64_t st, ad, sz;
    std::memcpy(&st, p + 32 + 64 * 24, 8);
    std::memcpy(&ad, p + 32 + 64 * 24 + 8, 8);
    std::memcpy(&sz, p + 32 + 64 * 24 + 16, 8);
    check(st == 1 && ad == 0xffffffa012340000ull && sz == 0x8000, "handoff begin flush", st, ad);
    st = 2;
    std::memcpy(p + 32 + 64 * 24, &st, 8);
    check(ho.flush_state(64) == 2, "handoff flush done");
    ho.end_flush(64);
    std::memcpy(&st, p + 32 + 64 * 24, 8);
    check(st == 0, "handoff end flush");

    // TTB slots: 16 bytes per slot, valid bit and ASID from bit 48
    std::vector<uint8_t> ttbs(uat::kTtbsBytes, 0xCC);
    uat::write_slot(ttbs.data(), 5, uat::ttb_slot_value(0x8'1234'4000ull, 5), 0);
    uint64_t t0, t1;
    std::memcpy(&t0, ttbs.data() + 80, 8);
    std::memcpy(&t1, ttbs.data() + 88, 8);
    check(t0 == (0x8'1234'4000ull | 1 | (5ull << 48)) && t1 == 0, "ttb slot", t0, t1);
    check(uat::read_slot(ttbs.data(), 5, 0) == t0, "ttb read");
    check(ttbs[79] == 0xCC && ttbs[96] == 0xCC, "ttb neighbours");
    check(uat::ttb_slot_value(0, 9) == 0, "ttb empty");
}

} // namespace

int main() {
    test_prot_bits();
    test_user_table();
    test_kernel_table();
    test_heap();
    test_handoff();
    std::printf("uat_mem: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
