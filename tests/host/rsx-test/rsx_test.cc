// PS3 RSX channel on simulated dma_control, reports and ring memory: push words, the wrap jump to the ring's IO address,
// fences on the reference and the M2MF notifier, copy limits, the register recovery, system memory in the XDR pool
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
    std::vector<uint32_t> ring = std::vector<uint32_t>((1u << 20) / 4); // the XDR pool: ring, then system memory
    RsxDev d;
    Sim() {
        d.dma_control = dma.data(), d.reports = rep.data(), d.ring_cpu = ring.data();
        d.xdr = reinterpret_cast<uint8_t*>(ring.data()), d.xdr_size = ring.size() * 4, d.vram_size = 64u << 20;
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

void test_regs() {
    Sim s;
    std::vector<uint8_t> gr(0x1000), fifo(0x2000), bus(0x1000);
    s.d.regs[kRegsPgraph] = gr.data(), s.d.regs[kRegsPfifo] = fifo.data(), s.d.regs[kRegsPbus] = bus.data();
    s.d.hw_channel = 3;
    s.d.intr_en[kRegsPgraph] = 0xffffffff, s.d.intr_en[kRegsPfifo] = 0x017d1111, s.d.intr_en[kRegsPbus] = 0xfffbffef;
    regs_chan_enable(s.d);
    expect("DMA mode bit of our channel", rd_be32(fifo.data(), kPfifoDmaMode), 1u << 3);
    wr_be32(fifo.data(), kPfifoCache1Push0, 1), wr_be32(fifo.data(), kPfifoCache1Pull0, 1);
    expect("running FIFO needs no continue", fifo_unstall(s.d), 0);

    // a dead channel's methods left in CACHE1 are skipped, a latched IOIF error stays masked
    s.d.dead = true;
    wr_be32(fifo.data(), kPfifoCache1Push1, 5);
    wr_be32(fifo.data(), kPfifoCache1Put, 0x40), wr_be32(fifo.data(), kPfifoCache1Get, 0x10);
    wr_be32(bus.data(), kPbusIntr, 0x40);
    regs_recover(s.d);
    expect("CACHE1 GET = PUT", rd_be32(fifo.data(), kPfifoCache1Get), 0x40);
    expect("puller on", rd_be32(fifo.data(), kPfifoCache1Pull0), 1);
    expect("PGRAPH FIFO access", rd_be32(gr.data(), kPgraphFifo) & 1, 1);
    expect("PGRAPH enables", rd_be32(gr.data(), 0x013c), 0xffffffff);
    expect("PFIFO enables", rd_be32(fifo.data(), 0x0140), 0x017d1111);
    expect("PBUS enables without the stuck bit", rd_be32(bus.data(), 0x0140), 0xfffbffef & ~0x40u);

    // our live channel's methods stay
    s.d.dead = false;
    wr_be32(fifo.data(), kPfifoCache1Push1, 3);
    wr_be32(fifo.data(), kPfifoCache1Put, 0x80), wr_be32(fifo.data(), kPfifoCache1Get, 0x40);
    regs_recover(s.d);
    expect("live channel keeps CACHE1", rd_be32(fifo.data(), kPfifoCache1Get), 0x40);
}

void test_sys() {
    Sim s;
    expect("sys init", sys_init(s.d), 1);
    expect("sys base past local memory", s.d.sys_base, 64u << 20);
    s.d.base.sys_limit = 1u << 20;
    uint64_t a = 0, b = 0;
    uint8_t* ca = nullptr;
    uint8_t* cb = nullptr;
    s.d.xdr[kRingBytes] = 0x5a;
    expect("take", sys_take(s.d, 5000, a, ca), 1);
    expect("after the ring", a, s.d.sys_base + kRingBytes);
    expect("cpu mapping", static_cast<uint64_t>(ca - s.d.xdr), kRingBytes);
    expect("zeroed", ca[0], 0);
    expect("whole pages counted", s.d.base.sys_used, 8192);
    expect("second take", sys_take(s.d, 4096, b, cb), 1);
    expect("adjacent", b, a + 8192);
    expect("cpu lookup", static_cast<uint64_t>(sys_cpu(s.d, b + 16, 64) - s.d.xdr), kRingBytes + 8192 + 16);
    expect("no cpu for the ring", sys_cpu(s.d, s.d.sys_base, 64) == nullptr, 1);
    sys_give(s.d, a);
    expect("given back", s.d.base.sys_used, 4096);
    uint64_t c = 0;
    uint8_t* cc = nullptr;
    expect("reuse", sys_take(s.d, 8192, c, cc) && c == a, 1);
    s.d.base.sys_limit = s.d.base.sys_used;
    expect("limit", sys_take(s.d, 4096, c, cc), 0);

    // local to system memory: the M2MF writes through the XDR DMA object at the IO address
    s.d.base.sys_limit = 1u << 20;
    const uint32_t start = s.d.cur;
    expect("copy to system memory", m2mf_copy(s.d, fb::Area{b, 256, 0, 0}, fb::Area{0, 256, 0, 0}, 64, 16, 4), 1);
    bool dma_ok = false, off_ok = false;
    for (uint32_t i = start; i < s.d.cur; ++i) {
        if (s.word(i) == nv04::push_hdr(kSubcXfer, kM2mfDmaNotify, 3)) dma_ok = s.word(i + 2) == kHandleDmaVram && s.word(i + 3) == kHandleDmaXdr;
        if (s.word(i) == nv04::push_hdr(kSubcXfer, kM2mfOffsetIn, 8)) off_ok = s.word(i + 1) == 0 && s.word(i + 2) == abi::kRsxIoBase + kRingBytes + 8192;
    }
    expect("DMA objects in local, out system", dma_ok, 1);
    expect("output at the IO address", off_ok, 1);
    expect("copy into the ring refused", m2mf_copy(s.d, fb::Area{s.d.sys_base, 256, 0, 0}, fb::Area{0, 256, 0, 0}, 64, 1, 4), 0);
    expect("copy past the pool refused", m2mf_copy(s.d, fb::Area{s.d.sys_base + s.d.xdr_size - 128, 256, 0, 0}, fb::Area{0, 256, 0, 0}, 64, 1, 4), 0);
}

} // namespace

int main() {
    test_push();
    test_wrap();
    test_fence();
    test_copy();
    test_regs();
    test_sys();
    std::printf("%s: %u checks, %u failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
