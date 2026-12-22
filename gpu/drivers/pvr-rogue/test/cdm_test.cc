// Host checks for PowerVR Rogue CDM compute control stream and dispatch runtime
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/cdm.h"
#include "drivers/pvr-rogue/rt.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

// Minimal host runtime stubs so cdm::init / cdm::dispatch execute end-to-end.
namespace pvr::rogue::rt {
namespace {
alignas(4096) uint8_t g_arena[65536];
bool g_flushed = false;
bool g_waited = false;
} // namespace

bool ready() { return true; }
bool sys_take(uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    if (bytes > sizeof(g_arena)) return false;
    off = 0x1000u;
    cpu = g_arena;
    return true;
}
void sys_give(uint64_t) {}
bool host_to_gpu(uintptr_t addr, uint64_t, uint64_t& gva) {
    if (addr == reinterpret_cast<uintptr_t>(g_arena)) {
        gva = 0x4000000000ULL;
        return true;
    }
    gva = 0x4000100000ULL;
    return true;
}
bool flush_gpu_range(uint64_t, uint64_t) {
    g_flushed = true;
    return true;
}
bool submit_cdm(uint64_t ctrl_stream_va, uint32_t) {
    return ctrl_stream_va == 0x4000004000ULL;
}
void wait_idle() { g_waited = true; }
} // namespace pvr::rogue::rt

int main() {
    using namespace pvr::rogue;

    // Low-level CDM packet words.
    {
        const uint32_t k0 = cdm::kernel0(4u, 2u, 1u, 3u, cdm::kUscTargetAny, true, false);
        assert((k0 >> 30u) == cdm::kBlockComputeKernel);
        assert(((k0 >> 18u) & 0x1ffu) == 4u);
        assert(((k0 >> 12u) & 0x3fu) == 2u);
        assert(((k0 >> 8u) & 0xfu) == 1u);
        assert(((k0 >> 2u) & 0x3fu) == 3u);
        assert(((k0 >> 1u) & 1u) == cdm::kUscTargetAny);
        assert((k0 & 1u) == 1u);

        const uint32_t k1 = cdm::kernel1(0x12340u, cdm::kSdPds, true);
        assert((k1 & 0xFFFFFFF0u) == 0x12340u);
        assert(((k1 >> 2u) & 3u) == cdm::kSdPds);
        assert(((k1 >> 1u) & 1u) == 1u);

        const uint32_t k2 = cdm::kernel2(0x56780u, true);
        assert((k2 & 0xFFFFFFF0u) == 0x56780u);
        assert((k2 & 1u) == 1u);

        const uint32_t k8 = cdm::kernel8(64u, 4u, 2u, 0u);
        assert(((k8 >> 18u) & 0x1ffu) == 63u);
        assert(((k8 >> 9u) & 0x1ffu) == 3u);
        assert((k8 & 0x1ffu) == 1u);

        const uint64_t link_va = 0x1234567890ULL;
        assert(cdm::stream_link0(link_va) == ((cdm::kBlockStreamLink << 30u) | 0x12u));
        assert(cdm::stream_link1(link_va) == 0x34567890u);
        assert(cdm::stream_terminate() == (cdm::kBlockStreamTerminate << 30u));
    }

    // Direct dispatch packet stream.
    {
        cdm::DispatchDesc d{};
        d.groups_x = 8u; d.groups_y = 4u; d.groups_z = 2u;
        d.local_x = 16u; d.local_y = 8u; d.local_z = 1u;
        d.pds_data_addr = 0x2000u;
        d.pds_code_addr = 0x1000u;
        d.pds_data_dwords = 4u;
        d.usc_temps = 8u;
        uint32_t words[16]{};
        const uint32_t n = cdm::emit_dispatch(words, 16u, d, true);
        assert(n == 8u);
        assert((words[0] >> 30u) == cdm::kBlockComputeKernel);
        assert(words[3] == 7u && words[4] == 3u && words[5] == 1u);
        assert(words[6] == cdm::kernel8(16u, 8u, 1u, 0u));
        assert(words[7] == cdm::stream_terminate());
    }

    // Indirect dispatch packet stream.
    {
        cdm::DispatchDesc d{};
        d.indirect = true;
        d.indirect_va = 0x4000123400ULL;
        d.local_x = 32u; d.local_y = 1u; d.local_z = 1u;
        d.pds_data_addr = 0x2000u;
        d.pds_code_addr = 0x1000u;
        uint32_t words[16]{};
        const uint32_t n = cdm::emit_dispatch(words, 16u, d, true);
        assert(n == 7u);
        assert(((words[0] >> 29u) & 1u) == 1u);
        assert(words[3] == 0x40u && words[4] == 0x00123400u);
        assert(words[6] == cdm::stream_terminate());
    }

    // Oversized workgroup rejected cleanly.
    {
        cdm::DispatchDesc bad{};
        bad.local_x = 64u; bad.local_y = 16u; bad.local_z = 1u; // 1024 > 512
        uint32_t words[16]{};
        assert(cdm::emit_dispatch(words, 16u, bad, true) == 0u);
    }

    // End-to-end host CDM runtime dispatch with compiled USC compute shader.
    {
        abi::IoRing dummy{};
        assert(cdm::init(dummy) && cdm::ready());

        gpu::shader::Module cs;
        cs.stage = gpu::shader::Stage::kCompute;
        cs.local_size[0] = 8u; cs.local_size[1] = 1u; cs.local_size[2] = 1u;
        const uint32_t addr = cs.imm_u(0u, 0u, 0u, 0u);
        const uint32_t val = cs.imm_f(1.0f, 2.0f, 3.0f, 4.0f);
        cs.emit(gpu::shader::Op::kStG, gpu::shader::Dst{},
                gpu::shader::msrc(addr), gpu::shader::msrc(val));

        usc::ComputeProgram prog{};
        assert(usc::compile_compute(cs, prog));
        cdm::Binding bind{};
        bind.sbuf_va[0] = 0x4000200000ULL;
        bind.sbuf_mask = 1u;
        assert(cdm::dispatch(prog, bind, 4u, 1u, 1u));
        assert(cdm::dispatch_count() == 1u);
    }

    std::puts("pvr-rogue cdm: ok");
    return 0;
}
