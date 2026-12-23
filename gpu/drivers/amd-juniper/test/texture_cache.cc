// Batch-local NPOT mip reuse and invalidation, with simulated DMA completion.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/fixed_texture.h"
#include "drivers/amd-rdna/test/host_alloc.h"
#include <cassert>

struct Encoder {
    fb::juniper::Device d;
    uint32_t desc[8]{};
    void packet(unsigned, unsigned) {}
    void emit(uint32_t) {}
    void resource(unsigned, const uint32_t* words) {
        __builtin_memcpy(desc, words, sizeof(desc));
    }
};

int main() {
    using namespace fb::juniper;
    static Encoder c;
    auto& d = c.d;
    static uint32_t regs[0x10000 / 4], mem[kRingWords + 1], scratch[4096];
    d.mmio = reinterpret_cast<uintptr_t>(regs);
    d.queue = mem;
    d.vram_heap_start = 144u << 20;
    d.vram_bytes = 256u << 20;
    static gpu::pipe::State st;
    auto& b = st.tex[1][0];
    auto& t = b.tex;
    t.fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    t.mem = {d.vram_heap_start, 8192};
    t.width = 9;
    t.height = 4;
    t.levels = 3;
    t.row_align = 256;
    TextureCache cache{};
    const uint32_t addr = 136u << 20;
    uint32_t used = 0, units = 0;
    auto draw = [&](uint32_t bytes) {
        used = 0;
        // 2 + 1 mip rows, five words per row, seven fence words, aligned.
        regs[kRead / 4] = abi::cpu_to_le32((d.tail + 32) * 4);
        mem[kRingWords] = abi::cpu_to_le32(d.seq + 1);
        return fixed_textures(c, st, scratch, addr, bytes, units, true, &used, &cache);
    };
    assert(draw(sizeof(scratch)) && used == 768 && d.seq == 1);
    // Rejected draw, so the scratch from the first call cannot be reused.
    assert(!draw(0));
    assert(draw(sizeof(scratch)) && used == 768 && d.seq == 2);
    cache.commit();
    const auto swizzle = c.desc[4];
    t.fmt = abi::PipeFmt::kB8G8R8A8Unorm;
    assert(draw(0) && !used && units == 1 && d.seq == 2);
    assert(c.desc[2] == d.vram_heap_start >> 8 && c.desc[3] == addr >> 8 && c.desc[4] != swizzle);
    cache.commit();
    assert(cache.hits == 1);
    // X8B8G8R8: DST_SEL W, Z, Y, 1 of FMT_8_8_8_8
    t.fmt = abi::PipeFmt::kX8B8G8R8Unorm;
    assert(draw(0) && (c.desc[4] >> 16 & 0xfff) == (3u | 2u << 3 | 1u << 6 | 5u << 9));
    cache.commit();
    t.fmt = abi::PipeFmt::kB8G8R8A8Unorm;
    ++t.serial;
    assert(!draw(0));
    --t.serial;
    t.max_level = 1;
    assert(!draw(0));
    t.max_level = 2;
    t.mem.size = 1;
    assert(!draw(0));
    t.mem.size = 8192;
    t.row_align = 4;
    assert(!draw(0));
    t.row_align = 256;
    assert(draw(0));
    cache = {};
    assert(!draw(0));
}
