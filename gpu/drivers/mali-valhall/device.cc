// Arm Mali Valhall CSF device: bring-up, GPU memory and address spaces, firmware, command stream queues and fences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/mali-valhall/device.h"

#include "common/ring_client.h"
#include "drivers/common/firmware.h"
#include "drivers/mali-common/power.h"
#include "drivers/mali-valhall/cs.h"

namespace fb::valhall {

namespace mc = mali_common;
using csf::Block;

namespace {

constexpr uint32_t kMcuAs = 0, kGpuAs = 1;
constexpr uint64_t kGpuVaStart = 0x01000000u;
constexpr uint32_t kTableBlock = 64u * 1024u; // page table pages come from blocks of this size
constexpr uint32_t kChunkMax = abi::kDmaAllocMaxPages * 4096u;
constexpr uint32_t kSyncBytes = 16;  // seqno, status, pad
constexpr uint32_t kIfaceBytes = 8192; // ring buffer input page, output page
// Timer values of panthor_fw.c: power-off and idle hysteresis, progress timeout in units of 1024 cycles
constexpr uint32_t kPoweroffUs = 10000, kIdleUs = 800;
constexpr uint32_t kProgressTimeout = uint32_t((5ull * 500 * 1024 * 1024) >> 10);

inline void barrier() {
#if defined(__aarch64__)
    asm volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

constexpr uint64_t pte_attrs(uint32_t flags) {
    uint64_t a = mc::kPteAccess | mc::kPteUnpriv;
    a |= (flags & kMapUncached) ? mc::pte_attr_index(1) | mc::kPteShOuter : mc::pte_attr_index(0) | mc::kPteShInner;
    if (flags & kMapReadOnly) a |= mc::kPteReadOnly;
    if (!(flags & kMapExec)) a |= mc::kPteNoExec;
    return a;
}

// Slot 0 write-back, slot 1 non-cached; inner shareability as Mali defines it without coherency (panthor_mmu.c)
constexpr uint64_t kMemattr =
    uint64_t(mc::kMemattrWriteBack | mc::memattr_alloc(true, true) | mc::kMemattrShMidgardInner) |
    uint64_t(mc::kMemattrNonCached | mc::memattr_alloc(false, false) | mc::kMemattrShMidgardInner) << 8;

} // namespace

void Device::sleep(uint32_t ms) const { usr::sleep_ms(*ring, ms); }
uint64_t Device::now_us() const { return usr::clock_us(*ring); }

bool Device::probe() {
    const uint32_t id = mmio.rd(kGpuId);
    if (id == 0 || id == ~0u || mc::gpu_arch_major(id) < 10) return error = "not a CSF GPU", false;
    info.gpu_id = id;
    info.l2_features = mmio.rd(kL2Features);
    info.core_features = mmio.rd(kCoreFeatures);
    info.tiler_features = mmio.rd(kTilerFeatures);
    info.mem_features = mmio.rd(kMemFeatures);
    info.mmu_features = mmio.rd(kMmuFeatures);
    info.as_present = mmio.rd(kAsPresent);
    info.csf_id = mmio.rd(kGpuCsfId);
    info.thread_max_threads = mmio.rd(kGpuThreadMaxThreads);
    info.thread_max_workgroup = mmio.rd(kGpuThreadMaxWorkgroup);
    info.thread_features = mmio.rd(kGpuThreadFeatures);
    for (uint32_t i = 0; i < 4; ++i) info.texture_features[i] = mmio.rd(kGpuTextureFeatures0 + 4 * i);
    info.coherency_features = mmio.rd(kGpuCoherencyFeatures);
    info.shader_present = mmio.rd64(kShaderPresentLo);
    info.tiler_present = mmio.rd64(kTilerPresentLo);
    info.l2_present = mmio.rd64(kL2PresentLo);
    if (!(info.as_present & 3u)) return error = "address spaces 0 and 1 missing", false;
    if (mc::mmu_va_bits(info.mmu_features) < 48) return error = "page tables of fewer than 48 VA bits", false;
    if (!info.shader_present || !info.l2_present) return error = "no cores", false;
    return true;
}

bool Device::reset() {
    mmio.wr(kGpuIrqMask, 0), mmio.wr(kJobIrqMask, 0), mmio.wr(kMmuIrqMask, 0);
    mmio.wr(kGpuIrqClear, ~0u), mmio.wr(kJobIrqClear, ~0u), mmio.wr(kMmuIrqClear, ~0u);
    mmio.wr(kGpuCommand, kGpuCmdSoftReset);
    const auto pause = [this] { sleep(1); };
    if (mc::wait_gpu_irq(mmio, kGpuIrqResetCompleted, 256u * 500u, pause)) return true;
    mmio.wr(kGpuCommand, kGpuCmdHardReset);
    if (mc::wait_gpu_irq(mmio, kGpuIrqResetCompleted, 256u * 500u, pause)) return true;
    return error = "reset timeout", false;
}

bool Device::power_l2() {
    // No dma-coherent in the RK3588 device tree: the GPU does not snoop the CPU caches.
    mmio.wr(kGpuCoherencyProtocol, kCoherencyNone);
    const uint64_t mask = info.l2_present;
    for (uint32_t i = 0; i < 1000 && (mmio.rd64(kL2PwrtransLo) & mask); ++i) sleep(1);
    mmio.wr64(kL2PwronLo, mask);
    for (uint32_t i = 0; i < 1000; ++i) {
        if ((mmio.rd64(kL2ReadyLo) & mask) == mask) return true;
        sleep(1);
    }
    return error = "L2 power-up timeout", false;
}

bool Device::dma(uint32_t bytes, Chunk& out) const {
    uint64_t pa = 0, va = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, abi::kDmaWc, 160);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    q.aux[1] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(*ring, q) != 0 || !pa || !va) return false;
    out = {reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)), pa, bytes};
    __builtin_memset(out.cpu, 0, bytes);
    return true;
}

