// Host test: register and memory trace of mali-bifrost bring-up, MMU setup and a clear against a recorded trace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "fake-kernel.h"

#include <cinttypes>
#include <string>
#include <vector>

namespace trace {

constexpr uint64_t kDmaBase = 0x500000000000ull; // fixed, so that addresses in the trace repeat
constexpr uint32_t kMmioBytes = 0x4000u;
uint32_t regs[kMmioBytes / 4];
std::string out;
uint64_t dma_next = kDmaBase;

void line(const char* fmt, uint64_t a, uint64_t b = 0) {
    char buf[96];
    snprintf(buf, sizeof(buf), fmt, a, b);
    out += buf;
}

uint64_t rd64(uint64_t pa) { return *reinterpret_cast<volatile uint64_t*>(static_cast<uintptr_t>(pa)); }

// Leaf entry of a GPU VA in AS0, as the hardware walks the 4-level 4 KiB AArch64 tables
uint64_t leaf(uint64_t va) {
    uint64_t table = (uint64_t(regs[0x2404 / 4]) << 32 | regs[0x2400 / 4]) & ~0xFFFull, e = 0;
    for (int level = 0; level < 4; ++level) {
        e = rd64(table + ((va >> (39 - 9 * level)) & 0x1FFu) * 8u);
        if ((e & 3u) != 3u) return 0;
        table = e & 0x0000FFFFFFFFF000ull;
    }
    return e;
}

uint64_t walk(uint64_t va) {
    const uint64_t e = leaf(va);
    return e ? (e & 0x0000FFFFFFFFF000ull) | (va & 0xFFFu) : 0;
}

void job(uint32_t slot) {
    const uint32_t js = 0x1800u + slot * 0x80u;
    const uint64_t va = uint64_t(regs[(js + 0x44) / 4]) << 32 | regs[(js + 0x40) / 4];
    const uint64_t pa = walk(va);
    bool ok = pa != 0;
    if (ok) {
        const uint16_t flags = *reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(pa + 16));
        if ((flags >> 1) == 2u) {
            const uint64_t dst = walk(rd64(pa + 32));
            if (dst) *reinterpret_cast<volatile uint64_t*>(static_cast<uintptr_t>(dst)) = 0;
            ok = dst != 0;
        }
    }
    regs[0x1000 / 4] |= ok ? 1u << slot : 1u << (slot + 16);
}

uint32_t read(uint32_t off) {
    const uint32_t v = off < kMmioBytes ? regs[off / 4] : 0;
    line("R %05" PRIx64 " %08" PRIx64 "\n", off, v);
    return v;
}

void write(uint32_t off, uint32_t v) {
    line("W %05" PRIx64 " %08" PRIx64 "\n", off, v);
    if (off >= kMmioBytes) return;
    switch (off) {
    case 0x24: regs[0x20 / 4] &= ~v; return;
    case 0x1004: regs[0x1000 / 4] &= ~v; return;
    case 0x2004: regs[0x2000 / 4] &= ~v; return;
    case 0x30:
        if (v == 0x01u) regs[0x20 / 4] |= 1u << 8;
        if (v == 0x08u) regs[0x20 / 4] |= 1u << 17;
        return;
    case 0x180: case 0x190: case 0x1A0:
        regs[(off - 0x40) / 4] |= v;
        regs[0x20 / 4] |= 1u << 9;
        return;
    default: break;
    }
    regs[off / 4] = v;
    if (off >= 0x1800u && off < 0x1980u && (off & 0x7Fu) == 0x60u && v == 1u) job((off - 0x1800u) / 0x80u);
}

void dump_tables() {
    for (uint64_t va = kDmaBase; va < kDmaBase + (64ull << 20); va += 4096u)
        if (const uint64_t e = leaf(va)) line("M %011" PRIx64 " %016" PRIx64 "\n", va, e);
}

void dump_words(uint64_t pa, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes; i += 8)
        if (const uint64_t v = rd64(pa + i)) line("D %05" PRIx64 " %016" PRIx64 "\n", pa - kDmaBase + i, v);
}

} // namespace trace

// The register accessors of the code under test
uint32_t mali_host_rd(const volatile uint32_t*, uint32_t off) { return trace::read(off); }
void mali_host_wr(volatile uint32_t*, uint32_t off, uint32_t v) { trace::write(off, v); }

#include BIFROST_SOURCE

