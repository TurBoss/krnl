// Apple AGX GPU driver: devicetree resources, firmware boot over RTKit and the gpu-srv backend of the encoder
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The firmware is the one m1n1 left loaded with its initdata blobs; it is never part of this driver. Boot and command
// protocol as documented by Asahi Linux drm/asahi; see fw.cc and submit.cc.

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/apple_rtkit.h"
#include "common/cmdline.h"
#include "common/fdt_prop.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "common/mem.h"
#include "common/pci_client.h"
#include "common/ring_client.h"
#include "drivers/apple-agx/fw.h"
#include "drivers/apple-agx/hooks.h"
#include "drivers/apple-agx/regs.h"
#include "drivers/fb_drv.h"

namespace fb {
namespace {

using namespace apple_agx;

constexpr uint32_t kCpuPage = 4096;
constexpr uint32_t kGroupPages = uat::kPage / kCpuPage;

struct AppMsg {
    uint8_t ep;
    uint64_t msg;
};

// Blob of a reserved region, copied out of its device mapping
struct Blob {
    uint8_t* data = nullptr;
    uint64_t bytes = 0;
};

struct AgxDevice {
    abi::IoRing* ring = nullptr;
    uint32_t dev_index = abi::kDtNotPlatform;
    const ChipInfo* chip = nullptr;
    uintptr_t asc_va = 0, sgx_va = 0;
    uint64_t sgx_size = 0;
    uint32_t compat[3] = {};
    uint32_t id_version = 0, cores = 0;
    apple::Rtkit rtk;
    gpu::Vec<AppMsg> inbox;
    Firmware fw;
    BootInfo boot;
    Blob blobs[3];
    FbDev* display = nullptr;
    void (*prev_status)(FbDev*, gpu::Vec<char>&) = nullptr;
    bool (*prev_rest)(FbDev*) = nullptr;
    const char* state = "off";
    const char* why = nullptr;
    bool fw_on = false, pipe_on = false, cached = false, reported_lost = false;
    uint32_t reported_failed = 0;
    uint32_t irq_line = 0;
    uint64_t irqs = 0;
};

AgxDevice* g_agx = nullptr; // a pointer: no global destructor

void append_str(gpu::Vec<char>& out, const char* s) {
    while (s && *s) (void)out.push(*s++);
}

void append_u64(gpu::Vec<char>& out, uint64_t v) {
    char tmp[24];
    uint32_t n = 0;
    do tmp[n++] = static_cast<char>('0' + v % 10); while (v /= 10);
    while (n) (void)out.push(tmp[--n]);
}

void append_hex(gpu::Vec<char>& out, uint64_t v) {
    append_str(out, "0x");
    bool any = false;
    for (int i = 60; i >= 0; i -= 4) {
        const uint32_t d = (v >> i) & 15;
        if (!d && !any && i) continue;
        any = true;
        (void)out.push("0123456789abcdef"[d]);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Platform for the firmware layer

bool dma_alloc(void* ctx, uint64_t bytes, bool wc, DmaBuf& out) {
    auto& d = *static_cast<AgxDevice*>(ctx);
    out = {};
    bytes = (bytes + uat::kPageMask) & ~uat::kPageMask;
    if (!bytes || bytes > 0x80000000ull) return false;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(bytes),
                               abi::kShmDmaPages | abi::kShmDmaGroup, 0x4a1);
    q.aux[1] = kGroupPages;
    q.aux[2] = uint64_t{1} << d.chip->uat_oas;
    const int32_t id = usr::ring_call(*d.ring, q);
    if (id <= 0) return false;
    uint64_t va = 0;
    const uint32_t cpu_pages = static_cast<uint32_t>(bytes / kCpuPage);
    gpu::Vec<uint64_t> bus;
    q = usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(id), 0, 0, wc || !d.cached ? abi::kMapWc : 0, 0x4a2);
    q.aux[0] = reinterpret_cast<uintptr_t>(&va);
    bool ok = usr::ring_call(*d.ring, q) == 0 && va && bus.resize(cpu_pages);
    if (ok) {
        q = usr::make_sqe(abi::OpCode::kDmaAlloc, static_cast<uint32_t>(id), 0, static_cast<uint32_t>(bytes),
                          abi::kDmaShmPages, 0x4a3);
        q.aux[0] = reinterpret_cast<uintptr_t>(bus.data());
        ok = usr::ring_call(*d.ring, q) == 0;
    }
    // Every 16 KiB GPU page has to be one physically contiguous, aligned group
    for (uint32_t i = 0; ok && i < cpu_pages; i += kGroupPages) {
        ok = !(bus[i] & uat::kPageMask);
        for (uint32_t j = 1; ok && j < kGroupPages; ++j) ok = bus[i + j] == bus[i] + uint64_t{j} * kCpuPage;
        ok = ok && out.pages.push(bus[i]);
    }
    if (!ok) {
        usr::ring_call(*d.ring, usr::make_sqe(abi::OpCode::kShmUnmap, static_cast<uint32_t>(id), 0, 0, 0, 0x4a4));
        out = {};
        return false;
    }
    out.cpu = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va));
    out.bytes = bytes;
    out.handle = static_cast<uint32_t>(id);
    return true;
}