bool Device::table_page(void* ctx, mc::TablePage& out) {
    auto& d = *static_cast<Device*>(ctx);
    if (d.tables.empty() || d.table_free + 4096u > d.tables.back().bytes) {
        Chunk c;
        if (!d.dma(kTableBlock, c)) return false;
        if (!d.tables.push(c)) {
            (void)usr::ring_call(*d.ring, usr::make_sqe(abi::OpCode::kUnmap, 0, reinterpret_cast<uintptr_t>(c.cpu), c.bytes, 0, 162));
            return false;
        }
        d.table_free = 0;
    }
    const Chunk& t = d.tables.back();
    out = {reinterpret_cast<uint64_t*>(t.cpu + d.table_free), t.pa + d.table_free};
    d.table_free += 4096u;
    return true;
}

bool Device::as_cmd(uint32_t as, uint32_t cmd) {
    if (!mc::as_wait(mmio, as, 100000)) return false;
    return mc::as_command(mmio, as, cmd, 100000);
}

bool Device::bind(Vm& vm, uint32_t as) {
    const uint64_t transcfg = mc::kTranscfgAarch64_4k | mc::kTranscfgPtwMemattrWb | mc::kTranscfgPtwReadAlloc |
                              mc::transcfg_ina_bits(55 - mc::mmu_va_bits(info.mmu_features));
    mc::as_setup(mmio, as, vm.pt.root_bus(), kMemattr, transcfg);
    vm.as = int32_t(as);
    vm.faulted = false;
    return as_cmd(as, mc::kAsCmdUpdate) || (error = "AS update timeout", false);
}

// New entries and removed ones reach the MMU: lock the range, flush it with the caches (this also unlocks it)
bool Device::flush_range(Vm& vm, uint64_t va, uint64_t bytes) {
    barrier();
    if (vm.as < 0 || !bytes) return true;
    const uint32_t as = uint32_t(vm.as);
    mmio.wr64(mc::as_reg(as, mc::kAsLockaddrLo), mc::lock_region(va, bytes));
    return as_cmd(as, mc::kAsCmdLock) && as_cmd(as, mc::kAsCmdFlushMem);
}

bool Device::init_vms() {
    if (!mcu_vm.pt.init(table_page, nullptr, this) || !gpu_vm.pt.init(table_page, nullptr, this))
        return error = "page tables", false;
    if (!mcu_vm.va.init(csf::kSharedRegionStart, csf::kSharedRegionBytes) ||
        !gpu_vm.va.init(kGpuVaStart, (1ull << 48) - kGpuVaStart))
        return error = "address space", false;
    return bind(mcu_vm, kMcuAs) && bind(gpu_vm, kGpuAs);
}

bool Device::alloc(Vm& vm, uint64_t bytes, uint32_t flags, Bo& out) {
    out = Bo{};
    out.bytes = (bytes + 4095u) & ~4095ull;
    out.va = vm.va.alloc(out.bytes, out.bytes >= (2u << 20) ? (2u << 20) : 4096u);
    return out.va && back(vm, flags, out);
}

bool Device::alloc_at(Vm& vm, uint64_t va, uint64_t bytes, uint32_t flags, Bo& out) {
    out = Bo{};
    out.va = va, out.bytes = (bytes + 4095u) & ~4095ull, out.fixed = true;
    return !(va & 4095u) && back(vm, flags, out);
}

