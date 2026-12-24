// Apple Silicon AGX (G13-G17) GPU driver: chip detection, UAT/TTBAT, ASC/M3 mailbox, and work queues
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/fdt_prop.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "common/mem.h"
#include "common/pci_client.h"
#include "common/vec.h"
#include "drivers/apple-agx/regs.h"
#include "drivers/apple-agx/uat.h"
#include "drivers/fb_drv.h"
#include "usr/usr.h"

namespace fb {
namespace {

using namespace apple_agx;

constexpr uint32_t kDmaPoolChunkBytes = 64u * 1024u; // 64 KiB DMA chunks -> yields at least three 16 KiB-aligned pages
constexpr uint32_t kQueueDmaBytes     = 16384u;      // One 16 KiB UAT page per work queue (ring + state + stamp + microseq)
constexpr uint64_t kFwQueueVaBase     = 0x0000010000000000ULL >> 4; // 64 GiB mark inside 40-bit kernel UAT VA space

struct DmaChunk {
    uint8_t* cpu = nullptr;
    uint64_t pa = 0u;
    uint32_t bytes = 0u;
    uint32_t next_off = 0u;
};

struct AgxDevice {
    abi::IoRing* ring = nullptr;
    const ChipInfo* chip = nullptr;
    uintptr_t sgx_va = 0u;
    uint32_t  sgx_size = 0u;
    uintptr_t asc_va = 0u;
    uint32_t  asc_size = 0u;
    MboxKind  mbox_kind = MboxKind::kAscV4;

    usr::Vec<DmaChunk> dma_pool{};
    uat::Ttbat ttbat{};
    uat::UatPageTable kern_pt{}; // TTBR1 (context 0 firmware/kernel VA space)
    uat::UatPageTable user_pt{}; // TTBR0 (context 0 default user VA space)

    WorkQueueDesc ta_queue{};
    WorkQueueDesc render_queue{};
    WorkQueueDesc compute_queue{};
    MicroseqSubmit microseq{};

    uint32_t fw_abi = kFwAbiUnknown;
    uint64_t rtkit_eps = 0u;
    bool uat_ready = false;
    bool queues_ready = false;
    bool fw_ready = false; // True only when ASC GPU firmware boots and validates ABI