void dma_free(void* ctx, DmaBuf& b) {
    auto& d = *static_cast<AgxDevice*>(ctx);
    if (b.handle) usr::ring_call(*d.ring, usr::make_sqe(abi::OpCode::kShmUnmap, b.handle, 0, 0, 0, 0x4a4));
    b.pages.reset();
    b.cpu = nullptr, b.bytes = 0, b.handle = 0;
}

void tlbi(void* ctx, uint32_t asid, uint64_t va, uint64_t bytes) {
    auto& d = *static_cast<AgxDevice*>(ctx);
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, abi::kDevMapGpuTlbi, 0x4a5);
    q.aux[0] = d.dev_index;
    q.aux[1] = asid;
    q.aux[2] = va;
    q.offset = bytes;
    usr::ring_call(*d.ring, q);
}

uint64_t now_us(void* ctx) { return usr::clock_us(*static_cast<AgxDevice*>(ctx)->ring); }

void delay_us(void* ctx, uint32_t us) {
    auto& d = *static_cast<AgxDevice*>(ctx);
    if (us >= 1000) return usr::sleep_ms(*d.ring, us / 1000);
    const uint64_t end = usr::clock_us(*d.ring) + us;
    while (usr::clock_us(*d.ring) < end) {}
}

// ---------------------------------------------------------------------------------------------------------------
// Firmware link over RTKit

void on_app_msg(void* ctx, uint8_t ep, uint64_t msg) { (void)static_cast<AgxDevice*>(ctx)->inbox.push(AppMsg{ep, msg}); }

bool link_send(void* ctx, uint8_t ep, uint64_t msg) { return static_cast<AgxDevice*>(ctx)->rtk.send_msg(ep, msg); }

bool link_recv(void* ctx, uint8_t& ep, uint64_t& msg) {
    auto& d = *static_cast<AgxDevice*>(ctx);
    for (uint32_t n = 0; d.inbox.empty() && n < 64; ++n)
        if (d.rtk.poll_once() == apple::Rtkit::PollStatus::kEmpty) break;
    if (d.inbox.empty()) return false;
    ep = d.inbox[0].ep, msg = d.inbox[0].msg;
    for (size_t i = 1; i < d.inbox.size(); ++i) d.inbox[i - 1] = d.inbox[i];
    d.inbox.pop();
    return true;
}

uint64_t link_sgx_read64(void* ctx, uint32_t off) {
    auto& d = *static_cast<AgxDevice*>(ctx);
    if (off + 8 > d.sgx_size) return 0;
    const uint64_t lo = usr::mmio_le_r32(d.sgx_va + off), hi = usr::mmio_le_r32(d.sgx_va + off + 4);
    return lo | hi << 32;
}

bool link_crashed(void* ctx) { return static_cast<AgxDevice*>(ctx)->rtk.crashed(); }

