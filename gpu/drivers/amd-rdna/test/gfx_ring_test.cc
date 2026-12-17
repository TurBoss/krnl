// Host CP packet and ring lifecycle checks. Link against rdna_gfx_ring.cc.
// SPDX-License-Identifier: GPL-2.0-only
#include "host_alloc.h"
#include "abi/endian.h"
#include "drivers/amd-rdna/rdna_device.h"
#include "drivers/amd-rdna/rdna_gfx_ring.h"
#include <cassert>
#include <cstdio>

namespace fb::rdna {
namespace {
alignas(4096) uint32_t vram[32768];
uint32_t mmio[0x10000], commands[kGfxMaxDwords];
uint64_t consumed;
uint32_t count, waits;
bool stalled;

void consume(const Device& d) {
    auto addr = [&](uint32_t reg) { return d.read(reg) | (uint64_t{d.read(reg + 1)} << 32); };
    const uint64_t end = addr(0x3054);
    assert(end > consumed && end - consumed < 16384 && !(end & 255));
    const uint64_t ring = (d.read(0x3040) | (uint64_t{d.read(0x30b1)} << 32)) << 8;
    assert(ring == d.mc + sizeof(vram) - 73728);
    assert(d.read(0x3041) == 0xb0d && d.read(0x31a0) == 1 && !d.read(0x21b6));
    assert(addr(0x3043) == ring + 65536 && addr(0x30eb) == ring + 65664);
    assert(addr(0xeca2) == ring + 69632 && d.read(0xeca4) == 949);
    assert(!d.read(0x30ed) && !d.read(0x3051) && d.read(0x30ae) == 7 && d.read(0x304b) == 1);
    auto* p = vram + (ring - d.mc) / 4;
    auto take = [&] {
        assert(consumed < end);
        return abi::le32_to_cpu(p[consumed++ & 16383]);
    };
    if (!consumed) {
        // Reference FNV-1a over dwords of AMD's 8 GFX10 clear-state
        // register extents and PM4 preamble, with zero tile steering.
        uint32_t hash = 2166136261u;
        for (unsigned i = 0; i < 949; ++i) {
            const auto word = take();
            assert(word == abi::le32_to_cpu(p[69632 / 4 + i]));
            hash = (hash ^ word) * 16777619u;
        }
        assert(hash == 0xa01d4f52);
        assert(take() == 0xc0021100 && take() == 3 && take() == 0x8000 && take() == 0x8000);
    } else {
        assert(take() == 0xc0065800);
        consumed += 6;
        assert(take() == 0xc3b1);
        assert(take() == 0xc0004200 && take() == 0);
        assert(take() == 0xc0001200 && take() == 0);
        for (uint32_t i = 0; i < count; ++i) assert(take() == commands[i]);
    }
    if (consumed + 8 != end) {
        const uint32_t nop = take();
        assert((nop & 0xc000ffff) == 0xc0001000);
        consumed += ((nop >> 16) & 0x3fff) + 1;
    }
    assert(consumed + 8 == end && take() == 0xc0064900);
    assert(take() == 0x06603514 && take() == (1u << 29));
    uint64_t fence = take();
    fence |= uint64_t{take()} << 32;
    assert(fence == ring + 65792);
    assert(take() == static_cast<uint32_t>(end) && take() == 0 && take() == 0 && consumed == end);
    vram[(fence - d.mc) / 4] = abi::cpu_to_le32(static_cast<uint32_t>(end));
    d.write(0x21c0, static_cast<uint32_t>(end) & 16383);
}

void test() {
    Device d{};
    d.vram = reinterpret_cast<uintptr_t>(vram);
    d.mmio = reinterpret_cast<uintptr_t>(mmio);
    d.mc = 0x123400000000ull;
    d.floor = 4096;
    d.bytes = sizeof(vram);
    d.write(0x2022, 4); // keep the MEC selected outside the ring
    d.write(0x21b5, 0x1234);
    GfxRing r;
    assert(!gfx_ring_init(d, r)); // ME active
    d.write(0x21b6, 0x15000000);
    d.write(0x31a1, 1);
    assert(!gfx_ring_init(d, r)); // foreign pipe 1
    d.write(0x31a1, 0);
    d.write(0x31a0, 1);
    assert(!gfx_ring_init(d, r)); // foreign pipe 0
    d.write(0x31a0, 0);
    d.write(0xeca4, 949);
    assert(!gfx_ring_init(d, r)); // foreign RLC IB
    d.write(0xeca4, 0);
    d.isa = Isa::kGfx11;
    assert(!gfx_ring_init(d, r) && d.bytes == sizeof(vram) && d.read(0x2022) == 4);
    d.isa = Isa::kGfx103;
    assert(gfx_ring_init(d, r) && r.ready && r.wptr == 1024);
    assert(!gfx_ring_init(d, r));
    assert(!gfx_ring_submit(d, r, nullptr, 1) && !gfx_ring_submit(d, r, commands, 0));
    assert(!gfx_ring_submit(d, r, commands, kGfxMaxDwords + 1));
    for (unsigned i = 0; i < 200; ++i) {
        count = i == 0 ? 235 : i == 1 ? 236 : i == 2 ? kGfxMaxDwords : i * 71 % kGfxMaxDwords + 2;
        commands[0] = 0xc0001000 | ((count - 2) << 16);
        for (unsigned j = 1; j < count; ++j) commands[j] = i * 256 + j;
        assert(gfx_ring_submit(d, r, commands, count) && r.wptr == consumed);
    }
    consumed = r.wptr = (1ull << 32) - 256;
    count = 2;
    commands[0] = 0xc0001000;
    assert(gfx_ring_submit(d, r, commands, count) && consumed == (1ull << 32));
    gfx_ring_stop(d, r);
    assert(!r.ready && d.read(0x21b6) == 0x15000000 && !d.read(0x31a0) && !d.read(0xeca4));
    assert(d.read(0x2022) == 4 && d.read(0x21b5) == 0x1234);
    // A new service can restore an empty matching ring, never a live one.
    r = {};
    d.bytes = sizeof(vram);
    d.write(0x31a0, 1);
    d.write(0x21c0, 64);
    assert(!gfx_ring_init(d, r));
    d.write(0x21c0, 0);
    consumed = 0;
    assert(gfx_ring_init(d, r));
    stalled = true;
    assert(!gfx_ring_submit(d, r, commands, count) && !r.ready && r.rptr == 1024);
    assert(!gfx_ring_submit(d, r, commands, count) && !gfx_ring_init(d, r));
    assert(d.read(0x21b6) == 0x15000000 && d.read(0x2022) == 4 && d.read(0x21b5) == 0x1234);
    // The CP may consume all command words and stall at EOP. An empty
    // ring is insufficient evidence of completion for a new server.
    d.write(0x21c0, d.read(0x3054));
    d.bytes = sizeof(vram);
    GfxRing replacement;
    assert(!gfx_ring_init(d, replacement) && d.bytes == sizeof(vram));
    assert(waits == 2);
}
} // namespace

void Device::delay(uint32_t us) const {
    if (us == 10 && !stalled) consume(*this);
}

bool Device::wait(uint32_t reg, uint32_t mask, uint32_t value, uint32_t timeout) const {
    assert(reg == 0x21a0 && timeout && read(0x21b6) == 0x15000000);
    ++waits;
    return (read(reg) & mask) == value;
}
} // namespace fb::rdna

int main() {
    fb::rdna::test();
    std::puts("RDNA graphics ring tests passed");
}
