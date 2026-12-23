// Host test of the Valhall CSF driver core against the GPU/firmware model: bring-up, queues, faults and recovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "model.h"

#include "drivers/mali-valhall/device.cc"

#include <fstream>
#include <iterator>

namespace csf = fb::valhall::csf;
namespace cs = fb::valhall::cs;
using fb::valhall::Device;
using fb::valhall::kMapReadOnly;
using fb::valhall::kMapUncached;

namespace {

// Synthetic firmware image of the documented container format, built here
struct ImageBuilder {
    std::vector<uint8_t> b;
    struct Payload {
        size_t at;
        std::vector<uint8_t> data;
        bool length; // the second word is the length, not the end
    };
    std::vector<Payload> payloads;

    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
    }
    void header() {
        u32(csf::kImageMagic);
        b.push_back(0), b.push_back(0), b.push_back(0), b.push_back(0); // minor, major, padding
        u32(0x12345678u);
        u32(0);
        u32(0); // size, patched in finish()
    }
    void section(uint32_t flags, uint32_t va, uint32_t va_end, std::vector<uint8_t> data, const char* name) {
        std::string n(name);
        while (n.size() % 4) n.push_back('\0');
        const uint32_t bytes = uint32_t(4 + 20 + n.size());
        u32(csf::kEntryInterface | bytes << 8 | csf::kEntryOptional * 0);
        u32(flags), u32(va), u32(va_end);
        payloads.push_back({b.size(), std::move(data), false});
        u32(0), u32(0);
        b.insert(b.end(), n.begin(), n.end());
    }
    void build_info(const char* text) {
        u32(csf::kEntryBuildInfo | 12u << 8);
        payloads.push_back({b.size(), std::vector<uint8_t>(text, text + strlen(text)), true});
        u32(0), u32(0);
    }
    void entry(uint32_t type, bool optional) { u32(type | 8u << 8 | (optional ? csf::kEntryOptional : 0)), u32(0); }
    std::vector<uint8_t> finish() {
        const uint32_t size = uint32_t(b.size());
        memcpy(&b[16], &size, 4);
        for (auto& [at, data, length] : payloads) {
            const uint32_t start = uint32_t(b.size()), end = length ? uint32_t(data.size()) : uint32_t(start + data.size());
            b.insert(b.end(), data.begin(), data.end());
            while (b.size() % 4) b.push_back(0);
            memcpy(&b[at], &start, 4);
            memcpy(&b[at + 4], &end, 4);
        }
        return b;
    }
};

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = uint8_t(seed + i * 7);
    return v;
}

std::vector<uint8_t> good_image() {
    ImageBuilder ib;
    ib.header();
    ib.section(csf::kSecRead | csf::kSecExec | csf::kSecCacheCached, 0, 0x3000, pattern(0x2800, 1), "code");
    ib.section(csf::kSecRead | csf::kSecWrite | csf::kSecCacheCached | csf::kSecZero, 0x10000, 0x12000, pattern(0x80, 9), "data");
    ib.section(csf::kSecRead | csf::kSecWrite | csf::kSecProtected, 0x20000, 0x21000, {}, "prot");
    ib.section(csf::kSecRead | csf::kSecWrite | csf::kSecShared | csf::kSecZero, csf::kSharedRegionStart,
               csf::kSharedRegionStart + model::kSharedBytes, {}, "shared");
    ib.entry(csf::kEntryTraceBuffer, true);
    ib.entry(7, true);
    ib.build_info("git_sha: 0123abcd");
    return ib.finish();
}

