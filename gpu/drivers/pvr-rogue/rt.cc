// Persistent PowerVR Rogue runtime: system BO mapping and TQ_3D submission
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/rt.h"
#include "abi/endian.h"
#include "common/klog.h"
#include "abi/vdso.h"
#include "common/ring_client.h"
#include "core/vec.h"
#include "drivers/pvr-rogue/fw_defs.h"
#include "drivers/pvr-rogue/mmu.h"

namespace pvr::rogue::rt {

namespace {

// Client GPU VA arena for system memory BOs.  256 GiB is 4 GiB aligned so
// the page catalog entry is 0x100; 512 MiB covers plenty of BOs.
constexpr uint64_t kSysVaBase = 0x0000004000000000ULL;
constexpr uint64_t kSysVaSize = 512ULL << 20;
constexpr uint32_t kSysPages = static_cast<uint32_t>(kSysVaSize / mmu::kPageSize);
constexpr uint32_t kSysPtCount = kSysPages / mmu::kPtEntries; // 256 PT pages
constexpr uint32_t kSysBits = kSysPages / 64u;
constexpr uint32_t kSysPcIndex = static_cast<uint32_t>((kSysVaBase >> 30) & (mmu::kPcEntries - 1u));
static_assert(kSysPcIndex == 0x100u);
static_assert(kSysPtCount <= mmu::kPdEntries);
static_assert(kSysPages % 64u == 0u);

struct DmaPage {
    uint8_t* va = nullptr;
    uint64_t pa = 0;
    uint32_t bytes = 0;
};

struct SysMap {
    uint8_t* cpu = nullptr;
    uint64_t size = 0;
    uint64_t gpu_va = 0;
    uint64_t off = 0;
    uint32_t pages = 0;
    uint32_t shm_id = 0;
    bool shared = false;
    bool uncached = false;
    bool hidden = false; // GPU-visible mapping not resolvable from host pointers (scanout)
};

struct Runtime {
    bool ready = false;
    bool hw_lost = false;
    bool mmu_dirty = false;
    abi::IoRing* ring = nullptr;
    const RogueDevice* dev = nullptr;
    DmaPage pd{};
    DmaPage pt[kSysPtCount]{};
    uint64_t used[kSysBits]{};
    gpu::Vec<SysMap> maps;
    uint32_t ccb_jobs = 0;
    uint32_t ufo_seq = 0;
    uint64_t submitted = 0;
    uint64_t completed = 0;
    uint32_t reset_seen = 0;
    uint32_t clears = 0;
    uint32_t clear_failures = 0;
    uint32_t clear_retries = 0;
    bool clear_pending = false;
    uint64_t pending_clear_gpu_va = 0;
    uint32_t pending_clear_width = 0, pending_clear_height = 0;
    uint32_t pending_clear_pitch = 0, pending_clear_word = 0;
    uint32_t pending_clear_ufo = 0, pending_clear_ccb_end = 0;
    uint32_t pending_clear_resets = 0, pending_clear_tq_off = 0, pending_clear_upd_off = 0;
    uint64_t pending_clear_pds_after = 0;
    bool cdm_ctx_ready = false;
    uint32_t cdm_ufo_seq = 0;
    // Size-class BO recycling cache (avoids repeated SHM/DMA alloc + MMU flush).
    static constexpr uint32_t kRecycleCap = 16u;
    static constexpr uint64_t kRecycleMaxBytes = 4ULL << 20;
    SysMap recycle[kRecycleCap]{};
    uint32_t recycle_count = 0;
};

Runtime g_rt{};

struct MapEvent {
    uint64_t va = 0, size = 0, off = 0;
    uint8_t op = 0; // 1=take, 2=give-recycle, 3=give-unmap, 4=allocfail?, 5=map
};
constexpr uint32_t kMapHist = 128u;
MapEvent g_hist[kMapHist]{};
uint32_t g_hist_n = 0;
void hist(uint8_t op, uint64_t va, uint64_t size, uint64_t off) {
    MapEvent& e = g_hist[g_hist_n % kMapHist];
    e = {va, size, off, op};
    ++g_hist_n;
}

uint32_t rd32(const uint8_t* p, uint32_t off) {
    uint32_t v = 0;
    __builtin_memcpy(&v, p + off, sizeof(v));
    return abi::le32_to_cpu(v);
}

uint32_t vrd32(const uint8_t* p, uint32_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile const uint32_t*>(p + off));
}

void wr32(uint8_t* p, uint32_t off, uint32_t v) {
    v = abi::cpu_to_le32(v);
    __builtin_memcpy(p + off, &v, sizeof(v));
}

void wr64(uint8_t* p, uint32_t off, uint64_t v) {
    v = abi::cpu_to_le64(v);
    __builtin_memcpy(p + off, &v, sizeof(v));
}

bool flush_range(abi::IoRing& ring, const void* va, size_t bytes) {
    (void)ring;
    if (!va || bytes == 0) return true;
    // PVR DMA and sys_take buffers are mapped uncached; order CPU accesses only.
    #if defined(__riscv)
    asm volatile("fence iorw, iorw" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    return true;
}

bool flush_cached_range(abi::IoRing& ring, const void* va, size_t bytes) {
    if (!va || bytes == 0) return true;
    #if defined(__riscv)
    asm volatile("fence iorw, iorw" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    abi::Sqe q = usr::make_sqe(abi::OpCode::kAdvise, 0,
                               reinterpret_cast<uintptr_t>(va),
                               static_cast<uint32_t>(bytes),
                               abi::kAdvCacheFlush, 0);
    return usr::ring_call(ring, q) == abi::kErrOk;
}

uint32_t aux_fw(uint32_t off) {
    if (g_rt.dev && g_rt.dev->fw_proc == FwProcessor::kRiscv)
        return fw::riscv_fw_addr(fw::kAuxHeapOffset + off, true);
    return fw::kMipsHeapBase + fw::kAuxHeapOffset + off;
}

void mmio_fence() {
#if defined(__riscv)
    asm volatile("fence iorw, iorw" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

void program_exec_bases(const RogueDevice& d) {
    auto* const mmio = reinterpret_cast<volatile uint8_t*>(d.mmio_va);
    auto wr = [&](uint32_t off, uint64_t v) {
        *reinterpret_cast<volatile uint64_t*>(mmio + off) = abi::cpu_to_le64(v);
    };
    wr(fw::kRegPdsExecBase, fw::kPdsExecHeapBase);
    wr(fw::kRegUscCodeBase0, fw::kUscExecHeapBase);
    wr(fw::kRegUscCodeBase1, fw::kUscExecHeapBase);
    wr(fw::kRegUscCodeBase2, fw::kUscExecHeapBase);
    mmio_fence();
}

uint64_t read_cr64(const RogueDevice& d, uint32_t off) {
    auto* const mmio = reinterpret_cast<volatile uint8_t*>(d.mmio_va);
    return abi::le64_to_cpu(*reinterpret_cast<volatile uint64_t*>(mmio + off));
}

bool alloc_page(DmaPage& out, uint32_t tag) {
    uint64_t pa = 0, va = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, mmu::kPageSize, abi::kDmaWc, tag);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    q.aux[1] = reinterpret_cast<uintptr_t>(&va);
    q.aux[2] = 0;
    if (usr::ring_call(*g_rt.ring, q) != 0 || pa == 0 || va == 0) return false;
    if ((pa & (mmu::kPageSize - 1u)) != 0 || (va & (mmu::kPageSize - 1u)) != 0 || (pa >> 40) != 0) return false;
    out.va = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va));
    out.pa = pa;
    out.bytes = mmu::kPageSize;
    __builtin_memset(out.va, 0, mmu::kPageSize);
    return true;
}

bool pte_set(uint8_t* pt_va, uint32_t idx, uint64_t pte) {
    if (!pt_va || idx >= mmu::kPtEntries) return false;
    wr64(pt_va, idx * 8u, pte);
    return true;
}

uint32_t pt_index_for(uint32_t page_idx) { return page_idx >> 9u; }
uint32_t pte_index_for(uint32_t page_idx) { return page_idx & (mmu::kPtEntries - 1u); }

bool ensure_pt(uint32_t pt_i) {
    if (pt_i >= kSysPtCount) return false;
    if (g_rt.pt[pt_i].va) return true;
    if (!alloc_page(g_rt.pt[pt_i], 0x7301u)) return false;
    wr64(g_rt.pd.va, pt_i * 8u, mmu::pd_entry(g_rt.pt[pt_i].pa));
    if (!flush_range(*g_rt.ring, g_rt.pd.va, mmu::kPageSize)) return false;
    return true;
}

bool map_pages(uint32_t first, uint32_t n, const uint64_t* pas) {
    bool dirty_pt = false;
    int32_t last_pt = -1;
    for (uint32_t j = 0; j < n; ++j) {
        const uint32_t idx = first + j;
        if (idx >= kSysPages) return false;
        const uint32_t pt_i = pt_index_for(idx);
        if (!ensure_pt(pt_i)) return false;
        if (last_pt >= 0 && static_cast<uint32_t>(last_pt) != pt_i) {
            if (!flush_range(*g_rt.ring, g_rt.pt[last_pt].va, mmu::kPageSize)) return false;
            last_pt = -1;
        }
        if (!pte_set(g_rt.pt[pt_i].va, pte_index_for(idx),
                     mmu::pte_entry(pas[j], mmu::kPteSlcBypass)))
            return false;
        last_pt = static_cast<int32_t>(pt_i);
        dirty_pt = true;
    }
    if (last_pt >= 0 && !flush_range(*g_rt.ring, g_rt.pt[last_pt].va, mmu::kPageSize)) return false;
    if (dirty_pt) g_rt.mmu_dirty = true;
    return true;
}

void unmap_pages(uint32_t first, uint32_t n) {
    int32_t last_pt = -1;
    for (uint32_t j = 0; j < n; ++j) {
        const uint32_t idx = first + j;
        if (idx >= kSysPages) break;
        const uint32_t pt_i = pt_index_for(idx);
        if (!g_rt.pt[pt_i].va) continue;
        if (last_pt >= 0 && static_cast<uint32_t>(last_pt) != pt_i) {
            (void)flush_range(*g_rt.ring, g_rt.pt[last_pt].va, mmu::kPageSize);
            last_pt = -1;
        }
        (void)pte_set(g_rt.pt[pt_i].va, pte_index_for(idx), 0);
        last_pt = static_cast<int32_t>(pt_i);
        g_rt.mmu_dirty = true;
    }
    if (last_pt >= 0) (void)flush_range(*g_rt.ring, g_rt.pt[last_pt].va, mmu::kPageSize);
}

bool bit_get(uint32_t i) { return (g_rt.used[i >> 6] >> (i & 63u)) & 1u; }
void bit_set(uint32_t i) { g_rt.used[i >> 6] |= uint64_t{1} << (i & 63u); }
void bit_clr(uint32_t i) { g_rt.used[i >> 6] &= ~(uint64_t{1} << (i & 63u)); }

bool alloc_va(uint32_t pages, uint32_t& first) {
    if (pages == 0 || pages > kSysPages) return false;
    uint32_t run = 0, start = 0;
    for (uint32_t i = 1; i < kSysPages; ++i) { // page 0 stays reserved so off != 0
        if (!bit_get(i)) {
            if (run == 0) start = i;
            if (++run == pages) {
                for (uint32_t j = 0; j < pages; ++j) bit_set(start + j);
                first = start;
                return true;
            }
        } else {
            run = 0;
        }
    }
    return false;
}

void free_va(uint32_t first, uint32_t pages) {
    for (uint32_t j = 0; j < pages && first + j < kSysPages; ++j) bit_clr(first + j);
}

bool sync_mmu() {
    if (!g_rt.ready || !g_rt.ring || !g_rt.dev || !g_rt.dev->aux) return false;
    abi::IoRing& ring = *g_rt.ring;
    uint8_t* const aux = g_rt.dev->aux;
    uint8_t* const sync_ptr = aux + fw::kAuxMmuCacheSync;
    (void)flush_range(ring, sync_ptr, 4u);
    const uint32_t cur = vrd32(aux, fw::kAuxMmuCacheSync);
    const uint32_t next = cur + 1u;
    uint8_t cmd[fw::kKccbCmdSize]{};
    wr32(cmd, 0, fw::kKccbCmdMmucache);
    wr32(cmd, fw::kKccbMmucacheFlagsOffset, fw::kKccbMmucacheFlagsAll);
    wr32(cmd, fw::kKccbMmucacheSyncOffset, aux_fw(fw::kAuxMmuCacheSync));
    wr32(cmd, fw::kKccbMmucacheUpdateOffset, next);
    (void)rogue_kccb_submit(ring, cmd, sizeof(cmd), 500u, nullptr, nullptr);
    for (uint32_t ms = 0; ms <= 1000u; ++ms) {
        (void)flush_range(ring, sync_ptr, 4u);
        if (vrd32(aux, fw::kAuxMmuCacheSync) == next) {
            g_rt.mmu_dirty = false;
            return true;
        }
        usr::sleep_ms(ring, 1u);
    }
    return false;
}

size_t find_map(uint64_t off) {
    for (size_t i = 0; i < g_rt.maps.size(); ++i)
        if (g_rt.maps[i].off == off) return i;
    return g_rt.maps.size();
}

void drop_map(size_t i) {
    if (i >= g_rt.maps.size()) return;
    g_rt.maps[i] = g_rt.maps.back();
    g_rt.maps.pop();
}

void log_error(const char* what, uint32_t a = 0, uint32_t b = 0) {
    if (!g_rt.ring) return;
    usr::KlogLine(*g_rt.ring).s("[pvr-rogue] rt: ").s(what).s(" ").u(a).s(" ").u(b);
}

} // namespace

bool init(abi::IoRing& ring) {
    if (g_rt.ready) return true;
    g_rt = Runtime{};
    const RogueDevice* const d = rogue_device();
    if (!d || !d->aux || !d->mmu_pc || !d->kccb_ctl || !d->client_ccb ||
        !d->client_ccb_ctl || !d->pds || !d->shader_usc) {
        log_error("device not ready");
        return false;
    }
    g_rt.ring = &ring;
    g_rt.dev = d;
    bit_set(0); // reserve the first arena page so offsets are nonzero
    if (!alloc_page(g_rt.pd, 0x7300u)) {
        log_error("control page allocation failed");
        return false;
    }
    if (rd32(d->mmu_pc, kSysPcIndex * 4u) != 0u) {
        log_error("PC slot in use", kSysPcIndex);
        return false;
    }
    wr32(d->mmu_pc, kSysPcIndex * 4u, mmu::pc_entry(g_rt.pd.pa));
    if (!flush_range(ring, d->mmu_pc, mmu::kPcBytes)) {
        log_error("PC flush failed");
        return false;
    }
    g_rt.mmu_dirty = true;
    g_rt.reset_seen = rogue_reset_count();
    g_rt.ready = true;
    // Flush/invalidate the GPU SLC before any job runs in this service load.
    // The BXE-4-32 SLC is virtually indexed (SLC_VIVT) and not coherent with
    // CPU writes; stale lines for fixed GPU virtual addresses left over from
    // an earlier service load otherwise feed wrong PDS/page-table data to the
    // first TQ_3D/TA job.  A failure is fatal for the runtime.
    if (!slc_flush_inval()) {
        log_error("initial SLC flush/inval failed");
        g_rt.ready = false;
        return false;
    }
    return true;
}

bool ready() { return g_rt.ready; }
uint64_t sys_va_size() { return kSysVaSize; }

bool flush_cpu(const void* va, size_t bytes) {
    return g_rt.ring && flush_range(*g_rt.ring, va, bytes);
}

bool mmu_sync_cache() { return sync_mmu(); }
bool mmu_pending() { return g_rt.mmu_dirty; }

bool slc_flush_inval() {
    if (!g_rt.ready || !g_rt.ring) return false;
    uint8_t cmd[fw::kKccbCmdSize]{};
    wr32(cmd, 0, 0x2ABC0068u); // RGXFWIF_KCCB_CMD_SLCFLUSHINVAL
    wr32(cmd, 8, 0u);          // psContext
    cmd[12] = 1u;              // bInval
    cmd[13] = 0u;              // bDMContext
    wr64(cmd, 16, 0u);         // ui64Address
    wr64(cmd, 24, 0u);         // ui64Size
    return rogue_kccb_post(*g_rt.ring, cmd, sizeof(cmd));
}

void program_bases() {
    if (g_rt.dev) program_exec_bases(*g_rt.dev);
}

uint64_t sys_size_for(uint64_t off) {
    const size_t i = find_map(off);
    return i < g_rt.maps.size() ? g_rt.maps[i].size : 0u;
}

bool sys_take(uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    if (!g_rt.ready || g_rt.hw_lost || bytes == 0) return false;
    const uint64_t size = (bytes + mmu::kPageSize - 1u) & ~uint64_t{mmu::kPageSize - 1u};
    if (size == 0 || size > kSysVaSize || size > 0xFFFFFFFFull) return false;
    // Recycle a previously freed BO of the exact (or up to 2x) size class first.
    for (uint32_t r = 0; r < g_rt.recycle_count; ++r) {
        if (g_rt.recycle[r].size >= size && g_rt.recycle[r].size <= size * 2u) {
            SysMap m = g_rt.recycle[r];
            g_rt.recycle[r] = g_rt.recycle[--g_rt.recycle_count];
            if (!g_rt.maps.push(m)) {
                g_rt.recycle[g_rt.recycle_count++] = m;
                return false;
            }
            hist(1, m.gpu_va, m.size, m.off);
            off = m.off;
            cpu = m.cpu;
            return true;
        }
    }
    const uint32_t pages = static_cast<uint32_t>(size / mmu::kPageSize);
    abi::IoRing& ring = *g_rt.ring;

    abi::Sqe create = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0,
                                    static_cast<uint32_t>(size), abi::kShmDmaPages, 0x7302u);
    create.aux[2] = uint64_t{1} << 40;
    const int32_t id = usr::ring_call(ring, create);
    if (id <= 0) return false;
    uintptr_t va = usr::shm_map(ring, static_cast<uint32_t>(id), static_cast<uint32_t>(size), abi::kMapWc);
    if (va == 0) {
        (void)usr::shm_unmap(ring, static_cast<uint32_t>(id));
        return false;
    }
    __builtin_memset(reinterpret_cast<void*>(va), 0, static_cast<size_t>(size));