int main(int argc, char** argv) {
    using namespace trace;
    regs[0x0 / 4] = 0x70930000u; // GPU_ID: Mali-G31 r0p0
    regs[0x4 / 4] = 0x07120206u; // L2_FEATURES: 256 KiB
    regs[0x100 / 4] = 0x3u;
    regs[0x110 / 4] = 0x1u;
    regs[0x120 / 4] = 0x1u;
    fake::handler = [](const abi::Sqe& q, int32_t& r) {
        if (q.opcode == uint8_t(abi::OpCode::kDevMap) && q.op_flags == abi::kDevMapPlatform) {
            if (q.aux[0] > 0) return r = abi::kErrNoEnt, true;
            auto* info = reinterpret_cast<abi::PlatformDevInfo*>(static_cast<uintptr_t>(q.addr));
            *info = {};
            info->mmio_va = reinterpret_cast<uintptr_t>(regs);
            info->mmio_size = kMmioBytes;
            info->kind = abi::kPlatformMaliBifrost;
            return r = 0, true;
        }
        if (q.opcode == uint8_t(abi::OpCode::kDmaAlloc)) {
            const uint64_t bytes = (q.len + 4095u) & ~4095ull;
            void* p = mmap(reinterpret_cast<void*>(dma_next), bytes, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p != reinterpret_cast<void*>(dma_next)) return r = abi::kErrNoMem, true;
            *reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(q.aux[0])) = dma_next;
            *reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(q.aux[1])) = dma_next;
            line("A %011" PRIx64 " %" PRIx64 "\n", dma_next, bytes);
            dma_next += bytes;
            return r = 0, true;
        }
        return false;
    };
    static abi::IoRing ring{};
    usr::ring_init(ring);
    static fb::FbDev display{};
    display.fb_dma = kDmaBase + (8u << 20); // scanout in the same 1 GiB region, over two 2 MiB blocks
    display.vram_bytes = 640u * 480u * 4u * 2u;
    fb::attach_mali_bifrost(ring, display);
    CHECK(display.pipe_raster_clear != nullptr);
    if (!display.pipe_raster_clear) fprintf(stderr, "%s", fake::log.c_str());
    if (display.pipe_raster_clear) {
        static std::vector<uint32_t> pixels(640u * 480u);
        gpu::pipe::State st{};
        st.ncolor = 1;
        st.color[0].mem = {reinterpret_cast<uintptr_t>(pixels.data()), pixels.size() * 4u};
        st.color[0].width = 640, st.color[0].height = 480, st.color[0].pitch = 2560;
        st.color[0].fmt = abi::PipeFmt::kB8G8R8A8Unorm;
        gpu::pipe::Clear cl{};
        cl.mask = abi::kPipeClearColor;
        cl.color[0] = 0.25f, cl.color[1] = 0.5f, cl.color[2] = 0.75f, cl.color[3] = 1.0f;
        CHECK(display.pipe_raster_clear(&display, st, cl) == fb::FbDev::RasterResult::kSubmitted);
        display.hw_wait_idle(&display);
    }
    if (regs[0x2400 / 4] | regs[0x2404 / 4]) dump_tables();
    if (dma_next != kDmaBase) dump_words(kDmaBase + 0x7000u, 0x1000u);
    if (argc > 2 && std::string(argv[1]) == "--record") {
        FILE* f = fopen(argv[2], "w");
        CHECK(f && fwrite(out.data(), 1, out.size(), f) == out.size());
        if (f) fclose(f);
    } else if (argc > 1) {
        std::string want;
        if (FILE* f = fopen(argv[1], "r")) {
            char buf[4096];
            for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) want.append(buf, n);
            fclose(f);
        }
        CHECK(!want.empty());
        size_t a = 0, b = 0, ln = 1;
        while (a < out.size() && b < want.size()) {
            const size_t ea = out.find('\n', a), eb = want.find('\n', b);
            if (out.compare(a, ea - a, want, b, eb - b) != 0) {
                fprintf(stderr, "line %zu: got '%s' want '%s'\n", ln, out.substr(a, ea - a).c_str(),
                        want.substr(b, eb - b).c_str());
                CHECK(false);
                break;
            }
            a = ea + 1, b = eb + 1, ++ln;
        }
        CHECK(a >= out.size() && b >= want.size());
    }
    return fake::result("mali-bifrost trace");
}