void parser() {
    auto img = good_image();
    csf::Image im;
    CHECK(csf::parse_image(img.data(), img.size(), im) == csf::ImageError::kNone);
    CHECK(im.sections.size() == 3); // the protected one is left out
    CHECK(im.shared == 2);
    CHECK(im.version_hash == 0x12345678u);
    CHECK(im.sections[0].bytes() == 0x3000 && im.sections[0].data_end - im.sections[0].data == 0x2800);
    CHECK(std::string(reinterpret_cast<const char*>(&img[im.sections[0].name]), 4) == "code");
    CHECK(im.build_info_len == 17 && memcmp(&img[im.build_info], "git_sha: ", 9) == 0);

    const auto bad = [](std::vector<uint8_t> v, csf::ImageError want) {
        csf::Image x;
        const auto got = csf::parse_image(v.data(), v.size(), x);
        if (got != want) fprintf(stderr, "parse: got %u want %u\n", unsigned(got), unsigned(want));
        CHECK(got == want);
    };
    bad({img.begin(), img.begin() + 10}, csf::ImageError::kShort);
    auto v = img;
    v[0] ^= 1;
    bad(v, csf::ImageError::kMagic);
    v = img, v[5] = 1;
    bad(v, csf::ImageError::kVersion);
    v = img, v.resize(40);
    bad(v, csf::ImageError::kTruncated);
    v = img, v[20 + 8] = 0x34; // va_end of "code" below its data size
    v[20 + 9] = 0x12, v[20 + 10] = 0, v[20 + 11] = 0;
    bad(v, csf::ImageError::kSection);
    v = img, v[20 + 4 + 2] |= 0x40; // flag bit 22
    bad(v, csf::ImageError::kFlags);
    ImageBuilder nb;
    nb.header();
    nb.section(csf::kSecRead | csf::kSecExec, 0, 0x1000, pattern(16, 0), "code");
    bad(nb.finish(), csf::ImageError::kNoShared);
    ImageBuilder ub;
    ub.header();
    ub.entry(7, false);
    bad(ub.finish(), csf::ImageError::kEntry);
}

// A real image, read only from outside the tree, when given
void real_image(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        printf("csf_test: SKIP real image check: %s not readable\n", path);
        return;
    }
    std::vector<uint8_t> img((std::istreambuf_iterator<char>(f)), {});
    csf::Image im;
    const auto e = csf::parse_image(img.data(), img.size(), im);
    CHECK(e == csf::ImageError::kNone);
    printf("csf_test: %s: format %u.%u, %zu sections, shared %d\n", path, im.major, im.minor, im.sections.size(), im.shared);
    for (const auto& s : im.sections)
        printf("  va %08x-%08x data %6u flags %08x %.*s\n", s.va, s.va_end, s.data_end - s.data, s.flags,
               int(strnlen(reinterpret_cast<const char*>(&img[s.name]), s.name_len)), &img[s.name]);
    if (im.build_info_len) printf("  %.*s\n", int(im.build_info_len), &img[im.build_info]);
}

struct Rig {
    abi::IoRing ring{};
    model::Gpu gpu;
    Device dev;
    uint32_t mmio_dummy = 0;

    Rig() {
        model::g_gpu = &gpu;
        usr::ring_init(ring);
        fake::device = [this] { gpu.tick(); };
        dev.ring = &ring;
        dev.mmio.base = &mmio_dummy;
        dev.mmio_bytes = 0x200000;
        dev.clock_hz = 200000000;
    }
    ~Rig() {
        dev.shutdown();
        fake::device = nullptr;
    }

    bool up() {
        if (!dev.probe() || !dev.reset() || !dev.power_l2() || !dev.init_vms()) return false;
        auto img = good_image();
        auto* copy = static_cast<uint8_t*>(usr::malloc(img.size()));
        memcpy(copy, img.data(), img.size());
        return dev.load_firmware(copy, img.size()) && dev.boot();
    }
};