    // Previous display status hook chained when attaching to an existing FbDev.
    void (*prev_status)(FbDev*, gpu::Vec<char>&) = nullptr;
};

// Pointer avoids a global destructor (required by -fno-c++-static-destructors).
AgxDevice* g_agx = nullptr;

void append_str(gpu::Vec<char>& out, const char* s) {
    while (s && *s) (void)out.push(*s++);
}

void append_u64(gpu::Vec<char>& out, uint64_t v) {
    char tmp[24];
    uint32_t n = 0u;
    do tmp[n++] = static_cast<char>('0' + (v % 10u)); while (v /= 10u);
    while (n) (void)out.push(tmp[--n]);
}

void append_hex32(gpu::Vec<char>& out, uint32_t v) {
    for (int i = 28; i >= 0; i -= 4) {
        (void)out.push("0123456789abcdef"[(v >> i) & 15u]);
    }
}

uint64_t asc_r64(uintptr_t addr) {
#if __SIZEOF_POINTER__ == 8
    return abi::le64_to_cpu(*reinterpret_cast<volatile uint64_t*>(addr));
#else
    const uint32_t lo = usr::mmio_le_r32(addr);
    const uint32_t hi = usr::mmio_le_r32(addr + 4u);
    return static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
#endif
}

void asc_w64(uintptr_t addr, uint64_t val) {
#if __SIZEOF_POINTER__ == 8
    *reinterpret_cast<volatile uint64_t*>(addr) = abi::cpu_to_le64(val);
#else
    usr::mmio_le_w32(addr, static_cast<uint32_t>(val & 0xFFFFFFFFu));
    usr::mmio_le_w32(addr + 4u, static_cast<uint32_t>(val >> 32));
#endif
}

bool asc_can_send(const AgxDevice& d) {
    const MboxRegs r = mbox_regs(d.mbox_kind);
    return d.asc_va && d.asc_size >= r.min_mmio_bytes &&
           (usr::mmio_le_r32(d.asc_va + r.a2i_ctrl) & kAscMboxFull) == 0u;
}

bool asc_has_msg(const AgxDevice& d) {
    const MboxRegs r = mbox_regs(d.mbox_kind);
    return d.asc_va && d.asc_size >= r.min_mmio_bytes &&
           (usr::mmio_le_r32(d.asc_va + r.i2a_ctrl) & kAscMboxEmpty) == 0u;
}

bool asc_send(const AgxDevice& d, uint8_t ep, uint64_t msg0) {
    if (!asc_can_send(d)) return false;
    const MboxRegs r = mbox_regs(d.mbox_kind);
    usr::io_mb();
    asc_w64(d.asc_va + r.a2i_send0, msg0);
    asc_w64(d.asc_va + r.a2i_send1, static_cast<uint64_t>(ep));
    usr::io_mb();
    return true;
}

bool asc_recv(const AgxDevice& d, uint8_t& ep, uint64_t& msg0) {
    if (!asc_has_msg(d)) return false;
    const MboxRegs r = mbox_regs(d.mbox_kind);
    usr::io_mb();
    msg0 = asc_r64(d.asc_va + r.i2a_recv0);
    const uint64_t msg1 = asc_r64(d.asc_va + r.i2a_recv1);
    ep = static_cast<uint8_t>(msg1 & 0xFFu);
    usr::io_mb();
    return true;
}

bool asc_poll_recv(const AgxDevice& d, uint8_t& ep, uint64_t& msg0, uint32_t timeout_ms) {
    if (!d.asc_va) return false;
    for (uint32_t t = 0u; t <= timeout_ms; ++t) {
        if (asc_recv(d, ep, msg0)) return true;
        if (t < timeout_ms && d.ring) usr::sleep_ms(*d.ring, 1u);
    }
    return false;
}

// Allocate a zeroed 16 KiB physically aligned DMA page from the dynamic DMA chunk pool.
bool alloc_16k_dma_page(void* ctx, uat::TablePage& out) {
    auto* d = static_cast<AgxDevice*>(ctx);
    if (!d || !d->ring) return false;

    for (size_t i = 0u; i < d->dma_pool.size(); ++i) {
        DmaChunk& c = d->dma_pool[i];
        if (c.next_off + uat::kPageSize <= c.bytes) {
            out.cpu = reinterpret_cast<uint64_t*>(c.cpu + c.next_off);
            out.pa = c.pa + c.next_off;
            c.next_off += static_cast<uint32_t>(uat::kPageSize);
            __builtin_memset(out.cpu, 0, uat::kPageSize);
            return true;
        }
    }

    uint64_t pa = 0u, va = 0u;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, kDmaPoolChunkBytes, abi::kDmaWc, 185);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(*d->ring, sqe) != 0 || !pa || !va) return false;

    // Align up inside the 64 KiB DMA allocation to a 16 KiB physical boundary.
    const uint64_t aligned_pa = (pa + uat::kPageMask) & ~uat::kPageMask;
    const uint32_t lead = static_cast<uint32_t>(aligned_pa - pa);
    if (lead + uat::kPageSize > kDmaPoolChunkBytes) return false;

    DmaChunk chunk{};
    chunk.cpu = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)) + lead;
    chunk.pa = aligned_pa;
    chunk.bytes = (kDmaPoolChunkBytes - lead) & ~static_cast<uint32_t>(uat::kPageMask);
    chunk.next_off = static_cast<uint32_t>(uat::kPageSize);
    if (!d->dma_pool.push(chunk)) return false;

    out.cpu = reinterpret_cast<uint64_t*>(chunk.cpu);
    out.pa = chunk.pa;
    __builtin_memset(out.cpu, 0, uat::kPageSize);
    return true;
}

void release_16k_dma_page(void*, const uat::TablePage&) {
    // Pages stay owned by AgxDevice::dma_pool for the lifetime of gpu-srv.
}