    uint32_t first = 0;
    if (!alloc_va(pages, first)) {
        (void)usr::shm_unmap(ring, static_cast<uint32_t>(id));
        return false;
    }
    uint32_t done = 0;
    bool ok = true;
    while (ok && done < pages) {
        uint32_t batch = pages - done;
        if (batch > abi::kDmaAllocMaxPages) batch = abi::kDmaAllocMaxPages;
        uint64_t pas[abi::kDmaAllocMaxPages]{};
        abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, static_cast<uint32_t>(id), 0,
                                     batch * mmu::kPageSize, abi::kDmaShmPages, 0x7303u);
        pin.offset = uint64_t{done} * mmu::kPageSize;
        pin.aux[0] = reinterpret_cast<uintptr_t>(&pas[0]);
        pin.aux[2] = uint64_t{1} << 40;
        if (usr::ring_call(ring, pin) != 0) {
            ok = false;
            break;
        }
        for (uint32_t i = 0; i < batch; ++i) {
            if (pas[i] == 0 || (pas[i] & (mmu::kPageSize - 1u)) != 0 || (pas[i] >> 40) != 0) {
                ok = false;
                break;
            }
        }
        if (ok) ok = map_pages(first + done, batch, pas);
        done += batch;
    }
    if (!ok) {
        unmap_pages(first, pages);
        free_va(first, pages);
        (void)usr::shm_unmap(ring, static_cast<uint32_t>(id));
        return false;
    }
    SysMap m{};
    m.cpu = reinterpret_cast<uint8_t*>(va);
    m.size = size;
    m.gpu_va = kSysVaBase + uint64_t{first} * mmu::kPageSize;
    m.off = uint64_t{first} * mmu::kPageSize;
    m.pages = pages;
    m.shm_id = static_cast<uint32_t>(id);
    m.shared = false;
    m.uncached = true;
    if (!g_rt.maps.push(m)) {
        unmap_pages(first, pages);
        free_va(first, pages);
        (void)usr::shm_unmap(ring, static_cast<uint32_t>(id));
        return false;
    }
    if (!flush_range(ring, m.cpu, static_cast<size_t>(m.size))) {
        unmap_pages(first, pages);
        (void)sync_mmu();
        drop_map(g_rt.maps.size() - 1);
        free_va(first, pages);
        (void)usr::shm_unmap(ring, static_cast<uint32_t>(id));
        return false;
    }
    hist(1, m.gpu_va, m.size, m.off);
    off = m.off;
    cpu = m.cpu;
    return true;
}