bool rtk_buf(void* ctx, uint8_t, size_t size, uint64_t* dva, uintptr_t* va) {
    auto& d = *static_cast<AgxDevice*>(ctx);
    uint8_t* cpu = nullptr;
    if (!d.fw.rtkit_buf(size, *dva, cpu)) return false;
    *va = reinterpret_cast<uintptr_t>(cpu);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Devicetree

bool map_region(AgxDevice& d, const char* name, Region& r) {
    const int32_t idx = usr::dt_name_index(*d.ring, d.dev_index, "memory-region-names", name);
    abi::PlatformDevInfo info{};
    if (idx < 0 || usr::dt_map_region(*d.ring, d.dev_index, static_cast<uint32_t>(idx), info) != 0 || !info.mmio_va)
        return false;
    r.cpu = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(info.mmio_va));
    r.pa = info.mmio_phys;
    r.bytes = info.mmio_size;
    return true;
}

// Device memory takes aligned accesses only
bool copy_blob(AgxDevice& d, const char* name, Blob& b, Region& out) {
    Region r;
    if (!map_region(d, name, r) || !r.bytes) return false;
    b.data = static_cast<uint8_t*>(usr::malloc(r.bytes));
    if (!b.data) return false;
    b.bytes = r.bytes;
    uint64_t i = 0;
    for (; i + 4 <= r.bytes; i += 4) abi::wr_le32(b.data + i, usr::mmio_le_r32(reinterpret_cast<uintptr_t>(r.cpu + i)));
    for (; i < r.bytes; ++i) b.data[i] = *reinterpret_cast<volatile uint8_t*>(r.cpu + i);
    out = {b.data, r.pa, r.bytes};
    return true;
}

bool map_reg(AgxDevice& d, const char* name, uintptr_t& va, uint64_t& bytes) {
    const int32_t idx = usr::dt_name_index(*d.ring, d.dev_index, "reg-names", name);
    abi::PlatformDevInfo info{};
    if (idx < 0 || usr::dt_map_reg(*d.ring, d.dev_index, static_cast<uint32_t>(idx), info) != 0 || !info.mmio_va)
        return false;
    va = static_cast<uintptr_t>(info.mmio_va), bytes = info.mmio_size;
    return true;
}

bool find_dev_index(AgxDevice& d, const abi::PlatformDevInfo& dev) {
    usr::for_each_platform_dev(*d.ring, [&](uint32_t idx, const abi::PlatformDevInfo& info) {
        if (info.mmio_phys != dev.mmio_phys) return true;
        d.dev_index = idx;
        return false;
    }, abi::kPlatformAppleAgx);
    return d.dev_index != abi::kDtNotPlatform;
}

bool map_mailbox(AgxDevice& d, uintptr_t& va, apple::MboxKind& kind) {
    abi::DtPhandleTarget target{};
    usr::Vec<uint32_t> cells;
    if (usr::dt_phandle(*d.ring, d.dev_index, "mboxes", "#mbox-cells", 0, target, cells) < 0 ||
        target.dev_index == abi::kDtNotPlatform)
        return false;
    abi::PlatformDevInfo m{};
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&m), sizeof(m),
                               abi::kDevMapPlatform, 0x4a6);
    q.aux[0] = target.dev_index;
    q.aux[1] = target.kind;
    if (usr::ring_call(*d.ring, q) != 0 || !m.mmio_va) return false;
    va = static_cast<uintptr_t>(m.mmio_va);
    kind = apple::mbox_kind_from_compat(m.compat);
    return true;
}

// "apple,firmware-compat": the firmware interface m1n1 found (driver.rs:181-196)
bool read_compat(AgxDevice& d) {
    usr::Vec<uint8_t> v;
    if (usr::dt_prop(*d.ring, d.dev_index, "apple,firmware-compat", v) < 12 &&
        usr::dt_prop(*d.ring, d.dev_index, "apple,firmware-version", v) < 12)
        return false;
    for (uint32_t i = 0; i < 3; ++i) d.compat[i] = abi::rd_be32(v.data() + 4 * i);
    return true;
}

uint32_t sgx_r32(const AgxDevice& d, uint32_t off) { return off + 4 <= d.sgx_size ? usr::mmio_le_r32(d.sgx_va + off) : 0; }