bool resolve_asc_mailbox(abi::IoRing& ring, const abi::PlatformDevInfo& dev, const ChipInfo& chip,
                         uintptr_t& asc_va, uint32_t& asc_size, MboxKind& mbox_kind) {
    uint32_t agx_idx = abi::kDtNotPlatform;
    usr::for_each_platform_dev(ring, [&](uint32_t idx, const abi::PlatformDevInfo& info) {
        if (info.kind == abi::kPlatformAppleAgx && info.mmio_phys == dev.mmio_phys) {
            agx_idx = idx;
            return false;
        }
        return true;
    }, abi::kPlatformAppleAgx);

    if (agx_idx != abi::kDtNotPlatform) {
        abi::DtPhandleTarget target{};
        usr::Vec<uint32_t> cells;
        if (usr::dt_phandle(ring, agx_idx, "mboxes", "#mbox-cells", 0u, target, cells) >= 0 &&
            target.dev_index != abi::kDtNotPlatform) {
            abi::PlatformDevInfo mdev{};
            abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&mdev), sizeof(mdev),
                                       abi::kDevMapPlatform, 186);
            q.aux[0] = target.dev_index;
            q.aux[1] = target.kind;
            if (usr::ring_call(ring, q) == 0 && mdev.mmio_va) {
                MboxKind kind = MboxKind::kAscV4;
                if (mdev.compat[0] != '\0') {
                    kind = mbox_kind_from_compat(mdev.compat);
                } else if (chip.gen >= Gen::kG15 &&
                           mdev.mmio_size >= kM3MinMmioBytes && mdev.mmio_size < kAscMinMmioBytes) {
                    kind = MboxKind::kM3V2;
                }
                if (mdev.mmio_size >= mbox_regs(kind).min_mmio_bytes) {
                    asc_va = static_cast<uintptr_t>(mdev.mmio_va);
                    asc_size = mdev.mmio_size;
                    mbox_kind = kind;
                    return true;
                }
            }
        }
    }
    return false;
}

bool init_work_queue(AgxDevice& d, WorkQueueDesc& q, QueueType type, uint32_t channel_id, uint64_t gpu_va) {
    uat::TablePage page{};
    if (!alloc_16k_dma_page(&d, page)) return false;
    if (!d.kern_pt.map_page(gpu_va, page.pa, uat::kAttrsKernelUncached)) return false;

    auto* base = reinterpret_cast<uint8_t*>(page.cpu);
    // Partition the 16 KiB page:
    //   [0x0000 .. 0x03FF]: WorkQueue ring entries (128 * 8B = 1024B)
    //   [0x0400 .. 0x043F]: Shared rptr/wptr queue state block
    //   [0x0440 .. 0x047F]: Stamp counter value word
    //   [0x1000 .. 0x3FFF]: Microsequence scratch buffer (12 KiB)
    q.type = type;
    q.channel_id = channel_id;
    q.capacity = kWorkQueueRingEntries;
    q.wptr = 0u;
    q.rptr = 0u;
    q.ring_gpu_va = gpu_va;
    q.ring_cpu = base;
    q.state_gpu_va = gpu_va + 0x0400u;
    q.state_cpu = base + 0x0400u;
    q.stamp.gpu_va = gpu_va + 0x0440u;
    q.stamp.cpu = reinterpret_cast<uint32_t*>(base + 0x0440u);
    q.stamp.submitted = 0u;

    if (type == QueueType::k3d) {
        d.microseq.reset(gpu_va + 0x1000u, base + 0x1000u, kQueueDmaBytes - 0x1000u);
    }
    return true;
}