// Memory for [bo.va, bo.va + bo.bytes) in chunks of at most kChunkMax; on failure bo is freed
bool Device::back(Vm& vm, uint32_t flags, Bo& bo) {
    bo.chunks = static_cast<Chunk*>(usr::malloc(sizeof(Chunk) * size_t((bo.bytes + kChunkMax - 1) / kChunkMax)));
    const uint64_t attrs = pte_attrs(flags);
    for (uint64_t off = 0; bo.chunks && off < bo.bytes;) {
        Chunk& c = bo.chunks[bo.count];
        const uint32_t n = uint32_t(bo.bytes - off < kChunkMax ? bo.bytes - off : kChunkMax);
        if (!dma(n, c)) break;
        ++bo.count;
        if ((c.pa + n - 1) >> mc::mmu_pa_bits(info.mmu_features)) break;
        if (!vm.pt.map(bo.va + off, c.pa, n, attrs)) break;
        off += n;
        if (off == bo.bytes) return flush_range(vm, bo.va, bo.bytes);
    }
    free(vm, bo);
    return false;
}

void Device::free(Vm& vm, Bo& bo) {
    if (bo.bytes && (bo.va || bo.fixed)) {
        unmap(vm, bo.va, bo.bytes);
        if (!bo.fixed) vm.va.release(bo.va, bo.bytes);
    }
    for (uint32_t i = 0; i < bo.count; ++i)
        (void)usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kUnmap, 0, reinterpret_cast<uintptr_t>(bo.chunks[i].cpu),
                                                  bo.chunks[i].bytes, 0, 161));
    usr::free(bo.chunks);
    bo = Bo{};
}

bool Device::map_pages(Vm& vm, uint64_t va, const uint64_t* pa, size_t count, uint32_t flags) {
    if (!vm.pt.map_pages(va, pa, count, pte_attrs(flags))) return false;
    return flush_range(vm, va, uint64_t(count) * 4096u);
}

void Device::unmap(Vm& vm, uint64_t va, uint64_t bytes) {
    vm.pt.unmap(va, bytes);
    (void)flush_range(vm, va, bytes);
}

bool Device::load_firmware(const uint8_t* img, size_t bytes) {
    image = const_cast<uint8_t*>(img), image_bytes = bytes;
    if (csf::parse_image(img, bytes, fwimg) != csf::ImageError::kNone) return error = "firmware image", false;
    if (!sections.resize(fwimg.sections.size())) return error = "memory", false;
    for (size_t i = 0; i < fwimg.sections.size(); ++i) {
        const csf::Section& s = fwimg.sections[i];
        uint32_t flags = 0;
        if (!(s.flags & csf::kSecWrite)) flags |= kMapReadOnly;
        if (s.flags & csf::kSecExec) flags |= kMapExec;
        if ((s.flags & csf::kSecCacheMask) != csf::kSecCacheCached) flags |= kMapUncached;
        mcu_vm.va.reserve(s.va, s.bytes());
        if (!alloc_at(mcu_vm, s.va, s.bytes(), flags, sections[i])) return error = "firmware section memory", false;
    }
    return load_sections(true);
}

// Initial contents of the sections; after a reset only the writable ones need them again
bool Device::load_sections(bool all) {
    for (size_t i = 0; i < fwimg.sections.size(); ++i) {
        const csf::Section& s = fwimg.sections[i];
        if (!all && !(s.flags & csf::kSecWrite)) continue;
        const uint32_t n = s.data_end - s.data;
        for (uint64_t off = 0; off < sections[i].bytes; off += 4096u) {
            uint8_t* dst = sections[i].at(off, 4096);
            if (!dst) return false;
            const uint32_t copy = off < n ? uint32_t(n - off < 4096u ? n - off : 4096u) : 0u;
            __builtin_memcpy(dst, image + s.data + off, copy);
            if (copy < 4096u && (s.flags & csf::kSecZero)) __builtin_memset(dst + copy, 0, 4096u - copy);
        }
    }
    barrier();
    return true;
}

bool Device::mcu_start() {
    mmio.wr(kJobIrqClear, ~0u);
    mmio.wr(kMcuControl, kMcuControlAuto);
    for (uint32_t i = 0; i < 1000; ++i) {
        if (mmio.rd(kJobIrqRawstat) & kJobIrqGlobal) {
            mmio.wr(kJobIrqClear, kJobIrqGlobal);
            return true;
        }
        sleep(1);
    }
    return error = mmio.rd(kMcuStatus) == kMcuStatusFatal ? "MCU fatal" : "MCU boot timeout", false;
}