// Clusters and core masks of the ID registers (regs.rs:208-330)
bool read_ids(AgxDevice& d) {
    d.id_version = sgx_r32(d, kIdVersion);
    const uint32_t gen = d.id_version >> 24, counts1 = sgx_r32(d, kIdCounts1);
    d.cores = counts1 & 0xff;
    uint32_t clusters = 0, n = 0;
    if (gen == 4 || gen == 5) {
        d.boot.core_masks[0] = sgx_r32(d, kCoreMask0), d.boot.core_masks[1] = sgx_r32(d, kCoreMask1);
        clusters = (sgx_r32(d, kIdClusters) >> 12) & 0xff, n = 2;
    } else if (gen == 6) {
        for (uint32_t i = 0; i < 3; ++i) d.boot.core_masks[i] = sgx_r32(d, kCoreMasksG14x + 4 * i);
        clusters = ((counts1 >> 8) & 0xff) * ((counts1 >> 16) & 0xf), n = 3;
    }
    if (!clusters || !d.cores || d.cores > 32 || d.cores * clusters > n * 32) return false;
    if ((gen == 6) != (d.chip->gen == Gen::kG14 && d.chip->variant != Variant::kG)) return false;
    d.boot.num_clusters = clusters, d.boot.cores_per_cluster = d.cores;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Firmware boot

bool boot_firmware(AgxDevice& d, const char*& why) {
    fw::Ver ver;
    if (!read_compat(d)) return why = "no apple,firmware-compat", false;
    if (!fw::select_ver(*d.chip, d.compat, ver)) return why = "unsupported firmware version", false;
    uintptr_t mbox = 0;
    apple::MboxKind kind = apple::MboxKind::kAscV4;
    if (!map_reg(d, "asc", d.asc_va, d.sgx_size) || !map_reg(d, "sgx", d.sgx_va, d.sgx_size))
        return why = "asc/sgx registers", false;
    if (!map_mailbox(d, mbox, kind)) return why = "mailbox", false;
    if (!read_ids(d)) return why = "GPU ID registers do not match the chip", false;
    BootInfo& b = d.boot;
    b.chip = d.chip, b.ver = ver;
    if (!map_region(d, "handoff", b.handoff) || !map_region(d, "ttbs", b.ttbs) ||
        !map_region(d, "pagetables", b.pagetables))
        return why = "UAT reserved memory", false;
    if (!copy_blob(d, "hw-cal-a", d.blobs[0], b.hwdata_a) || !copy_blob(d, "hw-cal-b", d.blobs[1], b.hwdata_b) ||
        !copy_blob(d, "globals", d.blobs[2], b.globals))
        return why = "m1n1 initdata blobs", false;
    if (d.display && d.display->vram_bus && d.display->vram_bytes) {
        b.vram_pa = d.display->vram_bus;
        b.vram_bytes = d.display->vram_bytes;
    }

    // The ASC CPU runs before the handoff (regs.rs:197-203)
    const uintptr_t ctl = d.asc_va + kAscCpuControl;
    usr::mmio_le_w32(ctl, usr::mmio_le_r32(ctl) | kAscCpuRun);

    Platform p;
    p.ctx = &d, p.dma_alloc = dma_alloc, p.dma_free = dma_free, p.tlbi = tlbi, p.delay_us = delay_us, p.now_us = now_us;
    Link l;
    l.ctx = &d, l.send = link_send, l.recv = link_recv, l.sgx_read64 = link_sgx_read64, l.crashed = link_crashed;
    if (!d.fw.init(p, l, b, &why)) return false;

    d.rtk.init(mbox, kind);
    d.rtk.set_buf_alloc(rtk_buf, &d);
    d.rtk.set_app_handler(on_app_msg, &d);
    if (!d.rtk.boot()) return why = "RTKit boot", false;
    if (!d.rtk.start_endpoint(kEpFirmware) || !d.rtk.start_endpoint(kEpDoorbell)) return why = "firmware endpoints", false;
    return d.fw.start(&why);
}

// ---------------------------------------------------------------------------------------------------------------
// gpu-srv backend

void report(AgxDevice& d) {
    FbDev* f = d.display;
    if (!f) return;
    if (d.fw.lost() && !d.reported_lost) {
        d.reported_lost = true;
        f->hw_lost = true;
        d.state = "lost";
        usr::KlogLine(*d.ring).s("[apple-agx] GPU lost: faults=").u(d.fw.stats().faults).s(" timeouts=")
            .u(d.fw.stats().timeouts).s(" addr=0x").x(static_cast<uint32_t>(d.fw.stats().last_fault_addr >> 32))
            .x(static_cast<uint32_t>(d.fw.stats().last_fault_addr));
        if (f->gpu_reset) f->gpu_reset(f, GpuReset{false, false, 0, 0, 0});
        return;
    }
    // Commands the firmware recovered from: their results are lost, the GPU works on
    const uint32_t failed = d.fw.stats().failed;
    if (failed != d.reported_failed) {
        d.reported_failed = failed;
        usr::KlogLine(*d.ring).s("[apple-agx] command failed: faults=").u(d.fw.stats().faults).s(" info=0x")
            .x(d.fw.stats().last_fault_info).s(" addr=0x").x(static_cast<uint32_t>(d.fw.stats().last_fault_addr >> 32))
            .x(static_cast<uint32_t>(d.fw.stats().last_fault_addr));
        if (f->gpu_reset) f->gpu_reset(f, GpuReset{true, false, 0, 0, 0});
    }
}

AgxDevice& dev_of(void* ctx) { return *static_cast<AgxDevice*>(ctx); }

bool be_alloc(void* ctx, uint64_t bytes, uint32_t align, bool usc, uint64_t& va, uint8_t*& cpu) {
    return dev_of(ctx).fw.pass_alloc(bytes, align, usc, va, cpu);
}
bool be_code_alloc(void* ctx, uint64_t bytes, uint64_t& va, uint8_t*& cpu) { return dev_of(ctx).fw.code_alloc(bytes, va, cpu); }
void be_code_free(void* ctx, uint64_t va) { dev_of(ctx).fw.code_free(va); }
uint64_t be_va(void* ctx, uint64_t vram) { return dev_of(ctx).fw.vram_va(vram); }

uint8_t* be_cpu(void* ctx, uint64_t vram) {
    AgxDevice& d = dev_of(ctx);
    if (vram < d.boot.vram_bytes) return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d.display->pixels)) + vram;
    return d.fw.cpu(vram);
}
const uint8_t* be_cpu_const(void* ctx, uint64_t vram) { return be_cpu(ctx, vram); }

