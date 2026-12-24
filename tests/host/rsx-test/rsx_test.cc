// PS3 RSX channel on simulated dma_control, reports and ring memory: push words, the wrap jump to the ring's IO address,
// fences on the reference and the M2MF notifier, copy limits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <vector>

#include "drivers/sony-rsx/chan.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace {

using namespace fb::rsx;
namespace nv04 = fb::nv04;

uint32_t g_checks = 0, g_failed = 0;

void expect(const char* what, uint64_t got, uint64_t want) {
    ++g_checks;
    if (got == want) return;
    ++g_failed;
    std::printf("FAIL %s: 0x%llx, expected 0x%llx\n", what, static_cast<unsigned long long>(got), static_cast<unsigned long long>(want));
}

struct Sim {
    std::vector<uint8_t> dma = std::vector<uint8_t>(4096), rep = std::vector<uint8_t>(0x2000);
    std::vector<uint32_t> ring = std::vector<uint32_t>(kRingBytes / 4);
    RsxDev d;
    Sim() {
        d.dma_control = dma.data(), d.reports = rep.data(), d.ring_cpu = ring.data();
        d.ring_gpu = abi::kRsxIoBase, d.ring_dw = kRingBytes / 4;
        d.base.vram_bytes = 64u << 20;
        d.put = d.cur = nv04::kPushSkips;
        gpu_idle();
    }
    uint32_t word(uint32_t i) const { return abi::be32_to_cpu(ring[i]); }
    uint32_t reg(uint32_t off) const { return rd_be32(dma.data(), off); }
    void gpu_idle() { wr_be32(dma.data(), kFifoGet, reg(kFifoPut) ? reg(kFifoPut) : d.ring_gpu + d.put * 4); }
};

void test_push() {
    Sim s;
    expect("jump target is the ring's IO address", nv04::ring_start(&s.d), abi::kRsxIoBase);
    nv04::push1(&s.d, kSubcSw, nv04::kMthdObject, kHandleSwDriver);
    expect("header big-endian", s.word(8), nv04::push_hdr(0, 0, 1));
    expect("data", s.word(9), kHandleSwDriver);
    expect("no PUT before the kick", s.reg(kFifoPut), 0);
    nv04::push_kick(&s.d);
    expect("PUT is an IO address", s.reg(kFifoPut), abi::kRsxIoBase + 10 * 4);
    s.gpu_idle();
    expect("GET in ring words", ring_get(&s.d), 10);
    wr_be32(s.dma.data(), kFifoGet, 0x01000000); // inside a CALLed buffer
    expect("GET outside the ring keeps the last", ring_get(&s.d), 10);
}

void test_wrap() {
    Sim s;
    const uint32_t end = s.d.ring_dw - 1;
    s.d.cur = s.d.put = end - 2;
    wr_be32(s.dma.data(), kFifoPut, s.d.ring_gpu + s.d.put * 4);
    s.gpu_idle();
    const uint32_t v[4] = {1, 2, 3, 4};
    nv04::push(&s.d, kSubcXfer, kM2mfOffsetIn, v, 4);
    expect("jump back to the ring start", s.word(end - 2), nv04::kPushJump | abi::kRsxIoBase);
    expect("PUT at the skip words", s.reg(kFifoPut), abi::kRsxIoBase + nv04::kPushSkips * 4);
    expect("method after the skips", s.word(nv04::kPushSkips), nv04::push_hdr(kSubcXfer, kM2mfOffsetIn, 4));
    expect("not dead", s.d.dead, 0);
}

void test_fence() {
    Sim s;
    const uint32_t seq = fence_emit(s.d);
    expect("first fence", seq, 1);
    expect("notifier armed", rd_be32(notifier(s.d, 1), 12), ~0u);
    expect("not passed before REF", fence_passed(s.d, seq), 0);
    wr_be32(s.dma.data(), kFifoRef, seq);
    expect("not passed before the notifier", fence_passed(s.d, seq), 0);
    wr_be32(notifier(s.d, 1), 12, 0);
    expect("passed", fence_passed(s.d, seq), 1);
    expect("done recorded", s.d.fence_done, seq);
    wr_be32(notifier(s.d, 1), 12, ~0u);
    expect("an older token stays passed", fence_passed(s.d, seq), 1);

    // the counter wraps: tokens compare by distance
    Sim w;
    w.d.fence_seq = w.d.fence_done = 0xfffffffe;
    wr_be32(w.dma.data(), kFifoRef, 0xfffffffe);
    const uint32_t a = fence_emit(w.d);
    w.gpu_idle();
    const uint32_t b = fence_emit(w.d);
    expect("wrapped token", b, 0);
    wr_be32(w.dma.data(), kFifoRef, 0);
    wr_be32(notifier(w.d, a % kNotifyCount), 12, 0), wr_be32(notifier(w.d, b % kNotifyCount), 12, 0);
    expect("wrapped passed", fence_passed(w.d, b), 1);
    expect("before the wrap passed", fence_passed(w.d, a), 1);
}

void test_copy() {
    Sim s;
    const fb::Area src{0, 4096, 0, 0}, dst{32u << 20, 4096, 0, 0};
    expect("copy", m2mf_copy(s.d, dst, src, 1024, 3000, 4), 1);
    uint32_t methods = 0;
    for (uint32_t i = nv04::kPushSkips; i < s.d.cur; ++i)
        if (s.word(i) == nv04::push_hdr(kSubcXfer, kM2mfOffsetIn, 8)) {
            ++methods;
            expect("line length", s.word(i + 5), 4096);
            expect("format", s.word(i + 7), 0x101);
        }
    expect("3000 lines in two parts", methods, 2);
    expect("overlap refused", m2mf_copy(s.d, fb::Area{4096, 4096, 0, 0}, src, 16, 16, 4), 0);
    expect("pitch refused", m2mf_copy(s.d, fb::Area{1u << 20, 0x8000, 0, 0}, src, 16, 16, 4), 0);
    expect("line past pitch refused", m2mf_copy(s.d, dst, fb::Area{0, 64, 0, 0}, 32, 2, 4), 0);
    expect("past memory refused", m2mf_copy(s.d, fb::Area{(64u << 20) - 4096, 4096, 0, 0}, src, 1024, 2, 4), 0);
}

} // namespace

int main() {
    test_push();
    test_wrap();
    test_fence();
    test_copy();
    std::printf("%s: %u checks, %u failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