void Device::mcu_stop() {
    mmio.wr(kMcuControl, kMcuControlDisable);
    for (uint32_t i = 0; i < 100 && mmio.rd(kMcuStatus) != kMcuStatusDisabled; ++i) sleep(1);
}

Block Device::block(uint32_t off) const {
    uint8_t* p = sections.size() > size_t(fwimg.shared) ? sections[size_t(fwimg.shared)].at(off, 4) : nullptr;
    return Block{p};
}

// An interface page by its MCU address, which has to lie in the shared section
Block Device::mcu_block(uint32_t mcu_va, uint32_t bytes) const {
    const Bo& shared = sections[size_t(fwimg.shared)];
    if (mcu_va < shared.va || mcu_va - shared.va >= shared.bytes) return Block{};
    return Block{shared.at(mcu_va - shared.va, bytes)};
}

bool Device::init_ifaces() {
    using namespace csf;
    const Block g = glb_control();
    if (!g || !(iface_version = g.rd(glb::kVersion))) return error = "firmware version 0", false;
    in_glb = mcu_block(g.rd(glb::kInputVa), glb::kInputBytes);
    out_glb = mcu_block(g.rd(glb::kOutputVa), glb::kOutputBytes);
    const uint32_t ngroups = g.rd(glb::kGroupNum), gstride = g.rd(glb::kGroupStride);
    if (!in_glb || !out_glb || ngroups < kMinGroups || ngroups > kMaxGroups) return error = "global interface", false;
    csg_ctl.clear(), csg_in.clear(), csg_out.clear(), cs_ctl.clear(), cs_in.clear(), cs_out.clear();
    for (uint32_t i = 0; i < ngroups; ++i) {
        const uint32_t off = kGroupControlOffset + i * gstride;
        const Block c = block(off), first = i ? csg_ctl[0] : c;
        if (!c || !block(off + csg::kControlBytes - 4)) return error = "group interface", false;
        const uint32_t n = c.rd(csg::kStreamNum), sstride = c.rd(csg::kStreamStride);
        if (n < kMinStreams || n > kMaxStreams) return error = "streams per group", false;
        if (c.rd(csg::kFeatures) != first.rd(csg::kFeatures) || n != first.rd(csg::kStreamNum) ||
            c.rd(csg::kSuspendSize) != first.rd(csg::kSuspendSize))
            return error = "groups differ", false;
        const Block in = mcu_block(c.rd(csg::kInputVa), csg::kInputBytes), out = mcu_block(c.rd(csg::kOutputVa), csg::kOutputBytes);
        if (!in || !out || !csg_ctl.push(c) || !csg_in.push(in) || !csg_out.push(out)) return error = "group interface", false;
        streams = n;
        for (uint32_t j = 0; j < n; ++j) {
            const Block s = block(off + kStreamControlOffset + j * sstride);
            if (!s || !block(off + kStreamControlOffset + j * sstride + csi::kControlBytes - 4)) return error = "stream interface", false;
            if (cs_ctl.size() && s.rd(csi::kFeatures) != cs_ctl[0].rd(csi::kFeatures)) return error = "streams differ", false;
            const Block si = mcu_block(s.rd(csi::kInputVa), csi::kInputBytes), so = mcu_block(s.rd(csi::kOutputVa), csi::kOutputBytes);
            if (!si || !so || !cs_ctl.push(s) || !cs_in.push(si) || !cs_out.push(so)) return error = "stream interface", false;
        }
    }
    cs_regs = csi::features_work_regs(cs_ctl[0].rd(csi::kFeatures));
    scoreboards = csi::features_scoreboards(cs_ctl[0].rd(csi::kFeatures));
    if (cs_regs < 16 || !scoreboards) return error = "stream features", false;
    return true;
}

// Timer value for the global interface: GPU cycles at the core clock in units of 1024
uint32_t Device::timer(uint32_t us) const {
    if (!clock_hz) return 0x7FFFFFFFu | csf::glb::kTimerSourceGpuCounter;
    const uint64_t v = (uint64_t(us) * clock_hz + (1000000ull << 10) - 1) / (1000000ull << 10);
    return uint32_t(v > 0x7FFFFFFFu ? 0x7FFFFFFFu : v) | csf::glb::kTimerSourceGpuCounter;
}

bool Device::glb_request(uint32_t mask, uint32_t timeout_ms) {
    csf::toggle(in_glb, csf::glb::kReq, out_glb, csf::glb::kAck, mask);
    mmio.wr(doorbell(kGlobalDoorbell), 1);
    const uint64_t end = now_us() + uint64_t(timeout_ms) * 1000u;
    while (!csf::acked(in_glb, csf::glb::kReq, out_glb, csf::glb::kAck, mask)) {
        if (now_us() >= end) return error = "global request timeout", false;
        sleep(1);
    }
    return true;
}