bool be_submit(void* ctx, const enc::Pass& p, const enc::PassWords& w, uint64_t& seq) {
    AgxDevice& d = dev_of(ctx);
    const char* why = nullptr;
    const bool ok = d.fw.submit_render(p, w, seq, &why);
    if (!ok && why) usr::KlogLine(*d.ring).s("[apple-agx] render: ").s(why);
    report(d);
    return ok;
}

bool be_submit_compute(void* ctx, const enc::ComputePass& p, uint64_t& seq) {
    AgxDevice& d = dev_of(ctx);
    const char* why = nullptr;
    const bool ok = d.fw.submit_compute(p, seq, &why);
    if (!ok && why) usr::KlogLine(*d.ring).s("[apple-agx] compute: ").s(why);
    report(d);
    return ok;
}

bool be_passed(void* ctx, uint64_t seq) {
    AgxDevice& d = dev_of(ctx);
    const bool ok = d.fw.passed(seq);
    report(d);
    return ok;
}

void be_wait(void* ctx, uint64_t seq) {
    AgxDevice& d = dev_of(ctx);
    (void)d.fw.wait(seq);
    report(d);
}

bool be_mem_take(void* ctx, uint64_t bytes, uint64_t& off, uint8_t*& cpu) { return dev_of(ctx).fw.sys_take(bytes, off, cpu); }
void be_mem_give(void* ctx, uint64_t off) { dev_of(ctx).fw.sys_give(off); }
#if defined(__aarch64__)
bool be_stamp_take(void* ctx, uint64_t bytes, uint64_t& va, uint8_t*& cpu) { return dev_of(ctx).fw.stamp_take(bytes, va, cpu); }
void be_stamp_give(void* ctx, uint64_t va, uint64_t bytes) { dev_of(ctx).fw.stamp_give(va, bytes); }
// The generic timer in ns at the rate it reports, as drm/asahi's clock (file.rs:1108-1130). UNVERIFIED: the firmware
// stamps count the same time
uint64_t be_now(void*) {
    uint64_t t, f;
    asm volatile("isb; mrs %0, cntvct_el0" : "=r"(t));
    asm volatile("mrs %0, cntfrq_el0" : "=r"(f));
    if (!f) return 0;
    return t / f * 1000000000ull + t % f * 1000000000ull / f;
}
#endif
// Commands the firmware failed or lost
uint64_t be_losses(void* ctx) {
    const AgxDevice& d = dev_of(ctx);
    return d.fw.stats().failed + (d.fw.lost() ? 1u : 0u);
}