// Probe ASC/M3 GPU firmware over RTKit mailbox with a bounded timeout.
// Validates firmware ABI version before setting fw_ready.
bool probe_asc_firmware(AgxDevice& d) {
    if (!d.asc_va || d.asc_size < mbox_regs(d.mbox_kind).min_mmio_bytes) return false;

    uint8_t ep = 0u;
    uint64_t msg0 = 0u;
    if (!asc_poll_recv(d, ep, msg0, 10u)) return false;

    bool have_fw_ep = false;
    for (uint32_t step = 0u; step < 16u; ++step) {
        if (step > 0u && !asc_poll_recv(d, ep, msg0, 5u)) break;
        if (ep != kEpMgmt) continue;

        const uint8_t mtype = static_cast<uint8_t>((msg0 >> 52) & 0xFFu);
        if (mtype == kRtkitHello) {
            const uint16_t max_v = static_cast<uint16_t>((msg0 >> 16) & 0xFFFFu);
            const uint64_t ack = (static_cast<uint64_t>(kRtkitHelloAck) << 52) |
                                 static_cast<uint64_t>(max_v) | (static_cast<uint64_t>(max_v) << 16);
            (void)asc_send(d, kEpMgmt, ack);
        } else if (mtype == kRtkitEpMap) {
            const uint32_t base = static_cast<uint32_t>((msg0 >> 32) & 0x7u);
            const uint32_t mask = static_cast<uint32_t>(msg0 & 0xFFFFFFFFu);
            const bool last = ((msg0 >> 51) & 1u) != 0u;
            if (base < 2u) d.rtkit_eps |= (static_cast<uint64_t>(mask) << (base * 32u));
            const uint64_t ack = (static_cast<uint64_t>(kRtkitEpMap) << 52) |
                                 (static_cast<uint64_t>(base) << 32) | (last ? (1ULL << 51) : 0ULL);
            (void)asc_send(d, kEpMgmt, ack);
            if (last) {
                have_fw_ep = ((d.rtkit_eps >> kEpFwControl) & 1u) != 0u;
                break;
            }
        }
    }

    if (!have_fw_ep) return false;

    // Start the firmware control endpoint and wait for an explicit validated ABI announcement.
    const uint64_t start_msg = (static_cast<uint64_t>(kRtkitStartEp) << 52) |
                               (static_cast<uint64_t>(kEpFwControl) << 32) | 1ULL;
    (void)asc_send(d, kEpMgmt, start_msg);

    if (asc_poll_recv(d, ep, msg0, 10u) && ep == kEpFwControl) {
        const uint32_t announced_abi = static_cast<uint32_t>(msg0 & 0xFFFFFFu);
        if (is_supported_fw_abi(announced_abi)) {
            d.fw_abi = announced_abi;
            return true;
        }
    }
    return false;
}

void append_caps(gpu::Vec<char>& out, ChipCaps caps) {
    if (caps == kCapNone) {
        append_str(out, "none");
        return;
    }
    const char* sep = "";
    auto add = [&](ChipCaps bit, const char* name) {
        if ((caps & bit) == 0u) return;
        append_str(out, sep);
        append_str(out, name);
        sep = ",";
    };
    add(kCapDynamicCaching, "dyn-cache");
    add(kCapHwRayTracing,   "rt");
    add(kCapMeshShaders,    "mesh");
    add(kCapUat48Bit,       "uat48");
}

void agx_status(FbDev* self, gpu::Vec<char>& out) {
    if (g_agx && g_agx->prev_status) g_agx->prev_status(self, out);
    if (!g_agx || !g_agx->chip) return;
    const AgxDevice& d = *g_agx;
    append_str(out, " gpu=apple-agx-");
    append_str(out, d.chip->gpu_name);
    append_str(out, " gen=");
    append_str(out, gen_name(d.chip->gen));
    append_str(out, " cores=");
    append_u64(out, d.chip->max_cores);
    append_str(out, " clusters=");
    append_u64(out, d.chip->clusters);
    append_str(out, " dies=");
    append_u64(out, d.chip->dies);
    append_str(out, " va=");
    append_u64(out, d.chip->uat_va_bits);
    append_str(out, " caps=");
    append_caps(out, d.chip->caps);
    append_str(out, " mbox=");
    append_str(out, d.asc_va ? mbox_kind_name(d.mbox_kind) : "none");
    append_str(out, " uat=");
    append_str(out, d.uat_ready ? "ok" : "off");
    append_str(out, " queues=");
    append_u64(out, d.queues_ready ? 3u : 0u);
    append_str(out, " fw=");
    if (d.fw_ready) {
        append_str(out, "0x");
        append_hex32(out, d.fw_abi);
    } else {
        append_str(out, "sw-fallback");
    }
}

} // namespace