void sys_give(uint64_t off) {
    if (!g_rt.ready) return;
    const size_t i = find_map(off);
    if (i >= g_rt.maps.size()) return;
    SysMap m = g_rt.maps[i];
    if (m.shared) return;
    drop_map(i);
    if (m.size <= Runtime::kRecycleMaxBytes && g_rt.recycle_count < Runtime::kRecycleCap) {
        g_rt.recycle[g_rt.recycle_count++] = m;
        hist(2, m.gpu_va, m.size, m.off);
        return;
    }
    const uint32_t first = static_cast<uint32_t>(m.off / mmu::kPageSize);
    unmap_pages(first, m.pages);
    (void)usr::shm_unmap(*g_rt.ring, m.shm_id);
    free_va(first, m.pages);
    hist(3, m.gpu_va, m.size, m.off);
}

bool sys_map(const uint64_t* bus, uint32_t count, uint32_t page, uint8_t* cpu, uint64_t& off) {
    if (!g_rt.ready || !bus || !cpu || count == 0 || page == 0 || page % mmu::kPageSize != 0) return false;
    const uint64_t size = uint64_t{count} * page;
    if (size == 0 || size > kSysVaSize) return false;
    const uint32_t pages = static_cast<uint32_t>(size / mmu::kPageSize);
    uint32_t first = 0;
    if (!alloc_va(pages, first)) return false;
    bool ok = true;
    for (uint32_t at = 0; ok && at < pages; ) {
        uint64_t pas[abi::kDmaAllocMaxPages]{};
        uint32_t batch = pages - at;
        if (batch > abi::kDmaAllocMaxPages) batch = abi::kDmaAllocMaxPages;
        for (uint32_t j = 0; j < batch; ++j) {
            const uint64_t byte_at = uint64_t{at + j} * mmu::kPageSize;
            const uint64_t a = bus[byte_at / page] + (byte_at % page);
            if (a == 0 || (a & (mmu::kPageSize - 1u)) != 0 || (a >> 40) != 0) {
                ok = false;
                break;
            }
            pas[j] = a;
        }
        if (ok) ok = map_pages(first + at, batch, pas);
        at += batch;
    }
    if (!ok) {
        unmap_pages(first, pages);
        free_va(first, pages);
        return false;
    }
    SysMap m{};
    m.cpu = cpu;
    m.size = size;
    m.gpu_va = kSysVaBase + uint64_t{first} * mmu::kPageSize;
    m.off = uint64_t{first} * mmu::kPageSize;
    m.pages = pages;
    m.shared = true;
    m.uncached = false;
    if (!g_rt.maps.push(m)) {
        unmap_pages(first, pages);
        free_va(first, pages);
        return false;
    }
    off = m.off;
    return true;
}