bool sys_take(FbDev*, uint64_t bytes, uint64_t& off, uint8_t*& cpu) { return g_agx->fw.sys_take(bytes, off, cpu); }
void sys_give(FbDev*, uint64_t off) { g_agx->fw.sys_give(off); }
bool sys_map(FbDev*, const uint64_t* bus, uint32_t count, uint32_t page, uint8_t* cpu, uint64_t& off) {
    return g_agx->fw.sys_map(bus, count, page, cpu, off);
}
void sys_unmap(FbDev*, uint64_t off) { g_agx->fw.sys_unmap(off); }
uint8_t* sys_cpu(const FbDev*, uint64_t off, uint64_t) { return g_agx->fw.cpu(off); }

bool attach(AgxDevice& d, const char*& why) {
    FbDev& f = *d.display;
    Backend b;
    b.gpu.ctx = &d, b.gpu.alloc = be_alloc, b.gpu.code_alloc = be_code_alloc, b.gpu.code_free = be_code_free;
    b.gpu.va = be_va, b.gpu.cpu = be_cpu_const, b.gpu.usc_base = uva::kUscBase;
    b.submit = be_submit, b.submit_compute = be_submit_compute, b.passed = be_passed, b.wait = be_wait, b.cpu = be_cpu;
    b.mem_take = be_mem_take, b.mem_give = be_mem_give, b.losses = be_losses;
#if defined(__aarch64__)
    b.stamp_take = be_stamp_take, b.stamp_give = be_stamp_give, b.now = be_now;
#endif
    b.sample_counts = sample_counts(d.chip->gen);
    if (!attach_pipe(f, b)) return why = "pipe hooks", false;
    f.hw_sys_take = sys_take, f.hw_sys_give = sys_give, f.hw_sys_map = sys_map, f.hw_sys_unmap = sys_unmap;
    f.hw_sys_cpu = sys_cpu;
    f.sys_max_addr = uint64_t{1} << d.chip->uat_oas;
    f.sys_reach = uva::kSysTop - uva::kSys;
    f.hw_3d_accel = true;
    return true;
}

// gpu-srv is idle: the firmware's requests (GrowTVB) still get answered while commands run, every kRestMs
bool agx_rest(FbDev* self) {
    bool idle = true;
    if (g_agx && g_agx->fw_on) {
        idle = g_agx->fw.service();
        report(*g_agx);
    }
    const bool prev = !g_agx || !g_agx->prev_rest || g_agx->prev_rest(self);
    return idle && prev;
}

// The mailbox interrupt: firmware events (GrowTVB, faults, completions) are answered at once; draining the mailbox
// lowers the level-triggered line
void agx_irq(FbDev*) {
    if (!g_agx || !g_agx->fw_on) return;
    ++g_agx->irqs;
    (void)g_agx->fw.service();
    report(*g_agx);
}