bool Device::init_global() {
    using namespace csf::glb;
    in_glb.wr64(kCoreEnMask, info.shader_present);
    in_glb.wr(kPoweroffTimer, timer(kPoweroffUs));
    in_glb.wr(kProgressTimer, kProgressTimeout);
    in_glb.wr(kIdleTimer, timer(kIdleUs));
    uint32_t irqs = kCfgAllocEn | kPing | kCfgProgressTimer | kCfgPoweroffTimer | kIdleEn | kIdle;
    if (iface_version >= csf::version(4, 1, 0)) irqs |= kStateMask;
    in_glb.wr(kAckIrqMask, irqs);
    csf::update(in_glb, kReq, kIdleEn | kCounterEn, kIdleEn | kCounterEn);
    return glb_request(kCfgAllocEn | kCfgPoweroffTimer | kCfgProgressTimer, 100);
}

bool Device::boot() {
    if (!mcu_start() || !init_ifaces() || !init_global()) return false;
    mmio.wr(kJobIrqMask, ~0u);
    mmio.wr(kMmuIrqMask, 0xFFFFu);
    mmio.wr(kGpuIrqMask, kGpuIrqFault | kGpuIrqProtmFault);
    return true;
}

bool Device::start() {
    if (!reset() || !power_l2() || !init_vms()) return false;
    uint8_t* img = nullptr;
    size_t n = 0;
    char name[48];
    abi::fmt_buf(name, sizeof(name), "arm/mali/arch%u.%u/mali_csffw.bin", mc::gpu_arch_major(info.gpu_id),
                 mc::gpu_arch_minor(info.gpu_id));
    {
        fw::Reader rd(*ring);
        if (!rd.load(name, &img, &n, csf::kImageHeaderBytes, 16u << 20)) return error = "firmware not found", false;
    }
    return load_firmware(img, n) && boot();
}

bool Device::flush_caches() {
    mmio.wr(kGpuIrqClear, kGpuIrqCleanCachesDone);
    mmio.wr(kGpuCommand, gpu_cmd_flush_caches(kCacheClean | kCacheInvalidate, kCacheClean | kCacheInvalidate, kCacheInvalidate));
    return mc::wait_gpu_irq(mmio, kGpuIrqCleanCachesDone, 256u * 100u, [this] { sleep(1); });
}

// Groups and queues

void Device::ring_csg_doorbells(uint32_t mask) {
    csf::toggle(in_glb, csf::glb::kDoorbellReq, out_glb, csf::glb::kDoorbellAck, mask);
    mmio.wr(doorbell(kGlobalDoorbell), 1);
}

bool Device::csg_request(uint32_t slot, uint32_t value, uint32_t mask, uint32_t timeout_ms) {
    csf::update(csg_in[slot], csf::csg::kReq, value, mask);
    ring_csg_doorbells(1u << slot);
    const uint64_t end = now_us() + uint64_t(timeout_ms) * 1000u;
    while (!csf::acked(csg_in[slot], csf::csg::kReq, csg_out[slot], csf::csg::kAck, mask)) {
        if (now_us() >= end) return error = "group request timeout", false;
        sleep(1);
    }
    return true;
}

Group* Device::create_group(uint32_t queues, uint32_t ring_bytes) {
    if (!queues || queues > streams || ring_bytes < 4096 || (ring_bytes & (ring_bytes - 1))) return nullptr;
    uint32_t slot = 0;
    for (; slot < group_slots(); ++slot) {
        bool used = false;
        for (Group* g : groups) used |= g->csg == slot;
        if (!used) break;
    }
    // Doorbell 0 is the global one; queues of slot s ring doorbell s + 1 (panthor_sched.c)
    if (slot == group_slots() || slot + 1 >= doorbells_in(mmio_bytes)) return nullptr;
    auto* g = static_cast<Group*>(usr::malloc(sizeof(Group)));
    if (!g) return nullptr;
    *g = Group{};
    g->csg = slot;
    g->queues.p = static_cast<Queue*>(usr::malloc(sizeof(Queue) * queues));
    for (uint32_t i = 0; g->queues.p && i < queues; ++i) g->queues.p[i] = Queue{};
    g->queues.n = g->queues.p ? queues : 0;
    bool ok = g->queues.p && groups.push(g) &&
              alloc(gpu_vm, uint64_t(queues) * kSyncBytes, kMapUncached, g->sync);
    const uint32_t suspend = csg_ctl[slot].rd(csf::csg::kSuspendSize);
    ok = ok && (!suspend || alloc(mcu_vm, suspend, 0, g->suspend));
    for (uint32_t i = 0; ok && i < queues; ++i) {
        Queue& q = g->queues[i];
        q.cs = i, q.doorbell = slot + 1;
        ok = alloc(gpu_vm, ring_bytes, kMapUncached | kMapReadOnly, q.ring) &&
             alloc(mcu_vm, kIfaceBytes, kMapUncached, q.iface);
    }
    if (!ok || !start_group(*g)) {
        destroy_group(g);
        return nullptr;
    }
    return g;
}