bool sys_map_phys(uint64_t bus, uint64_t bytes, uint8_t* cpu, uint64_t& off, uint64_t& gpu_va,
                  bool resolvable) {
    if (!g_rt.ready || g_rt.hw_lost || !cpu || bus == 0 || bytes == 0 ||
        (bus & (mmu::kPageSize - 1u)) != 0) return false;
    const uint64_t size = (bytes + mmu::kPageSize - 1u) & ~uint64_t{mmu::kPageSize - 1u};
    if (size == 0 || size > kSysVaSize) return false;
    const uint32_t pages = static_cast<uint32_t>(size / mmu::kPageSize);
    uint32_t first = 0;
    if (!alloc_va(pages, first)) return false;
    bool ok = true;
    for (uint32_t at = 0; ok && at < pages; ) {
        uint64_t pas[abi::kDmaAllocMaxPages]{};
        uint32_t batch = pages - at;
        if (batch > abi::kDmaAllocMaxPages) batch = abi::kDmaAllocMaxPages;
        for (uint32_t j = 0; j < batch; ++j) {
            const uint64_t a = bus + uint64_t{at + j} * mmu::kPageSize;
            if (a == 0 || (a >> 40) != 0u) { ok = false; break; }
            pas[j] = a;
        }
        if (ok) ok = map_pages(first + at, batch, pas);
        at += batch;
    }
    if (!ok) {
        unmap_pages(first, pages);
        free_va(first, pages);
        return false;
    }
    SysMap m{};
    m.cpu = cpu;
    m.size = size;
    m.gpu_va = kSysVaBase + uint64_t{first} * mmu::kPageSize;
    m.off = uint64_t{first} * mmu::kPageSize;
    m.pages = pages;
    m.shared = true;
    m.uncached = true;
    m.hidden = !resolvable; // scanout spares are addressed by host BO pointers
    if (!g_rt.maps.push(m)) {
        unmap_pages(first, pages);
        free_va(first, pages);
        return false;
    }
    hist(5, m.gpu_va, m.size, m.off);
    off = m.off;
    gpu_va = m.gpu_va;
    return true;
}

void sys_unmap(uint64_t off) {
    if (!g_rt.ready) return;
    const size_t i = find_map(off);
    if (i >= g_rt.maps.size()) return;
    SysMap m = g_rt.maps[i];
    if (!m.shared) return;
    drop_map(i);
    const uint32_t first = static_cast<uint32_t>(m.off / mmu::kPageSize);
    unmap_pages(first, m.pages);
    free_va(first, m.pages);
}

bool host_to_gpu(uintptr_t host, uint64_t bytes, uint64_t& gpu) {
    if (!g_rt.ready) return false;
    for (size_t i = 0; i < g_rt.maps.size(); ++i) {
        const SysMap& m = g_rt.maps[i];
        if (m.hidden) continue;
        const uintptr_t base = reinterpret_cast<uintptr_t>(m.cpu);
        if (host < base) continue;
        const uint64_t delta = host - base;
        if (delta > m.size || bytes > m.size - delta) continue;
        gpu = m.gpu_va + delta;
        return true;
    }
    return false;
}