void agx_status(FbDev* self, gpu::Vec<char>& out) {
    if (g_agx && g_agx->prev_status) g_agx->prev_status(self, out);
    if (!g_agx || !g_agx->chip) return;
    const AgxDevice& d = *g_agx;
    append_str(out, " gpu=apple-agx-");
    append_str(out, d.chip->soc_name);
    append_str(out, " gen=");
    append_str(out, gen_name(d.chip->gen));
    append_str(out, " fw=");
    append_u64(out, d.compat[0]);
    (void)out.push('.');
    append_u64(out, d.compat[1]);
    append_str(out, " clusters=");
    append_u64(out, d.boot.num_clusters);
    append_str(out, " cores=");
    append_u64(out, d.cores);
    append_str(out, " agx=");
    append_str(out, d.state);
    if (d.why) {
        append_str(out, ":");
        append_str(out, d.why);
    }
    if (!d.fw_on) return;
    const FwStats& s = d.fw.stats();
    append_str(out, " submits=");
    append_u64(out, d.fw.last_seq());
    append_str(out, " done=");
    append_u64(out, d.fw.done_seq());
    append_str(out, " faults=");
    append_u64(out, s.faults);
    append_str(out, " timeouts=");
    append_u64(out, s.timeouts);
    append_str(out, " chan_err=");
    append_u64(out, s.channel_errors);
    append_str(out, " tvb_grow=");
    append_u64(out, s.grows);
    append_str(out, " fwlog=");
    append_u64(out, s.fw_log);
    append_str(out, " irq=");
    append_u64(out, d.irq_line);
    append_str(out, " irqs=");
    append_u64(out, d.irqs);
    if (s.last_fault_info) {
        append_str(out, " fault=");
        append_hex(out, s.last_fault_info);
        append_str(out, "@");
        append_hex(out, s.last_fault_addr);
    }
}

} // namespace

// Booted only on request: agx.fw=1 starts the firmware, agx.3d=1 also offers the GPU to gpu-srv
FbDev* probe_apple_agx(abi::IoRing& ring, const abi::PlatformDevInfo& dev, FbDev* display) {
    if (dev.kind != abi::kPlatformAppleAgx) return nullptr;
    const ChipInfo* chip = lookup_chip(dev.compat);
    if (!chip) {
        usr::KlogLine(ring).s("[apple-agx] unsupported: ").s(dev.compat[0] ? dev.compat : "(empty)");
        return nullptr;
    }
    if (!g_agx && !(g_agx = usr::make<AgxDevice>())) return nullptr;
    AgxDevice& d = *g_agx;
    d.ring = &ring, d.chip = chip, d.display = display;
    if (!find_dev_index(d, dev)) return nullptr;
    (void)read_compat(d);
    const bool want_3d = usr::cmdline_has(ring, "agx.3d=1");
    d.cached = usr::cmdline_has(ring, "agx.cached=1");
    if (want_3d || usr::cmdline_has(ring, "agx.fw=1")) {
        const char* why = nullptr;
        d.fw_on = boot_firmware(d, why);
        d.state = d.fw_on ? "ready" : "failed";
        d.why = why;
        if (d.fw_on && want_3d && display) {
            d.pipe_on = attach(d, why);
            d.state = d.pipe_on ? "3d" : "failed";
            d.why = why;
        }
    }
    if (display && display->hw_status != agx_status) {
        d.prev_status = display->hw_status;
        display->hw_status = agx_status;
    }
    if (display && d.fw_on && display->hw_rest != agx_rest) {
        d.prev_rest = display->hw_rest;
        display->hw_rest = agx_rest;
    }
    // The ASC mailbox's "recv-not-empty" line (the HAL gives it to the GPU device); without it the rest poll serves
    if (display && d.fw_on && dev.irq && !display->wake_irq &&
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, dev.irq, 0, 0, 0, 0x4a7)) == 0)
        display->wake_irq = d.irq_line = dev.irq, display->hw_irq = agx_irq;
    usr::KlogLine(ring).s("[apple-agx] ").s(chip->soc_name).s(" gen=").s(gen_name(chip->gen)).s(" fw=").u(d.compat[0])
        .s(".").u(d.compat[1]).s(" clusters=").u(d.boot.num_clusters).s(" state=").s(d.state).s(d.why ? ": " : "")
        .s(d.why ? d.why : "");
    return nullptr; // render only: scanout stays with apple-dcp or the boot framebuffer
}

} // namespace fb