bool Device::start_group(Group& g) {
    using namespace csf;
    const uint32_t slot = g.csg;
    uint32_t mask = 0;
    for (Queue& q : g.queues) {
        const Block in = cs_in[slot * streams + q.cs], out = cs_out[slot * streams + q.cs];
        const Block rin{q.iface.at(0, 16)}, rout{q.iface.at(4096, 16)};
        rin.wr64(csi::kInsert, q.insert);
        rin.wr64(csi::kExtractIn, rout.rd64(csi::kExtract));
        in.wr64(csi::kRingbufBase, q.ring.va);
        in.wr(csi::kRingbufSize, uint32_t(q.ring.bytes));
        in.wr64(csi::kRingbufInput, q.iface.va);
        in.wr64(csi::kRingbufOutput, q.iface.va + 4096);
        in.wr(csi::kConfig, csi::config(0, q.doorbell));
        in.wr(csi::kAckIrqMask, ~0u);
        update(in, csi::kReq, csi::kIdleSyncWait | csi::kIdleEmpty | csi::kStateStart,
               csi::kIdleSyncWait | csi::kIdleEmpty | csi::kStateMask);
        (void)out;
        mask |= 1u << q.cs;
    }
    const Block in = csg_in[slot], out = csg_out[slot];
    const uint64_t cores = info.shader_present;
    const uint32_t n = info.shader_cores(), tilers = uint32_t(__builtin_popcountll(info.tiler_present));
    in.wr64(csg::kAllowCompute, cores);
    in.wr64(csg::kAllowFragment, cores);
    in.wr(csg::kAllowOther, uint32_t(info.tiler_present));
    const uint64_t ep = csg::endpoint_req(n, n, tilers, 0);
    if (iface_version >= version(4, 0, 0)) in.wr64(csg::kEndpointReq2, ep);
    else in.wr(csg::kEndpointReq, uint32_t(ep));
    in.wr(csg::kConfig, kGpuAs);
    in.wr64(csg::kSuspendBuf, g.suspend.va);
    in.wr64(csg::kProtmSuspendBuf, 0);
    in.wr(csg::kAckIrqMask, ~0u);
    toggle(in, csg::kDoorbellReq, out, csg::kDoorbellAck, mask);
    const uint32_t value = csg::kStateStart | ((out.rd(csg::kAck) ^ csg::kEndpointConfig) & csg::kEndpointConfig);
    if (!csg_request(slot, value, csg::kStateMask | csg::kEndpointConfig, 100)) return false;
    g.running = (out.rd(csg::kAck) & csg::kStateMask) == csg::kStateStart;
    return g.running || (error = "group did not start", false);
}

void Device::destroy_group(Group* g) {
    if (!g) return;
    if (g->running && g->csg < group_slots()) {
        for (Queue& q : g->queues)
            csf::update(cs_in[g->csg * streams + q.cs], csf::csi::kReq, csf::csi::kStateStop, csf::csi::kStateMask);
        (void)csg_request(g->csg, csf::csg::kStateTerminate, csf::csg::kStateMask, 100);
    }
    for (Queue& q : g->queues) {
        free(gpu_vm, q.ring);
        free(mcu_vm, q.iface);
    }
    free(gpu_vm, g->sync);
    free(mcu_vm, g->suspend);
    for (size_t i = 0; i < groups.size(); ++i)
        if (groups[i] == g) {
            groups[i] = groups.back();
            groups.pop();
            break;
        }
    usr::free(g->queues.p);
    usr::free(g);
}