void bring_up() {
    Rig r;
    CHECK(r.dev.probe());
    CHECK(r.dev.info.shader_cores() == 4);
    CHECK(fb::mali_common::gpu_arch_major(r.dev.info.gpu_id) == 10 && fb::mali_common::gpu_arch_minor(r.dev.info.gpu_id) == 8);
    const bool up = r.up();
    CHECK(up);
    if (!up) return (void)fprintf(stderr, "error: %s\n", r.dev.error);
    CHECK(r.gpu.resets == 1 && r.gpu.boots == 1);
    CHECK(r.gpu.regs[fb::valhall::kGpuCoherencyProtocol] == fb::valhall::kCoherencyNone);
    CHECK(r.gpu.regs[fb::mali_common::kL2ReadyLo] == 1);

    // Both address spaces: AArch64 4K, 48-bit input range, page walks write-back
    for (uint32_t as : {0u, 1u}) {
        CHECK(r.gpu.as[as].updates >= 1);
        CHECK(r.gpu.as[as].live_transcfg == (6u | 7u << 6 | 2u << 24 | 1u << 30));
        CHECK((r.gpu.as[as].live_memattr & 0xFF) == 0x8Fu);       // write-back, read and write allocate
        CHECK(((r.gpu.as[as].live_memattr >> 8) & 0xFF) == 0x4Cu); // non-cached
    }

    // Sections at their MCU addresses with their contents and rights
    const auto code = pattern(0x2800, 1), data = pattern(0x80, 9);
    bool same = true;
    for (uint32_t i = 0; i < code.size(); ++i) {
        uint8_t b = 0;
        same &= r.gpu.rd(0, i, b) && b == code[i];
    }
    CHECK(same);
    uint8_t b = 0xFF;
    CHECK(r.gpu.rd(0, 0x2800, b) && b == 0); // the rest of the last page
    CHECK(!r.gpu.walk(0, 0x1000, true));      // code is read only
    CHECK(r.gpu.walk(0, 0x1000, false, true)); // and executable
    CHECK(r.gpu.rd(0, 0x10000 + 0x7F, b) && b == data[0x7F]);
    CHECK(r.gpu.walk(0, 0x11FFC, true));
    CHECK(!r.gpu.walk(0, 0x10000, false, true)); // data is not executable
    CHECK(!r.gpu.walk(0, 0x20000, false));       // the protected section is not mapped
    CHECK(r.gpu.walk(0, csf::kSharedRegionStart + model::kSharedBytes - 4, true));

    // Global interface set up and acknowledged
    CHECK(r.dev.iface_version == model::kIfaceVersion);
    CHECK(r.dev.group_slots() == model::kGroups);
    CHECK(r.dev.cs_regs == model::kCsRegs && r.dev.scoreboards == model::kScoreboards);
    const auto in = r.dev.glb_in(), out = r.dev.glb_out();
    CHECK(in.rd64(csf::glb::kCoreEnMask) == r.gpu.shader_present);
    CHECK(in.rd(csf::glb::kProgressTimer) == uint32_t((5ull * 500 * 1024 * 1024) >> 10));
    // 10 ms at 200 MHz in units of 1024 cycles, rounded up, with the GPU counter as the source
    CHECK(in.rd(csf::glb::kPoweroffTimer) == (1954u | csf::glb::kTimerSourceGpuCounter));
    CHECK(in.rd(csf::glb::kIdleTimer) == (157u | csf::glb::kTimerSourceGpuCounter));
    CHECK((in.rd(csf::glb::kReq) & (csf::glb::kIdleEn | csf::glb::kCounterEn)) == (csf::glb::kIdleEn | csf::glb::kCounterEn));
    CHECK(((in.rd(csf::glb::kReq) ^ out.rd(csf::glb::kAck)) & csf::glb::kReqMask) == 0);
    CHECK(r.gpu.regs[fb::mali_common::kJobIrqMask] == ~0u);

    CHECK(r.dev.ping());
    CHECK(r.gpu.pings == 1);
    CHECK(r.dev.ping());
    CHECK(r.gpu.pings == 2);
}

// Buffer object larger than one DMA chunk, at one contiguous GPU address
void memory() {
    Rig r;
    CHECK(r.up());
    fb::valhall::Bo bo;
    CHECK(r.dev.alloc(r.dev.gpu_vm, 3u << 20, 0, bo));
    CHECK(bo.count == 3 && bo.va % (2u << 20) == 0);
    bool ok = true;
    for (uint64_t off = 0; off < bo.bytes; off += 4096) {
        *reinterpret_cast<uint32_t*>(bo.at(off, 4)) = uint32_t(off);
        uint32_t v = 0;
        ok &= r.gpu.rd(1, bo.va + off, v) && v == uint32_t(off);
    }
    CHECK(ok);
    const uint32_t locks = r.gpu.as[1].locks;
    const uint64_t va = bo.va;
    r.dev.free(r.dev.gpu_vm, bo);
    CHECK(!r.gpu.walk(1, va, false) && r.gpu.as[1].locks == locks + 1);
    CHECK(bo.va == 0 && bo.chunks == nullptr);

    // Memory above what the MMU can address is refused
    const uint32_t features = r.dev.info.mmu_features;
    r.dev.info.mmu_features = (features & 0xFFu) | 20u << 8;
    CHECK(!r.dev.alloc(r.dev.gpu_vm, 4096, 0, bo) && bo.chunks == nullptr);
    r.dev.info.mmu_features = features;

    // Zero copy: scattered pages (as of a user buffer) at one GPU range
    std::vector<fb::valhall::Bo> pages(5);
    std::vector<uint64_t> pa;
    for (auto& p : pages) {
        CHECK(r.dev.alloc(r.dev.mcu_vm, 4096, 0, p));
        pa.push_back(p.chunks[0].pa);
    }
    std::swap(pa[1], pa[3]);
    const uint64_t at = r.dev.gpu_vm.va.alloc(5 * 4096);
    CHECK(r.dev.map_pages(r.dev.gpu_vm, at, pa.data(), pa.size(), 0));
    CHECK(r.gpu.wr(1, at + 3 * 4096 + 8, 0xABCDu));
    CHECK(*reinterpret_cast<uint32_t*>(pages[1].at(8, 4)) == 0xABCDu);
    r.dev.unmap(r.dev.gpu_vm, at, 5 * 4096);
    CHECK(!r.gpu.walk(1, at, false));
    r.dev.gpu_vm.va.release(at, 5 * 4096);
    for (auto& p : pages) r.dev.free(r.dev.mcu_vm, p);
}

