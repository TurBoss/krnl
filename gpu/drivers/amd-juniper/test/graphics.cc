// Host tests for native draw setup. No GPU or firmware required.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/fixed.h"
#include "drivers/amd-rdna/test/host_alloc.h"
#include <cassert>

int main() {
    using namespace fb::juniper;
    using namespace gpu::pipe;
    static Device d;
    struct SqState {
        Device& d;
        unsigned split = ~0u, dynamic = ~0u, limits = ~0u;
        void set(unsigned reg, unsigned value) {
            if (reg == 0x8c04) split = value;
            if (reg == 0x8d8c) dynamic = value;
            if (reg == 0x28838) limits = value;
        }
    } sq{d};
    triangle_state(sq, 0);
    assert(sq.split == (93 | (46 << 16) | (4 << 28)) && !sq.dynamic && !sq.limits);
    d.pipe_draw = program_draw;
    triangle_state(sq, 0);
    assert(sq.split == (4 << 28) && sq.dynamic == 256 && sq.limits == 0x3def7bde);
    d.pipe_draw = nullptr;
    static uint32_t mem[32768];
    static State st;
    static Fixed ff;
    d.queue = mem;
    d.mc = 1ull << 32;
    d.fb_bytes = 1024 * 768 * 4;
    d.vram_heap_start = 144u << 20;
    d.vram_bytes = 256u << 20;
    Surface surface{{0, d.fb_bytes}, 1024, 768, 4096, Fmt::kB8G8R8A8Unorm};
    assert(plane(d, surface, surface.pitch, true));
    surface.mem.vram = kScratch;
    assert(!plane(d, surface, surface.pitch, true));
    surface = {{d.vram_heap_start, 256}, 1, 1, 256, Fmt::kR8G8B8A8Unorm};
    assert(plane(d, surface, surface.pitch, false));
    assert(!plane(d, surface, surface.pitch, true));
    surface.mem.vram = d.vram_bytes;
    assert(!plane(d, surface, surface.pitch, false));
    d.cp_tail = kCpWords - 16;
    Commands c{d};
    begin_draw(c);
    triangle_state(c, address(d, kTarget));
    triangle_shaders(c, mem + kPrograms / 4, address(d, kPrograms));
    draw_list(c, 3);
    assert(!c.invalid && c.count < 512);
    auto word = [&](unsigned n) {
        return abi::le32_to_cpu(mem[kCpRing / 4 + ((d.cp_tail + n) & (kCpWords - 1))]);
    };
    assert(word(0) == 0xc0012800);
    for (unsigned i = 0; i < c.count;) {
        const auto header = word(i);
        assert((header >> 30) == 3);
        i += 2 + ((header >> 16) & 0x3fff);
        assert(i <= c.count);
    }
    Commands first{d}, next{d};
    st.color[0] = {{0, d.fb_bytes}, 1024, 768, 4096, Fmt::kB8G8R8A8Unorm};
    st.ncolor = 1;
    assert(raster_state(first, st, d.mc, 0, 1024, 768, 4096));
    assert(raster_state(next, st, d.mc, 0, 1024, 768, 4096, 0, 0, true));
    assert(next.count < first.count && !next.invalid);
    assert(word(1) == (0x2800c - fb::kPm4ContextRegBase) / 4 && word(2) == 0x2a);
    assert(word(4) == (0x2880c - fb::kPm4ContextRegBase) / 4 && word(5) == 16);
    assert(word(7) == (0x28800 - fb::kPm4ContextRegBase) / 4 && word(8) == 0);
    draw_list(next, 3, 4, false);
    assert(word(next.count - 1) == 2);
    c.set(0x7000, 0);
    assert(c.invalid && !c.post());
    Commands full{d};
    for (unsigned i = 0; i < kCpWords; ++i) full.emit(i);
    assert(full.invalid && !full.finish());
    // Simulate completion of two pending draws and a wrapping EOP.
    static uint32_t regs[0x10000 / 4];
    d.mmio = reinterpret_cast<uintptr_t>(regs);
    d.batch = {12, 2, 128, 256};
    mem[kCpFence / 4] = abi::cpu_to_le32(1);
    regs[kRptr / 4] = abi::cpu_to_le32(16);
    const auto start = d.cp_tail;
    assert(flush_programs(&d, false));
    const auto sync = (start + 12) & (kCpWords - 1);
    assert(abi::le32_to_cpu(mem[kCpRing / 4 + sync + 1]) == 0x06004040);
    assert(!d.batch.words && !d.batch.draws && !d.batch.vertices && !d.batch.textures);
    assert(d.cp_seq == 1 && d.cp_tail == 16 && d.batches == 1 && d.max_batch == 2);
    assert(flush_programs(&d, true) && d.cp_seq == 1);
    // Abandon an unsubmitted mip upload without disturbing ring ownership.
    d.tail = kRingWords - 3;
    {
        TextureCopies copies{d};
        packet(d, 0, 0, 1, 0, true);
        ++copies.rows;
        assert(d.tail == 2);
    }
    assert(d.tail == kRingWords - 3);
    d.tail = 0;
    {
        TextureCopies copies{d};
        for (unsigned i = 0; i < 2; ++i) {
            packet(d, 0, 0, 1, 0, true);
            ++copies.rows;
        }
        mem[kRingWords] = abi::cpu_to_le32(1);
        regs[kRead / 4] = abi::cpu_to_le32(32 * 4);
        assert(copies.finish() && copies.finish() && d.seq == 1 && d.tail == 32);
    }
    st.color[0].mem = {1024, 256};
    auto& texture = st.tex[1][0].tex;
    texture.fmt = Fmt::kR8G8B8A8Unorm;
    texture.mem = {512, 512};
    assert(!reads_target(st));
    texture.mem.size++;
    assert(reads_target(st));
    texture.mem = {1279, 4};
    assert(reads_target(st));
    texture = {};
    st.ff = &ff;
    ff.modelview.m[12] = 2;
    ff.projection.m[0] = 4;
    float mvp[16];
    fixed_mvp(st, mvp);
    assert(mvp[12] == 8 && mvp[0] == 4 && mvp[15] == 1);
    Draw draw{};
    draw.count = 3;
    uint32_t prim = 0, dst[36]{};
    assert(!fixed_vertices(st, draw, dst, sizeof(dst)-1, prim));
    st.attrib_value[abi::kFixedPosition][3] = 0x3f800000;
    st.attrib_value[abi::kFixedTexCoord][0] = 0x3e800000;
    st.attrib_value[abi::kFixedTexCoord + 1][1] = 0x3f400000;
    assert(fixed_vertices(st, draw, dst, sizeof(dst), prim));
    assert(abi::le32_to_cpu(dst[8]) == 0x3e800000 && abi::le32_to_cpu(dst[11]) == 0x3f400000);
    assert(prim == 4 && abi::le32_to_cpu(dst[27]) == 0x3f800000);
    draw.indexed = true;
    assert(!fixed_vertices(st, draw, dst, sizeof(dst), prim));
    uint16_t indices[3] = {2, 1, 0};
    st.ib.mem = {reinterpret_cast<uintptr_t>(indices), sizeof(indices)};
    st.ib.index_bytes = 2;
    assert(fixed_vertices(st, draw, dst, sizeof(dst), prim));
    draw.base_vertex = -1;
    assert(!fixed_vertices(st, draw, dst, sizeof(dst), prim));
    assert(depth_offset(8, 8, 512) == 4352);
    for (unsigned u = 0; u < 2; ++u) {
        auto& env = ff.unit[u].env;
        env.op_rgb = env.op_a = uint32_t(abi::PipeEnvOp::kInterpolate);
        for (unsigned i = 0; i < 3; ++i) {
            env.src_rgb[i] = env.src_a[i] = uint32_t(abi::PipeEnvSrc::kConstant);
            env.operand_a[i] = uint32_t(abi::PipeEnvOperand::kAlpha);
        }
        assert(fixed_combiner(env, u));
        env.shift_a = 3;
        assert(!fixed_combiner(env, u));
        env.shift_a = 0;
    }
    for (unsigned units = 0; units <= 2; ++units) {
        Commands cmd{d};
        // Even two interpolations with literals must leave the TC clause intact.
        mem[256 + 2 * 87] = 0xdeadbeef;
        fixed_shaders(cmd, mem, 0x100000, 0x200000, 3, mvp, units, ff);
        assert(!cmd.invalid && cmd.count < 256);
        assert(mem[256 + 2 * 87] == 0xdeadbeef);
        if (units == 2) assert(abi::le32_to_cpu(mem[256 + 2 * 88]) == 0x70010);
    }

    // Directional light with colour material. Verify the supported subset,
    // normal staging, inverse transpose and the boundary of the VS clause.
    ff.light_flags = abi::kPipeLtEnable | abi::kPipeLtNormalize;
    ff.lights = 1;
    ff.light[0].spot_cos = -1;
    ff.light[0].position[2] = 1;
    ff.light[0].diffuse[0] = 1;
    ff.track = abi::kPipeMatAmbient | abi::kPipeMatDiffuse;
    ff.track |= ff.track << 4;
    assert(fixed_light_supported(ff, 0));
    assert(!fixed_light_supported(ff, abi::kPipeRsTwoSide));
    ff.light[0].position[3] = 1;
    assert(!fixed_light_supported(ff, 0));
    ff.light[0].position[3] = 0;
    ff.lights = 3;
    assert(!fixed_light_supported(ff, 0));
    ff.lights = 1;
    ff.light[0].spot_cos = 0;
    assert(!fixed_light_supported(ff, 0));
    ff.light[0].spot_cos = -1;
    ff.light_flags |= abi::kPipeLtRescaleNormal;
    assert(!fixed_light_supported(ff, 0));
    ff.light_flags &= ~abi::kPipeLtRescaleNormal;
    ff.track |= abi::kPipeMatVertex;
    assert(!fixed_light_supported(ff, 0));
    ff.track &= ~abi::kPipeMatVertex;
    ff.track ^= abi::kPipeMatAmbient;
    assert(!fixed_light_supported(ff, 0));
    ff.track ^= abi::kPipeMatAmbient;
    ff.mat[0].emission[1] = 1;
    assert(!fixed_light_supported(ff, 0));
    ff.mat[0].emission[1] = 0;
    ff.mat[0].specular[2] = ff.light[0].specular[2] = 1;
    assert(!fixed_light_supported(ff, 0));
    ff.mat[0].specular[2] = 0;
    assert(fixed_light_supported(ff, 0));
    ff.modelview.m[0] = 2;
    ff.modelview.m[4] = 1;
    ff.modelview.m[10] = -1;
    st.attrib_value[abi::kFixedNormal][2] = 0x3f800000;
    draw.base_vertex = 0;
    uint32_t lit[48]{};
    assert(!fixed_vertices(st, draw, lit, sizeof(lit)-1, prim));
    assert(fixed_vertices(st, draw, lit, sizeof(lit), prim));
    for (unsigned i = 0; i < 3; ++i) assert(abi::le32_to_cpu(lit[i*16+14]) == 0x3f800000);
    Commands lighting{d};
    fixed_shaders(lighting, mem, 0x100000, 0x200000, 3, mvp, 0, ff);
    assert(!lighting.invalid);
    auto constant = [&](unsigned n) { return abi::le32_to_cpu(mem[512+n]); };
    assert(constant(16) == 0x3f000000 && constant(26) == 0xbf800000);
    assert(constant(20) == 0xbf000000 && (constant(17) & 0x7fffffff) == 0);
    assert(constant(34) == 0x3f800000 && constant(36) == 0x3f800000);
    assert(constant(39) == 0 && constant(43) == 0x3f800000);
    const unsigned alu_end = 6 + ((abi::le32_to_cpu(mem[3]) >> 18) & 127) + 1;
    const unsigned fetch = abi::le32_to_cpu(mem[0]);
    assert(alu_end <= fetch && fetch + 8 <= 128);
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned offset = fetch * 2 + 4 * i;
        assert(abi::le32_to_cpu(mem[offset]) == (15u << 26));
        assert(abi::le32_to_cpu(mem[offset + 2]) == ((1u << 19) | (16 * i)));
    }
}