// Ring instructions of one submission, padded to 64-byte lines (sequence after panthor_sched.c prepare_job_instrs);
// the clean after the call makes a passed fence mean the results are in memory, as panvk does at the end of its streams
uint64_t Device::submit(Group& g, uint32_t qi, uint64_t cs_va, uint32_t cs_bytes) {
    if (qi >= g.queues.size() || !g.running || g.fatal) return 0;
    Queue& q = g.queues[qi];
    const uint32_t addr = cs_regs - 4, val = cs_regs - 2; // the last four registers belong to the kernel ring
    const uint64_t sync = g.sync.va + uint64_t(qi) * kSyncBytes;
    const uint32_t all_sb = scoreboards >= 16 ? 0xFFFFu : (1u << scoreboards) - 1u;
    const uint64_t seq = q.submitted + 1;
    const uint64_t words[] = {
        cs::move32(val, mmio.rd(kLatestFlushId)),
        cs::flush_cache2(cs::kFlushCleanInvalidate, cs::kFlushCleanInvalidate, cs::kOtherInvalidate, 0, val, 0),
        cs::move48(addr, cs_va),
        cs::move32(val, cs_bytes),
        cs::wait(1u << 0),
        cs::call(addr, val),
        cs::wait(all_sb),
        cs::move32(val, 0), // flush ID 0: unconditional
        cs::flush_cache2(cs::kFlushClean, cs::kFlushClean, cs::kFlushNone, 0, val, 0),
        cs::wait(1u << 0),
        cs::move48(addr, sync),
        cs::move48(val, 1),
        cs::sync_add64(addr, val, cs::kScopeSystem, 0, 0, true),
        cs::error_barrier(),
    };
    constexpr uint32_t n = sizeof(words) / sizeof(words[0]), padded = (n + 7) & ~7u;
    const Block rout{q.iface.at(4096, 16)};
    const uint64_t extract = rout.rd64(csf::csi::kExtract);
    if (q.insert + padded * 8 - extract > q.ring.bytes) return 0; // full: the caller waits for a fence
    for (uint32_t i = 0; i < padded; ++i) {
        const uint64_t off = (q.insert + i * 8) & (q.ring.bytes - 1);
        auto* w = reinterpret_cast<volatile uint64_t*>(q.ring.at(off, 8));
        *w = abi::cpu_to_le64(i < n ? words[i] : cs::nop());
    }
    barrier();
    q.insert += padded * 8;
    const Block rin{q.iface.at(0, 16)};
    rin.wr64(csf::csi::kExtractIn, extract);
    rin.wr64(csf::csi::kInsert, q.insert);
    barrier();
    mmio.wr(doorbell(q.doorbell), 1);
    q.submitted = seq;
    return seq;
}

uint64_t Device::completed(const Group& g, uint32_t q) const {
    const Block s{g.sync.at(uint64_t(q) * kSyncBytes, kSyncBytes)};
    return s ? s.rd64(0) : 0;
}

// A stream error reaches the sync object through SYNC_ADD64 with error propagation; it fails that submission alone
bool Device::failed(Group& g, uint32_t qi, uint64_t seqno) {
    Queue& q = g.queues[qi];
    const Block s{g.sync.at(uint64_t(qi) * kSyncBytes, kSyncBytes)};
    if (s && s.rd(8)) {
        const uint64_t done = s.rd64(0);
        if (done > q.lost) q.lost = done;
        s.wr(8, 0);
    }
    return seqno <= q.lost;
}

bool Device::wait(Group& g, uint32_t q, uint64_t seqno, uint32_t timeout_ms) {
    const uint64_t end = now_us() + uint64_t(timeout_ms) * 1000u;
    while (completed(g, q) < seqno) {
        poll();
        const bool late = now_us() >= end;
        if (g.fatal || late) {
            if (late) error = "fence timeout";
            (void)recover();
            break;
        }
        sleep(1);
    }
    return !failed(g, q, seqno);
}

void Device::process_csg(uint32_t slot) {
    using namespace csf;
    const Block in = csg_in[slot], out = csg_out[slot];
    const uint32_t req = in.rd(csg::kReq), ack = out.rd(csg::kAck);
    const uint32_t irq_req = out.rd(csg::kCsIrqReq), irq_ack = in.rd(csg::kCsIrqAck);
    if (req == ack && irq_req == irq_ack) return;
    in.wr(csg::kCsIrqAck, irq_req);
    update(in, csg::kReq, ack, csg::kSyncUpdate | csg::kIdle | csg::kProgressTimerEvent);
    Group* g = nullptr;
    for (Group* x : groups) if (x->csg == slot) g = x;
    if (((req ^ ack) & csg::kProgressTimerEvent) && g) g->fatal = true, ++faults;
    for (uint32_t cs_irqs = irq_req ^ irq_ack; cs_irqs; cs_irqs &= cs_irqs - 1) {
        const uint32_t j = uint32_t(__builtin_ctz(cs_irqs));
        if (j >= streams) break;
        const Block ci = cs_in[slot * streams + j], co = cs_out[slot * streams + j];
        const uint32_t ev = (ci.rd(csi::kReq) ^ co.rd(csi::kAck)) & csi::kEvtMask;
        if (ev & (csi::kFatalEvt | csi::kFaultEvt)) {
            ++faults;
            if (g && (ev & csi::kFatalEvt)) g->fatal = true;
        }
        update(ci, csi::kReq, co.rd(csi::kAck), csi::kFatalEvt | csi::kFaultEvt);
    }
    ring_csg_doorbells(1u << slot);
}