// A command stream buffer: stores value at dst, then optional extra words
uint64_t stream(Device& dev, fb::valhall::Bo& bo, uint64_t dst, uint32_t value, std::vector<uint64_t> extra = {}) {
    std::vector<uint64_t> w = extra;
    w.push_back(cs::move48(0, dst));
    w.push_back(cs::move32(2, value));
    w.push_back(cs::store_multiple(2, 0, 1, 0));
    if (!bo.va) (void)dev.alloc(dev.gpu_vm, 4096, kMapReadOnly, bo);
    memcpy(bo.at(0, w.size() * 8), w.data(), w.size() * 8);
    return w.size() * 8;
}

void submissions() {
    Rig r;
    CHECK(r.up());
    fb::valhall::Group* g = r.dev.create_group(2, 4096);
    CHECK(g != nullptr);
    if (!g) return;
    CHECK(g->running && g->csg == 0);
    const uint32_t csg_req = r.gpu.mcu_rd(r.gpu.csg_in_addr(0, csf::csg::kReq));
    CHECK((csg_req & csf::csg::kStateMask) == csf::csg::kStateStart);
    CHECK(r.gpu.mcu_rd(r.gpu.csg_in_addr(0, csf::csg::kConfig)) == 1); // AS 1
    CHECK(r.gpu.mcu_rd64(r.gpu.csg_in_addr(0, csf::csg::kAllowCompute)) == r.gpu.shader_present);
    CHECK(r.gpu.mcu_rd(r.gpu.csg_in_addr(0, csf::csg::kEndpointReq)) == (4u | 4u << 8 | 1u << 16));
    CHECK(r.gpu.mcu_rd64(r.gpu.csg_in_addr(0, csf::csg::kSuspendBuf)) == g->suspend.va && g->suspend.bytes >= model::kSuspendSize);
    CHECK(r.gpu.cs[0][0].started && r.gpu.cs[0][1].started && !r.gpu.cs[0][2].started);
    CHECK(((r.gpu.mcu_rd(r.gpu.cs_in_addr(0, 1, csf::csi::kConfig)) >> 8) & 0xFF) == 1);

    fb::valhall::Bo target, cmd;
    CHECK(r.dev.alloc(r.dev.gpu_vm, 4096, kMapUncached, target));
    const uint64_t bytes = stream(r.dev, cmd, target.va + 16, 0x1234);
    const uint64_t s1 = r.dev.submit(*g, 0, cmd.va, uint32_t(bytes));
    CHECK(s1 == 1);
    CHECK(r.dev.wait(*g, 0, s1, 100));
    CHECK(*reinterpret_cast<uint32_t*>(target.at(16, 4)) == 0x1234);
    CHECK(r.dev.completed(*g, 0) == 1);

    // More than one ring's worth: the ring wraps
    bool ok = true;
    for (uint32_t i = 0; i < 200; ++i) {
        stream(r.dev, cmd, target.va + 32, i);
        const uint64_t s = r.dev.submit(*g, 1, cmd.va, uint32_t(bytes));
        ok &= s == i + 1 && r.dev.wait(*g, 1, s, 100) && *reinterpret_cast<uint32_t*>(target.at(32, 4)) == i;
    }
    CHECK(ok);
    CHECK(r.dev.completed(*g, 1) == 200);
    CHECK(r.gpu.cs[0][1].executed > 200 * 8);

    // The instruction words of the ring: flush id register, CALL of the stream, fence add, padding to 64 bytes
    const auto& q = g->queues[0];
    std::vector<uint64_t> ring(8);
    memcpy(ring.data(), q.ring.at(0, 64), 64);
    CHECK(ring[1] == cs::flush_cache2(3, 3, 2, 0, 94, 0));
    CHECK(ring[2] == cs::move48(92, cmd.va) && ring[5] == cs::call(92, 94));
    std::vector<uint64_t> ring2(16);
    memcpy(ring2.data(), q.ring.at(0, 128), 128);
    CHECK(ring2[8] == cs::flush_cache2(1, 1, 0, 0, 94, 0));
    CHECK(ring2[12] == cs::sync_add64(92, 94, cs::kScopeSystem, 0, 0, true) && ring2[13] == cs::error_barrier());
    CHECK(ring2[14] == cs::nop() && ring2[15] == cs::nop());

    r.dev.free(r.dev.gpu_vm, target);
    r.dev.free(r.dev.gpu_vm, cmd);
    r.dev.destroy_group(g);
    CHECK(r.dev.groups.size() == 0);
    CHECK(!r.gpu.cs[0][0].started);
}

