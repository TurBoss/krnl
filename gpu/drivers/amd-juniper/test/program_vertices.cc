// Host checks for Juniper programmable vertex uploads.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/program_vertices.h"
#include "drivers/amd-rdna/test/host_alloc.h"
#include <cassert>

int main() {
    using namespace fb::juniper;
    using namespace gpu::pipe;
    using gpu::shader::Sem;
    static Device d;
    static State st;
    static gpu::shader::Module vs;
    uint32_t vram[128]{}, dst[60]{}, prim{};
    d.pipe_buf_sys = true;
    const auto base = reinterpret_cast<uintptr_t>(vram);
    st.vs_ir = &vs;
    vs.inputs.push({Sem::kGeneric, 5});
    vs.inputs.push({Sem::kGeneric, 0});
    vs.inputs.push({Sem::kVertexId});
    vs.inputs.push({Sem::kInstanceId});
    vs.inputs.push({Sem::kGeneric, 2});
    st.attrib_value[5][0] = 0x3f000000;
    st.nattrib = 2;
    st.attrib[0] = {0, 3, PipeFmt::kR32G32Float, 4};
    st.attrib[1] = {2, 1, PipeFmt::kR32Uint, 0};
    st.vb[3] = {{base + 128, 36}, 12, 0};
    st.vb[1] = {{base + 192, 8}, 4, 3};
    vram[32 + 7] = abi::cpu_to_le32(0x40000000);
    vram[49] = abi::cpu_to_le32(0x81234567);
    Draw draw{};
    draw.count = 3;
    draw.base_instance = 1;
    auto stage = [&] { return program_vertices(d, st, draw, dst, sizeof(dst), prim); };
    auto word = [&](unsigned i) { return abi::le32_to_cpu(dst[i]); };
    assert(stage() && prim == 4 && word(44) == 0x40000000 && word(48) == 2);
    draw.prim = abi::PipePrim::kPoints;
    assert(stage() && prim == 1);
    draw.prim = abi::PipePrim::kTriangles;
    assert(!program_vertices(d, st, draw, dst, sizeof(dst) - 1, prim));
    draw.indexed = true;
    draw.first = 1;
    draw.base_vertex = -1;
    st.ib.mem = {base + 256, 8};
    st.ib.index_bytes = 2;
    vram[64] = abi::cpu_to_le32(3u << 16);
    vram[65] = abi::cpu_to_le32(1 | (2u << 16));
    assert(stage() && word(0) == 0x3f000000 && word(4) == 0x40000000 && word(7) == 0x3f800000);
    assert(word(8) == 2 && word(12) == 0 && word(16) == 0x81234567 && word(19) == 1);
    assert(word(28) == 0 && word(48) == 1);
    st.ib.restart = true;
    st.ib.restart_index = 2;
    assert(!stage());
    st.ib.restart = false;
    draw.base_vertex = -2;
    assert(!stage());
    draw.base_vertex = -1;
    st.ib.mem.size = 7;
    assert(!stage());
    st.ib.mem.size = 8;
    st.vb[3].mem.size = 35;
    assert(!stage());
    st.vb[3].mem = {0, 36};
    assert(!stage());
    st.vb[3].mem = {base + 128, UINT64_MAX};
    assert(!stage());
    st.vb[3].mem = {base + 128, 36};
    assert(stage());
    draw.first = UINT32_MAX;
    assert(!stage());
}