FbDev* probe_apple_agx(abi::IoRing& ring, const abi::PlatformDevInfo& dev, FbDev* display) {
    if (dev.kind != abi::kPlatformAppleAgx) return nullptr;

    const ChipInfo* chip = lookup_chip(dev.compat);
    if (!chip) {
        usr::KlogLine(ring).s("[apple-agx] unrecognized compatible: ").s(dev.compat[0] ? dev.compat : "(empty)");
        return nullptr;
    }

    if (!g_agx) {
        g_agx = usr::make<AgxDevice>();
        if (!g_agx) return nullptr;
    }
    AgxDevice& d = *g_agx;
    d.ring = &ring;
    d.chip = chip;
    d.sgx_va = static_cast<uintptr_t>(dev.mmio_va);
    d.sgx_size = dev.mmio_size;

    // 1. Initialize TTBAT (64 contexts) + kernel (TTBR1) & user (TTBR0) 16 KiB 3-level UAT page tables.
    uat::TablePage ttbat_page{};
    if (alloc_16k_dma_page(&d, ttbat_page) &&
        d.ttbat.init(ttbat_page) &&
        d.kern_pt.init(alloc_16k_dma_page, release_16k_dma_page, &d) &&
        d.user_pt.init(alloc_16k_dma_page, release_16k_dma_page, &d) &&
        d.ttbat.set_context(0u, d.user_pt.root_pa(), d.kern_pt.root_pa())) {
        d.uat_ready = true;
        if (d.sgx_va && d.sgx_size >= kRegUatTlbStatus + 4u) {
            d.ttbat.program_hw(d.sgx_va);
            (void)d.kern_pt.flush_tlb(d.sgx_va, 0u, true);
        }
    }

    // 2. Allocate and UAT-map firmware work-queue rings (TA, 3D, Compute) + stamp counters + microsequence buffer.
    if (d.uat_ready) {
        const bool q_ta = init_work_queue(d, d.ta_queue, QueueType::kTa, 0u, kFwQueueVaBase + 0u * kQueueDmaBytes);
        const bool q_3d = init_work_queue(d, d.render_queue, QueueType::k3d, 1u, kFwQueueVaBase + 1u * kQueueDmaBytes);
        const bool q_cs = init_work_queue(d, d.compute_queue, QueueType::kCompute, 2u, kFwQueueVaBase + 2u * kQueueDmaBytes);
        d.queues_ready = q_ta && q_3d && q_cs;
        if (d.queues_ready && d.sgx_va && d.sgx_size >= kRegUatTlbStatus + 4u) {
            (void)d.kern_pt.flush_tlb(d.sgx_va, 0u, true);
        }
    }

    // 3. Probe companion ASC v4 / M3 v2 RTKit mailbox channel and validate firmware ABI version.
    (void)resolve_asc_mailbox(ring, dev, *chip, d.asc_va, d.asc_size, d.mbox_kind);
    d.fw_ready = d.uat_ready && d.queues_ready && probe_asc_firmware(d);

    // Per coding-style ("Offer it only when it works"): never advertise incomplete HW 3D acceleration.
    // Attach diagnostic status to the active display FbDev while keeping hw_3d_accel=false so gpu-srv
    // cleanly uses the software 3D pipeline over DCP / DCPext / boot-fb until full ASC firmware bring-up is active.
    if (display) {
        display->hw_3d_accel = false;
        if (display->hw_status != agx_status) {
            d.prev_status = display->hw_status;
            display->hw_status = agx_status;
        }
    }

    usr::KlogLine(ring).s("[apple-agx] ").s(chip->soc_name).s(" ").s(chip->gpu_name)
        .s(" gen=").s(gen_name(chip->gen))
        .s(" cores=").u(chip->max_cores).s(" clusters=").u(chip->clusters).s(" dies=").u(chip->dies)
        .s(" va=").u(chip->uat_va_bits).s(" caps=0x").x(chip->caps)
        .s(" mbox=").s(d.asc_va ? mbox_kind_name(d.mbox_kind) : "none")
        .s(" uat=").s(d.uat_ready ? "ok" : "err")
        .s(" queues=").u(d.queues_ready ? 3u : 0u)
        .s(" fw=").s(d.fw_ready ? "ready" : "unavailable(sw-3d)");

    // AGX is a render-only GPU; display scanout stays owned by apple-dcp or boot-fb.
    return nullptr;
}

} // namespace fb