void faults_and_hangs() {
    Rig r;
    CHECK(r.up());
    fb::valhall::Group* g = r.dev.create_group(1, 4096);
    CHECK(g != nullptr);
    if (!g) return;
    fb::valhall::Bo target, cmd, bad, hang;
    CHECK(r.dev.alloc(r.dev.gpu_vm, 4096, kMapUncached, target));
    const uint64_t bytes = stream(r.dev, cmd, target.va, 7);

    // The firmware changes its data section; a reset restores it from the image
    CHECK(r.gpu.wr(0, 0x10004, 0xDEADBEEFu));

    // Store to an unmapped address: MMU fault on AS 1, the stream is fatal, the device recovers by a reset
    const uint64_t bad_bytes = stream(r.dev, bad, 0x7F0000000000ull, 1);
    const uint64_t s1 = r.dev.submit(*g, 0, bad.va, uint32_t(bad_bytes));
    CHECK(!r.dev.wait(*g, 0, s1, 100));
    CHECK(r.dev.faults >= 1 && r.dev.resets == 1 && r.gpu.boots == 2);
    CHECK(r.gpu.last_fault_va == 0x7F0000000000ull);
    CHECK(r.dev.mmu_fault_as == 1 && r.dev.mmu_fault_addr == 0x7F0000000000ull);
    CHECK(fb::mali_common::as_fault_exception(r.dev.mmu_fault_status) == model::kExceptionTranslation);
    CHECK(g->running && !g->fatal);
    CHECK(!r.dev.wait(*g, 0, s1, 1)); // stays failed
    uint32_t restored = 0;
    const auto data = pattern(8, 9);
    CHECK(r.gpu.rd(0, 0x10004, restored) && memcmp(&restored, &data[4], 4) == 0);
    const uint64_t s2 = r.dev.submit(*g, 0, cmd.va, uint32_t(bytes));
    CHECK(s2 == 2 && r.dev.wait(*g, 0, s2, 100));
    CHECK(*reinterpret_cast<uint32_t*>(target.at(0, 4)) == 7);

    // A wait that never ends: the fence times out, the reset drops it, later work runs
    const uint64_t hang_bytes = stream(r.dev, hang, target.va + 8, 9,
                                       {cs::move48(4, target.va + 64), cs::move48(6, 1), cs::sync_wait64(4, 6, cs::Cond::kGreater)});
    const uint64_t s3 = r.dev.submit(*g, 0, hang.va, uint32_t(hang_bytes));
    CHECK(!r.dev.wait(*g, 0, s3, 50));
    CHECK(r.dev.resets == 2 && r.gpu.boots == 3);
    CHECK(*reinterpret_cast<uint32_t*>(target.at(8, 4)) == 0);
    *reinterpret_cast<uint32_t*>(target.at(0, 4)) = 0;
    const uint64_t s4 = r.dev.submit(*g, 0, cmd.va, uint32_t(bytes));
    CHECK(s4 == 4 && r.dev.wait(*g, 0, s4, 100));
    CHECK(*reinterpret_cast<uint32_t*>(target.at(0, 4)) == 7);

    // Unknown instruction
    fb::valhall::Bo junk;
    stream(r.dev, junk, target.va, 1, {0xFEull << 56});
    const uint64_t s5 = r.dev.submit(*g, 0, junk.va, 32);
    CHECK(!r.dev.wait(*g, 0, s5, 100));
    CHECK(r.dev.resets == 3);

    for (auto* bo : {&target, &cmd, &bad, &hang, &junk}) r.dev.free(r.dev.gpu_vm, *bo);

    // The firmware does not come up again
    r.gpu.fail_boot = true;
    CHECK(!r.dev.recover());
    CHECK(r.dev.error && std::string(r.dev.error) == "MCU boot timeout");
}

} // namespace

int main(int argc, char** argv) {
    parser();
    CHECK(fake::dma_bytes == 0);
    if (argc > 1) real_image(argv[1]);
    bring_up();
    memory();
    submissions();
    faults_and_hangs();
    CHECK(fake::dma_bytes == 0); // all DMA memory returned
    return fake::result("mali-valhall csf");
}