bool flush_gpu_range(uint64_t gpu_va, uint64_t bytes) {
    if (!g_rt.ready || !g_rt.ring) return false;
    for (size_t i = 0; i < g_rt.maps.size(); ++i) {
        const SysMap& m = g_rt.maps[i];
        if (gpu_va < m.gpu_va) continue;
        const uint64_t delta = gpu_va - m.gpu_va;
        if (delta > m.size || bytes > m.size - delta) continue;
        if (m.uncached) {
            #if defined(__riscv)
    asm volatile("fence iorw, iorw" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
            return true;
        }
        return flush_cached_range(*g_rt.ring, m.cpu + delta, static_cast<size_t>(bytes));
    }
    return false;
}

namespace {

struct ClearJob {
    uint64_t gpu_va = 0;
    uint32_t width = 0, height = 0, pitch_bytes = 0, color_word = 0;
};

bool valid_clear_job(const ClearJob& j) {
    if (j.width == 0 || j.height == 0 || (j.pitch_bytes & 3u) != 0) return false;
    const uint32_t stride_texels = j.pitch_bytes / 4u;
    if (stride_texels < j.width) return false;
    if ((j.gpu_va & 3u) != 0 || (j.gpu_va >> 40) != 0) return false;
    return true;
}

// Write one TQ_3D clear block into the client CCB and kick the TDM context,
// without waiting for completion.  The caller either waits (synchronous API)
// or records the returned completion state to wait later (clear overlap).
bool issue_clear_job(const ClearJob& job, uint32_t& ufo_val, uint32_t& ccb_end,
                     uint32_t& resets_before, uint32_t& tq_off, uint32_t& upd_off,
                     uint64_t& pds_after) {
    const bool coherent = g_rt.dev && g_rt.dev->dev_info && g_rt.dev->dev_info->slc_coherent;
    if (!coherent && !slc_flush_inval()) {
        log_error("SLC flush/inval failed");
        return false;
    }
    if (g_rt.mmu_dirty && !sync_mmu()) {
        log_error("MMU cache sync failed");
        return false;
    }
    const RogueDevice& d = *g_rt.dev;
    abi::IoRing& ring = *g_rt.ring;
    const uint32_t stride_texels = job.pitch_bytes / 4u;

    // PDS solid-clear program at kPdsPageVa (offset 0 in the PDS page).
    uint32_t pds[fw::kTq3dClearPdsWordCount]{};
    fw::tq3d_clear_pds_words(job.gpu_va, pds);
    for (uint32_t i = 0; i < fw::kTq3dClearPdsWordCount; ++i)
        wr32(d.pds, i * 4u, pds[i]);
    (void)flush_range(ring, d.pds, fw::kTq3dClearPdsWordCount * 4u);

    uint8_t* const ctl = d.client_ccb_ctl;
    uint8_t* const ccb = d.client_ccb;
    (void)flush_range(ring, ctl, fw::kFwCccbCtlSize);
    tq_off = vrd32(ctl, fw::kFwCccbCtlReadOffset);
    if ((tq_off & 7u) != 0u || tq_off >= fw::kAuxClientCcbBytes) {
        log_error("bad client CCB read offset", tq_off);
        return false;
    }
    // Keep at least one padding header of room at the end so the next command
    // can always be placed or wrapped without splitting a header.
    if (tq_off + 0xC8u + fw::kFwCcbHeaderSize > fw::kAuxClientCcbBytes) {
        const uint32_t remain = fw::kAuxClientCcbBytes - tq_off;
        if (remain < fw::kFwCcbHeaderSize) {
            log_error("client CCB wrap without room", tq_off);
            return false;
        }
        __builtin_memset(ccb + tq_off, 0, remain);
        wr32(ccb, tq_off + fw::kFwCcbHeaderType, fw::kFwCcbCmdPadding);
        wr32(ccb, tq_off + fw::kFwCcbHeaderSizeField, remain - fw::kFwCcbHeaderSize);
        (void)flush_range(ring, ccb + tq_off, fw::kFwCcbHeaderSize);
        tq_off = 0;
    }
    upd_off = tq_off + 0xB0u;
    __builtin_memset(ccb + tq_off, 0, (upd_off + 0x18u) - tq_off);
    wr32(ccb, tq_off + fw::kFwCcbHeaderType, fw::kFwCcbCmdTq3D);
    wr32(ccb, tq_off + fw::kFwCcbHeaderSizeField, 160u);
    wr32(ccb, tq_off + fw::kFwCcbHeaderExtJobRef, 0u);
    wr32(ccb, tq_off + fw::kFwCcbHeaderIntJobRef, 0u);
    uint32_t regs[fw::kTq3dRegsWords]{};
    fw::tq3d_clear_regs(job.gpu_va, job.width, job.height, stride_texels, job.color_word, regs);
    const uint32_t regs_off = tq_off + 0x18u;
    for (uint32_t i = 0; i < fw::kTq3dRegsWords; ++i) wr32(ccb, regs_off + i * 4u, regs[i]);
    // ui32Flags/pad are the last 8 bytes of the 160-byte payload.
    wr32(ccb, tq_off + 0x10u + 0x98u, 0u);
    wr32(ccb, tq_off + 0x10u + 0x9Cu, 0u);

    ufo_val = 0x55AA1234u + (g_rt.ufo_seq++ & 0xFFFFu);
    wr32(ccb, upd_off + fw::kFwCcbHeaderType, fw::kFwCcbCmdUpdate);
    wr32(ccb, upd_off + fw::kFwCcbHeaderSizeField, 8u);
    wr32(ccb, upd_off + fw::kFwCcbHeaderExtJobRef, 0u);
    wr32(ccb, upd_off + fw::kFwCcbHeaderIntJobRef, 0u);
    wr32(ccb, upd_off + 0x10u + fw::kFwUfoAddr, aux_fw(fw::kAuxClearUfo));
    wr32(ccb, upd_off + 0x10u + fw::kFwUfoValue, ufo_val);
    wr32(d.aux, fw::kAuxClearUfo, fw::kClearUfoSentinel);
    (void)flush_range(ring, ccb + tq_off, (upd_off + 0x18u) - tq_off);
    (void)flush_range(ring, ctl, fw::kFwCccbCtlSize);
    (void)flush_range(ring, d.aux + fw::kAuxClearUfo, 4u);

    if (!flush_gpu_range(job.gpu_va, uint64_t{job.pitch_bytes} * job.height)) {
        log_error("target cache clean failed");
        return false;
    }
    program_exec_bases(d);
    pds_after = read_cr64(d, fw::kRegPdsExecBase);
    resets_before = rogue_reset_count();
    uint8_t cmd[fw::kKccbCmdSize]{};
    wr32(cmd, 0, fw::kKccbCmdKick);
    wr32(cmd, fw::kKccbKickContextOffset, aux_fw(fw::kAuxFwTdmCtx));
    wr32(cmd, fw::kKccbKickCwOffOffset, upd_off + 0x18u);
    wr32(cmd, fw::kKccbKickCwWrapOffset, fw::kAuxClientCcbBytes - 1u);
    wr32(cmd, fw::kKccbKickNumCleanupOffset, 0u);
    // Post the KICK without waiting for its KCCB completion: the TQ_3D job
    // runs while the CPU continues preparing the following draw.  All callers
    // wait before the next job that could reuse the PDS page or exec bases.
    if (!rogue_kccb_post(ring, cmd, sizeof(cmd))) {
        log_error("KICK post failed");
        return false;
    }
    // The firmware may restore the context's saved (zero) PDS/USC bases right
    // after our KICK is queued; keep them programmed while the job starts.
    program_exec_bases(d);
    ++g_rt.submitted;
    ++g_rt.ccb_jobs;
    ccb_end = (tq_off + 0xC8u) & (fw::kAuxClientCcbBytes - 1u);
    return true;
}

bool finish_clear_job(const ClearJob& job, uint32_t ufo_val, uint32_t ccb_end,
                      uint32_t resets_before, uint32_t attempt, uint32_t tq_off,
                      uint32_t upd_off, uint64_t pds_after, bool& retry) {
    retry = false;
    const RogueDevice& d = *g_rt.dev;
    abi::IoRing& ring = *g_rt.ring;
    uint8_t* const ctl = d.client_ccb_ctl;
    constexpr uint32_t kMaxAttempts = 4u;

    uint32_t ufo = 0;
    uint32_t elapsed = 0;
    {
        uint64_t t0 = 0, now = 0, last = 0;
        uint32_t iter = 0;
        (void)abi::vdso_monotonic_us(&t0);
        for (;;) {
            (void)flush_range(ring, d.aux + fw::kAuxClearUfo, 4u);
            ufo = vrd32(d.aux, fw::kAuxClearUfo);
            if (ufo == ufo_val) break;
            if ((++iter & 15u) == 0u) program_exec_bases(d);
            (void)abi::vdso_monotonic_us(&now);
            if (now - t0 >= 1000000u) { elapsed = 1000u; break; }
            if (now - last >= 100000u) { last = now; usr::still_working(ring); }
        }
    }
    rogue_fwccb_drain(ring);
    const uint32_t resets_after = rogue_reset_count();
    if (resets_after != resets_before) {
        // The firmware's post-job context restore can race the exec-base
        // reprogramming and reset the TDM context before the job starts.
        // The failed block was consumed without touching the target, so
        // resubmitting the same clear after the restore settles is safe.
        if (attempt + 1u < kMaxAttempts) {
            ++g_rt.clear_retries;
            usr::sleep_ms(ring, 5u);
            retry = true;
            return false;
        }
        const uint64_t pds_now = read_cr64(d, fw::kRegPdsExecBase);
        log_error("context reset", resets_after - resets_before, elapsed);
        usr::KlogLine(ring).s("[pvr-rogue] rt clear fail w=").u(job.width)
            .s(" h=").u(job.height).s(" pitch=").u(job.pitch_bytes)
            .s(" va=0x").x(static_cast<uint32_t>(job.gpu_va >> 32)).x(static_cast<uint32_t>(job.gpu_va))
            .s(" ccb=").u(tq_off).s(" clears=").u(g_rt.clears);
        log_error("reset ccb", tq_off, upd_off);
        log_error("reset pds", static_cast<uint32_t>(pds_after >> 32), static_cast<uint32_t>(pds_now >> 32));
        uint8_t* const hwr = d.aux + fw::kAuxHwrInfoBuf;
        (void)flush_range(ring, hwr, fw::kHwrInfoBufSize);
        usr::KlogLine(ring).s("[pvr-rogue] rt hwr")
            .s(" wridx=").u(vrd32(hwr, 2180u)).s(" cnt=").u(vrd32(hwr, 2176u));
        for (uint32_t i = 0; i < 16u; ++i) {
            const uint32_t base = i * 136u;
            const uint32_t type = vrd32(hwr, base + 72u);
            const uint32_t dm = vrd32(hwr, base + 76u);
            const uint32_t num = vrd32(hwr, base + 60u);
            if (type == 0u && dm == 0u && num == 0u) continue;
            usr::KlogLine(ring).s("[pvr-rogue] rt hwr[").u(i).s("]")
                .s(" num=").u(num).s(" dm=").u(dm).s(" type=").u(type)
                .s(" event=0x").x(vrd32(hwr, base + 64u))
                .s(" rec=0x").x(vrd32(hwr, base + 68u))
                .s(" d0=0x").x(vrd32(hwr, base + 4u)).x(vrd32(hwr, base + 0u))
                .s(" d1=0x").x(vrd32(hwr, base + 12u)).x(vrd32(hwr, base + 8u));
        }
        if (d.kccb_ctl) {
            log_error("kccb rd/wr", vrd32(d.kccb_ctl, 4u), vrd32(d.kccb_ctl, 0u));
            log_error("ccb rd/dep", vrd32(d.client_ccb_ctl, 4u), vrd32(d.client_ccb_ctl, 8u));
        }
        ++g_rt.clear_failures;
        return false;
    }
    if (ufo != ufo_val || elapsed >= 1000u) {
        log_error("UFO timeout", elapsed, ufo);
        ++g_rt.clear_failures;
        return false;
    }
    // The UFO is written while the UPDATE command is consumed; the firmware
    // still has to finish the job and restore context state (which clears the
    // PDS/USC execution base registers).  Wait until the client CCB read and
    // dependency offsets reach the end of our block before the next kick.
    {
        uint64_t t0 = 0, now = 0;
        (void)abi::vdso_monotonic_us(&t0);
        for (;;) {
            (void)flush_range(ring, ctl, fw::kFwCccbCtlSize);
            if (vrd32(ctl, fw::kFwCccbCtlReadOffset) == ccb_end &&
                vrd32(ctl, fw::kFwCccbCtlDepOffset) == ccb_end)
                break;
            (void)abi::vdso_monotonic_us(&now);
            if (now - t0 >= 100000u) break;
        }
    }
    (void)flush_gpu_range(job.gpu_va, uint64_t{job.pitch_bytes} * job.height);
    ++g_rt.clears;
    ++g_rt.completed;
    return true;
}

} // namespace

bool submit_clear_rgba8(uint64_t gpu_va, uint32_t width, uint32_t height,
                        uint32_t pitch_bytes, uint32_t color_word) {
    if (!g_rt.ready || g_rt.hw_lost) return false;
    const ClearJob job{gpu_va, width, height, pitch_bytes, color_word};
    if (!valid_clear_job(job)) return false;
    if (g_rt.clear_pending && !wait_pending_clear()) return false;
    constexpr uint32_t kMaxAttempts = 4u;
    for (uint32_t attempt = 0;; ++attempt) {
        uint32_t ufo_val = 0, ccb_end = 0, resets_before = 0, tq_off = 0, upd_off = 0;
        uint64_t pds_after = 0;
        if (!issue_clear_job(job, ufo_val, ccb_end, resets_before, tq_off, upd_off, pds_after))
            return false;
        bool retry = false;
        if (finish_clear_job(job, ufo_val, ccb_end, resets_before, attempt, tq_off, upd_off, pds_after, retry))
            return true;
        if (!retry || attempt + 1u >= kMaxAttempts) return false;
    }
}

bool submit_clear_rgba8_async(uint64_t gpu_va, uint32_t width, uint32_t height,
                              uint32_t pitch_bytes, uint32_t color_word) {
    if (!g_rt.ready || g_rt.hw_lost) return false;
    const ClearJob job{gpu_va, width, height, pitch_bytes, color_word};
    if (!valid_clear_job(job)) return false;
    if (g_rt.clear_pending && !wait_pending_clear()) return false;
    uint32_t ufo_val = 0, ccb_end = 0, resets_before = 0, tq_off = 0, upd_off = 0;
    uint64_t pds_after = 0;
    if (!issue_clear_job(job, ufo_val, ccb_end, resets_before, tq_off, upd_off, pds_after))
        return false;
    g_rt.clear_pending = true;
    g_rt.pending_clear_gpu_va = job.gpu_va;
    g_rt.pending_clear_width = job.width;
    g_rt.pending_clear_height = job.height;
    g_rt.pending_clear_pitch = job.pitch_bytes;
    g_rt.pending_clear_word = job.color_word;
    g_rt.pending_clear_ufo = ufo_val;
    g_rt.pending_clear_ccb_end = ccb_end;
    g_rt.pending_clear_resets = resets_before;
    g_rt.pending_clear_tq_off = tq_off;
    g_rt.pending_clear_upd_off = upd_off;
    g_rt.pending_clear_pds_after = pds_after;
    return true;
}

bool pending_clear_overlaps(uint64_t gpu_va, uint64_t bytes) {
    if (!g_rt.clear_pending || bytes == 0) return false;
    const uint64_t pend = g_rt.pending_clear_gpu_va;
    const uint64_t size = uint64_t{g_rt.pending_clear_pitch} * g_rt.pending_clear_height;
    return gpu_va < pend + size && pend < gpu_va + bytes;
}

bool wait_pending_clear() {
    if (!g_rt.clear_pending) return true;
    g_rt.clear_pending = false;
    const ClearJob job{g_rt.pending_clear_gpu_va, g_rt.pending_clear_width,
                       g_rt.pending_clear_height, g_rt.pending_clear_pitch,
                       g_rt.pending_clear_word};
    bool retry = false;
    if (finish_clear_job(job, g_rt.pending_clear_ufo, g_rt.pending_clear_ccb_end,
                         g_rt.pending_clear_resets, 0, g_rt.pending_clear_tq_off,
                         g_rt.pending_clear_upd_off, g_rt.pending_clear_pds_after, retry))
        return true;
    if (retry)
        return submit_clear_rgba8(job.gpu_va, job.width, job.height, job.pitch_bytes, job.color_word);
    return false;
}

void release_pc(uint32_t pc_index) {
    if (!g_rt.dev || !g_rt.dev->mmu_pc || pc_index >= mmu::kPcEntries) return;
    wr32(g_rt.dev->mmu_pc, pc_index * 4u, 0u);
    if (g_rt.ring) (void)flush_range(*g_rt.ring, g_rt.dev->mmu_pc, mmu::kPcBytes);
    g_rt.mmu_dirty = true;
}

bool recover_firmware(abi::IoRing& ring) {
    if (!g_rt.ready || g_rt.pd.pa == 0 || !g_rt.ring) return false;
    if (!reboot_firmware(ring)) return false;
    const RogueDevice* const d = rogue_device();
    if (!d || !d->aux || !d->mmu_pc || !d->kccb_ctl || !d->kccb) return false;
    g_rt.dev = d;
    g_rt.ring = &ring;
    g_rt.cdm_ctx_ready = false;
    g_rt.clear_pending = false;
    g_rt.mmu_dirty = true;
    wr32(d->mmu_pc, kSysPcIndex * 4u, mmu::pc_entry(g_rt.pd.pa));
    if (!flush_range(ring, d->mmu_pc, mmu::kPcBytes)) return false;
    if (!sync_mmu()) return false;
    if (!slc_flush_inval()) return false;
    return true;
}

void dump_va_state(abi::IoRing& ring, uint64_t va) {
    const char* where = "unmapped";
    if (g_rt.ready) {
        for (size_t i = 0; i < g_rt.maps.size(); ++i) {
            const SysMap& m = g_rt.maps[i];
            if (va >= m.gpu_va && va < m.gpu_va + m.size) {
                usr::KlogLine(ring).s("[rtva] fault in live map gva=0x").x(static_cast<uint32_t>(m.gpu_va >> 32)).x(static_cast<uint32_t>(m.gpu_va))
                    .s(" size=0x").x(static_cast<uint32_t>(m.size >> 32)).x(static_cast<uint32_t>(m.size))
                    .s(" off=0x").x(static_cast<uint32_t>(m.off))
                    .s(" +0x").x(static_cast<uint32_t>(va - m.gpu_va));
                where = "live";
                break;
            }
        }
        for (uint32_t r = 0; r < g_rt.recycle_count; ++r) {
            const SysMap& m = g_rt.recycle[r];
            if (va >= m.gpu_va && va < m.gpu_va + m.size)
                usr::KlogLine(ring).s("[rtva] fault in recycle map gva=0x").x(static_cast<uint32_t>(m.gpu_va >> 32)).x(static_cast<uint32_t>(m.gpu_va))
                    .s(" size=0x").x(static_cast<uint32_t>(m.size >> 32)).x(static_cast<uint32_t>(m.size));
        }
    }
    if (where[0] == 'u')
        usr::KlogLine(ring).s("[rtva] fault va=0x").x(static_cast<uint32_t>(va >> 32)).x(static_cast<uint32_t>(va)).s(" not in maps");
    uint32_t n = g_hist_n < kMapHist ? g_hist_n : kMapHist;
    if (n > 32u) n = 32u;
    for (uint32_t j = 0; j < n; ++j) {
        const MapEvent& e = g_hist[(g_hist_n - n + j) % kMapHist];
        usr::KlogLine(ring).s("[rthist] ").s(e.op == 1 ? "take" : e.op == 2 ? "recycle" : e.op == 3 ? "unmap" : e.op == 5 ? "phys" : "?")
            .s(" gva=0x").x(static_cast<uint32_t>(e.va >> 32)).x(static_cast<uint32_t>(e.va))
            .s(" size=0x").x(static_cast<uint32_t>(e.size >> 32)).x(static_cast<uint32_t>(e.size))
            .s(" off=0x").x(static_cast<uint32_t>(e.off));
    }
}

uint32_t clear_count() { return g_rt.clears; }
uint32_t clear_failure_count() { return g_rt.clear_failures; }
uint32_t clear_retry_count() { return g_rt.clear_retries; }

bool submit_cdm(uint64_t ctrl_stream_va, uint32_t flags) {
    if (!g_rt.ready || g_rt.hw_lost || !ctrl_stream_va) return false;
    if ((ctrl_stream_va & 3u) != 0u || (ctrl_stream_va >> 40) != 0u) return false;
    const bool coherent = g_rt.dev && g_rt.dev->dev_info && g_rt.dev->dev_info->slc_coherent;
    if (!coherent && !slc_flush_inval()) {
        log_error("CDM SLC flush/inval failed");
        return false;
    }
    if (g_rt.mmu_dirty && !sync_mmu()) {
        log_error("CDM MMU cache sync failed");
        return false;
    }
    const RogueDevice& d = *g_rt.dev;
    abi::IoRing& ring = *g_rt.ring;
    if (!d.aux) return false;

    if (!g_rt.cdm_ctx_ready) {
        uint8_t* const ctx = d.aux + fw::kAuxCdmCtx;
        uint8_t* const ctl = d.aux + fw::kAuxCdmCtl;
        uint8_t* const ccb = d.aux + fw::kAuxCdmCcb;
        __builtin_memset(ctx, 0, fw::kFwCommonCtxSize);
        __builtin_memset(ctl, 0, fw::kFwCccbCtlSize);
        __builtin_memset(d.aux + fw::kAuxCdmState, 0, 0x600u);
        __builtin_memset(ccb, 0, fw::kAuxClientCcbBytes);
        wr32(ctx, fw::kFwCommonCtxCcbCtl, aux_fw(fw::kAuxCdmCtl));
        wr32(ctx, fw::kFwCommonCtxCcb, aux_fw(fw::kAuxCdmCcb));
        wr32(ctx, fw::kFwCommonCtxState, aux_fw(fw::kAuxCdmState));
        wr32(ctx, fw::kFwCommonCtxMiscFlags, fw::kFwCommonCtxMiscHasDeferCount);
        wr32(ctx, fw::kFwCommonCtxDM, fw::kFwDmCdm);
        wr32(ctx, fw::kFwCommonCtxMaxDeadline, fw::kFwMaxDeadlineMs);
        wr32(ctx, fw::kFwCommonCtxFWMemCtx, aux_fw(fw::kAuxFwMemCtx));
        wr32(ctx, fw::kFwCommonCtxServerID, 4u);
        wr32(ctl, fw::kFwCccbCtlWrapMask, fw::kAuxClientCcbBytes - 1u);
        (void)flush_range(ring, ctx, fw::kFwCommonCtxSize);
        (void)flush_range(ring, ctl, fw::kFwCccbCtlSize);
        (void)flush_range(ring, d.aux + fw::kAuxCdmState, 0x600u);
        g_rt.cdm_ctx_ready = true;
    }

    uint8_t* const ctl = d.aux + fw::kAuxCdmCtl;
    uint8_t* const ccb = d.aux + fw::kAuxCdmCcb;
    constexpr uint32_t kCmdBlockBytes = fw::kFwCcbHeaderSize + fw::kCmdCdmPayloadBytes; // 0x70
    constexpr uint32_t kUpdBytes = fw::kFwCcbHeaderSize + fw::kFwUfoSize;               // 0x18
    constexpr uint32_t kTotalBytes = kCmdBlockBytes + kUpdBytes;                        // 0x88

    for (uint32_t attempt = 0; attempt < 4u; ++attempt) {
        (void)flush_range(ring, ctl, fw::kFwCccbCtlSize);
        uint32_t off = vrd32(ctl, fw::kFwCccbCtlReadOffset);
        if ((off & 7u) != 0u || off >= fw::kAuxClientCcbBytes) return false;
        if (off + kTotalBytes + fw::kFwCcbHeaderSize > fw::kAuxClientCcbBytes) {
            const uint32_t remain = fw::kAuxClientCcbBytes - off;
            if (remain < fw::kFwCcbHeaderSize) return false;
            __builtin_memset(ccb + off, 0, remain);
            wr32(ccb, off + fw::kFwCcbHeaderType, fw::kFwCcbCmdPadding);
            wr32(ccb, off + fw::kFwCcbHeaderSizeField, remain - fw::kFwCcbHeaderSize);
            (void)flush_range(ring, ccb + off, fw::kFwCcbHeaderSize);
            off = 0u;
        }
        const uint32_t upd_off = off + kCmdBlockBytes;
        __builtin_memset(ccb + off, 0, kTotalBytes);
        wr32(ccb, off + fw::kFwCcbHeaderType, fw::kFwCcbCmdCdm);
        wr32(ccb, off + fw::kFwCcbHeaderSizeField, fw::kCmdCdmPayloadBytes);
        wr64(ccb, off + fw::kFwCcbHeaderSize + fw::kCmdCdmCtrlStreamBaseOff, ctrl_stream_va);
        wr32(ccb, off + fw::kFwCcbHeaderSize + fw::kCmdCdmFlagsOff, flags);

        const uint32_t ufo_val = 0xC0DE0001u + (g_rt.cdm_ufo_seq++ & 0xFFFFu);
        wr32(ccb, upd_off + fw::kFwCcbHeaderType, fw::kFwCcbCmdUpdate);
        wr32(ccb, upd_off + fw::kFwCcbHeaderSizeField, fw::kFwUfoSize);
        wr32(ccb, upd_off + fw::kFwCcbHeaderSize + fw::kFwUfoAddr, aux_fw(fw::kAuxCdmUfo));
        wr32(ccb, upd_off + fw::kFwCcbHeaderSize + fw::kFwUfoValue, ufo_val);
        wr32(d.aux, fw::kAuxCdmUfo, fw::kKickUfoSentinel);
        (void)flush_range(ring, ccb + off, kTotalBytes);
        (void)flush_range(ring, d.aux + fw::kAuxCdmUfo, 4u);

        program_exec_bases(d);
        const uint32_t resets_before = rogue_reset_count();
        uint8_t cmd[fw::kKccbCmdSize]{};
        wr32(cmd, 0, fw::kKccbCmdKick);
        wr32(cmd, fw::kKccbKickContextOffset, aux_fw(fw::kAuxCdmCtx));
        wr32(cmd, fw::kKccbKickCwOffOffset, upd_off + kUpdBytes);
        wr32(cmd, fw::kKccbKickCwWrapOffset, fw::kAuxClientCcbBytes - 1u);
        uint32_t slot = 0, rtn = 0;
        if (!rogue_kccb_submit(ring, cmd, sizeof(cmd), 500u, &slot, &rtn)) {
            log_error("CDM KICK submit failed", slot, rtn);
            return false;
        }
        ++g_rt.submitted;

        uint32_t ufo = 0, elapsed = 0;
        for (;;) {
            (void)flush_range(ring, d.aux + fw::kAuxCdmUfo, 4u);
            ufo = vrd32(d.aux, fw::kAuxCdmUfo);
            if (ufo == ufo_val || elapsed >= 1000u) break;
            if ((elapsed % 100u) == 99u) usr::still_working(ring);
            usr::sleep_ms(ring, 1u);
            ++elapsed;
        }
        rogue_fwccb_drain(ring);
        if (rogue_reset_count() != resets_before) {
            if (attempt + 1u < 4u) {
                usr::sleep_ms(ring, 5u);
                continue;
            }
            log_error("CDM context reset", elapsed, ufo);
            return false;
        }
        if (ufo != ufo_val || elapsed >= 1000u) {
            log_error("CDM UFO timeout", elapsed, ufo);
            return false;
        }
        const uint32_t ccb_end = (off + kTotalBytes) & (fw::kAuxClientCcbBytes - 1u);
        for (uint32_t ms = 0; ms <= 100u; ++ms) {
            (void)flush_range(ring, ctl, fw::kFwCccbCtlSize);
            if (vrd32(ctl, fw::kFwCccbCtlReadOffset) == ccb_end &&
                vrd32(ctl, fw::kFwCccbCtlDepOffset) == ccb_end)
                break;
            usr::sleep_ms(ring, 1u);
        }
        ++g_rt.completed;
        return true;
    }
    return false;
}
uint64_t fence() { return g_rt.submitted; }
bool fence_passed(uint64_t token) { return token <= g_rt.completed; }
void wait_idle() { (void)wait_pending_clear(); }
bool lost() { return g_rt.hw_lost || !g_rt.ready; }

} // namespace pvr::rogue::rt