void Device::poll() {
    const uint32_t job = mmio.rd(kJobIrqRawstat);
    if (job) {
        mmio.wr(kJobIrqClear, job);
        if (job & kJobIrqGlobal) {
            const uint32_t evts = (in_glb.rd(csf::glb::kReq) ^ out_glb.rd(csf::glb::kAck)) & csf::glb::kEvtMask;
            if (evts & csf::glb::kIdle) csf::update(in_glb, csf::glb::kReq, out_glb.rd(csf::glb::kAck), csf::glb::kIdle);
        }
        for (uint32_t m = job & ~kJobIrqGlobal; m; m &= m - 1) {
            const uint32_t slot = uint32_t(__builtin_ctz(m));
            if (slot < group_slots()) process_csg(slot);
        }
    }
    const uint32_t mmu = mmio.rd(kMmuIrqRawstat);
    if (mmu) {
        mmio.wr(kMmuIrqClear, mmu);
        for (uint32_t m = mmu & 0xFFFFu; m; m &= m - 1) {
            const uint32_t as = uint32_t(__builtin_ctz(m));
            ++faults;
            mmu_fault_as = as;
            mmu_fault_status = mmio.rd(mc::as_reg(as, mc::kAsFaultStatus));
            mmu_fault_addr = mmio.rd64(mc::as_reg(as, mc::kAsFaultAddrLo));
            if (as == kMcuAs) mcu_vm.faulted = true;
            if (as == kGpuAs) {
                gpu_vm.faulted = true;
                for (Group* g : groups) g->fatal = true;
            }
        }
    }
    const uint32_t gpu = mmio.rd(kGpuIrqRawstat) & (kGpuIrqFault | kGpuIrqProtmFault);
    if (gpu) {
        mmio.wr(kGpuIrqClear, gpu);
        gpu_fault_status = mmio.rd(kGpuFaultStatus);
        gpu_fault_addr = mmio.rd64(kGpuFaultAddrLo);
        ++faults;
    }
}

// Full reset: the firmware restarts from its image; the queues restart empty and their unfinished work fails
bool Device::recover() {
    ++resets;
    mcu_stop();
    bool ok = reset() && power_l2() && bind(mcu_vm, kMcuAs) && bind(gpu_vm, kGpuAs) && load_sections(false) && boot();
    for (Group* g : groups) {
        usr::Vec<uint64_t> done;
        for (uint32_t i = 0; i < g->queues.size(); ++i) {
            Queue& q = g->queues[i];
            const Block s{g->sync.at(uint64_t(i) * kSyncBytes, kSyncBytes)};
            (void)done.push(s.rd64(0));
            if (s.rd64(0) < q.submitted) q.lost = q.submitted;
            s.wr64(0, q.submitted);
            s.wr(8, 0);
            const Block rin{q.iface.at(0, 16)}, rout{q.iface.at(4096, 16)};
            q.insert = 0;
            rin.wr64(csf::csi::kInsert, 0), rin.wr64(csf::csi::kExtractIn, 0), rout.wr64(csf::csi::kExtract, 0);
        }
        g->running = g->fatal = false;
        ok = ok && start_group(*g);
        for (uint32_t i = 0; on_reset && i < g->queues.size(); ++i)
            on_reset(reset_ctx, *g, i, (i < done.size() ? done[i] : 0) + 1, g->queues[i].submitted, ok);
    }
    return ok;
}

void Device::shutdown() {
    while (groups.size()) destroy_group(groups.back());
    groups.reset();
    if (mmio.base && mmio.rd(kMcuStatus) != kMcuStatusDisabled) mcu_stop();
    for (auto& s : sections) free(mcu_vm, s);
    sections.reset();
    usr::free(image);
    image = nullptr, image_bytes = 0;
    fwimg.sections.reset();
    Vm* const vms[] = {&mcu_vm, &gpu_vm};
    for (Vm* vm : vms) {
        vm->pt.destroy();
        vm->va.reset();
        vm->as = -1;
    }
    for (const auto& c : tables)
        (void)usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kUnmap, 0, reinterpret_cast<uintptr_t>(c.cpu), c.bytes, 0, 163));
    tables.reset();
    table_free = 0;
    csg_ctl.reset(), csg_in.reset(), csg_out.reset(), cs_ctl.reset(), cs_in.reset(), cs_out.reset();
    in_glb = out_glb = Block{};
}

} // namespace fb::valhall
