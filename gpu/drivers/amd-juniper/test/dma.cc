// Host checks for Evergreen command encoding and scanout bounds.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/dma.h"
#include "drivers/amd-rdna/test/host_alloc.h"
#include <cassert>

int main() {
    using namespace fb::juniper;
    Span s{};
    assert(span({8, 32, 1, 1}, 7, 2, 104, s) && s.first == 44 && s.end == 104);
    assert(!span({8, 32, 1, 1}, 7, 2, 103, s));
    assert(!span({8, 32, 1, 1}, 8, 2, 128, s));
    assert(!span({0, 32, 0, 0}, 0, 2, 64, s));
    assert(!span({0, 32, 0, 0}, 1, 0, 64, s));
    assert(!span({0, 32, 0, UINT32_MAX}, 1, 2, 64, s));
    assert(!span({UINT64_MAX - 3, 32, 0, 0}, 1, 1, 64, s));
    assert(!span({2, 32, 0, 0}, 1, 1, 64, s));

    Device d{};
    static uint32_t q[kRingWords + 1], regs[0x10000 / 4];
    d.mmio = reinterpret_cast<uintptr_t>(regs);
    d.queue = q;
    d.mc = 0x1200000000ull;
    d.boot_offset = 4096;
    d.fb_bytes = 1920 * 1080 * 4;
    d.hw_2d_accel = true;
    fb::Area src{0, 7680, 0, 0};
    assert(!transfer(&d, {0, 7680, 0, 1}, &src, 1920, 1079, 0));
    assert(!transfer(&d, {0, 8, 0, 0}, nullptr, 1, 4096, 0));
    assert(!d.tail && !d.seq);

    // Pretend the ring already completed to inspect the submitted packet stream.
    d.tail = kRingWords - 16;
    q[kRingWords] = abi::cpu_to_le32(1);
    assert(transfer(&d, src, nullptr, 1920, 1080, 0xaabbccdd));
    auto word = [](unsigned i) { return abi::le32_to_cpu(q[(kRingWords - 16 + i) % kRingWords]); };
    assert(word(0) == 0xd00fffff && word(1) == 4096 && word(2) == 0xaabbccdd && word(3) == 0x120000);
    assert(word(4) == (0xd0000000u | (1920 * 1080 - kCount)) && word(5) == 4096 + kCount * 4);
    assert(word(8) == 0x60000000 && word(11) == 1 && word(15) == 0xf0000000);
    assert(!d.tail && d.fills == 1);
    q[kRingWords] = abi::cpu_to_le32(2);
    regs[kRead / 4] = abi::cpu_to_le32(128);
    assert(transfer(&d, {0, 4096, 1, 10}, &src, 13, 2, 0));
    assert(word(16) == 0x3000000d && word(17) == 45060 && word(18) == 4096);
    assert(word(19) == 0x12 && word(20) == 0x12 && word(22) == 49156 && word(23) == 11776);
    assert(d.tail == 32 && d.copies == 1);
    d.vram_heap_start = 144u << 20;
    d.vram_bytes = 256u << 20;
    assert(!transfer(&d, {kScratch, 64, 0, 0}, &src, 4, 2, 0));
    assert(!transfer(&d, {d.fb_bytes - 64, 64, 0, 0}, &src, 4, 2, 0));
    assert(!transfer(&d, {d.vram_bytes - 64, 64, 0, 0}, &src, 4, 2, 0));
    q[kRingWords] = abi::cpu_to_le32(3);
    regs[kRead / 4] = abi::cpu_to_le32(256);
    assert(transfer(&d, {d.vram_heap_start, 64, 0, 0}, &src, 4, 2, 0, true));
    assert(word(49) == d.vram_heap_start + 4096 && word(54) == word(49) + 64);
    assert(word(50) == 11776 && word(55) == 4096);
    assert(!transfer(&d, src, nullptr, 1, 1, 0));
    assert(!d.hw_2d_accel && d.fills == 1 && d.seq == 4);
    assert(!transfer(&d, src, nullptr, 1, 1, 0) && d.seq == 4);
}
