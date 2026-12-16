// NVIDIA Tesla (NV50 family, G80-GT21x/MCP7x) driver internal device state and subsystem interfaces
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/gpu.h"
#include "drivers/nv-common/disp.h"

namespace fb::nvt {

using nv::kCpuPoolSize;
using nv::kMsec;
using nv::kVmBase;
using nv::Mem;
using nv::Mmio;
using nv::Pramin;

// Per-chipset data, mirroring the subdev selection of nouveau nvkm/engine/device/base.c.
struct Chip {
    uint16_t chipset;
    const char* name;
    const nv::ChipOps* ops;
    const nv::DispClass* disp;
    bool g84_fifo;     // g84_chan RAMFC/engine-context layout (all but G80)
    bool igp;          // MCP7x/MCP89: VRAM is stolen system memory (mcp77_ram)
    uint16_t pd_offset; // page directory offset in an instance block (nv50_mmu 0x1400, g84/mcp77 0x200)
    uint16_t cls_3d;    // 3D class of the GR variant
    uint32_t fb_trap;   // 0x100c90 trap reporting value (nv50_fb_func trap)
};

const Chip* chip_find(uint32_t chipset);

// Channel instance block: nouveau nv50/g84_chan_ramfc_write() sub-allocation order, then our objects.
struct InstLayout {
    uint32_t ramfc, eng, ectx, pgd, cache; // ectx: GR context pointer inside `eng` (nv50 0x00, g84 0x20)
};
inline constexpr InstLayout kInstNv50 = {0x0000, 0x0200, 0x0000, 0x1400, 0};
inline constexpr InstLayout kInstG84 = {0x5400, 0x0000, 0x0020, 0x0200, 0x4400};
inline constexpr uint32_t kInstSize = 0x10000;
inline constexpr uint32_t kRamhtOff = 0x6000, kRamhtSize = 0x1000, kRamhtBits = 9;
inline constexpr uint32_t kObjPush = 0x7000, kObjVm = 0x7020, kObj2d = 0x7040; // 16-byte aligned objects
inline constexpr uint32_t kObjM2mf = 0x7060, kObj3d = 0x7080, kObjNotify = 0x70a0;

// Object handles in the channel RAMHT.
inline constexpr uint32_t kHandleVm = 0xbeef0000; // NV_DMA_IN_MEMORY over the whole channel VM
inline constexpr uint32_t kHandle2d = 0xbeef502d;
inline constexpr uint32_t kHandleM2mf = 0xbeef5039, kHandle3d = 0xbeef5097;
inline constexpr uint32_t kHandleNotify = 0xbeef0301; // NV_DMA_IN_MEMORY over the channel's notifier page

// Further channel VM views of all VRAM with block-linear storage types (g80_vm.xml), not bank swizzled so they
// share VRAM with pitch data (nouveau nv50_mem_new type 1): Z24_S8_MS1 for zeta, BLOCKLINEAR for colour.
inline constexpr uint64_t kVmZetaBase = 0x2000000000ull, kVmColorBase = 0x3000000000ull;
// Channel VM window of system memory pages (snooped), 4 KiB pages
inline constexpr uint64_t kVmSysBase = 0x3800000000ull;
inline constexpr uint32_t kKindZ24S8 = 0x20, kKindBlockLinear = 0x70;

// NV50 PFIFO engine ids for RAMHT contexts (nv04_fifo_runl_ctor): DMA objects 0, PGRAPH 1.
inline constexpr uint32_t kEngnDma = 0, kEngnGr = 1;

struct Chan {
    Mem inst, runlist, push, gpfifo, grctx, notify;
    const InstLayout* lay = nullptr;
    uint32_t id = 1; // nouveau: channel 0 is unusable, 127 means invalid
    uint32_t runl_seg = 0;
    uint32_t gp_put = 0, gp_entries = 0;
    uint32_t push_put = 0, push_words = 0, push_start = 0;
    uint32_t seq = 0, seq_kicked = 0;
    uint32_t seq_done = 0; // last completed sequence read from USERD, refreshed only when it is behind
    bool work = false; // methods or data queued after the last fence
    bool lost = false; // a fence timed out: the channel is not used again
};

struct Gr {
    uint32_t ctx_size = 0; // bytes, from the context program generator
};

// Page tables of the BAR1 VM and the channel VM, one per 512 MiB PDE.
struct Vm {
    gpu::Vec<Mem> bar, gpu;
    Mem sys; // 4 KiB page table of the kVmSysBase window
};

// Cached system memory the GPU reaches through kVmSysBase: readback without uncached BAR reads, and uploads the
// CPU fills with wide stores for M2MF or 2D copies into VRAM (slots, so filling overlaps copying)
// The report page after the data holds the sequence the 3D engine writes once earlier PGRAPH work is done.
struct Staging {
    static constexpr uint32_t kSlots = 4, kReportBytes = 4096;
    volatile uint8_t* cpu = nullptr; // bytes of data, then kReportBytes of report
    uint64_t phys = 0;
    uint32_t bytes = 0;
    bool mapped = false; // in the channel VM
    uint32_t slot_seq[kSlots]{}; // report sequence after the last copy out of each upload slot, 0 = free
    uint32_t next_slot = 0;
    uint32_t report_seq = 0; // last report sequence emitted
    // Per interval of scanout flips: pipe writes, BAR1 stores, staged writes and bytes, slot waits, PGRAPH idle waits
    struct Stats {
        uint32_t flips, writes, bar1, staged, tex, waits, idle_waits;
        uint64_t staged_bytes;
    } stats{};
};

struct Accel;

struct Device : nv::Gpu {
    const Chip* chip = nullptr;
    uint64_t stolen = 0; // IGP: system address of VRAM 0
    uint64_t bar3_size = 0; // PCI BAR3 (NV50 "BAR2") decoded size
    Vm* vm = nullptr;
    Mem bar_mem;          // BAR VM instance block (nv50_bar mem)
    uint64_t vm_end = 0;  // end of the linear GPU mapping of VRAM at kVmBase
    Chan chan;
    Gr gr;
    bool posted_here = false;
    bool gddr5 = false;   // 0x100714 memory type 4 (nv50_ram_ctor), selects a ctxnv50 default
    uint8_t sifc_order = 0; // SIFC bitmap byte order in a data word, measured by accel_init (0: unusable)
    Accel* accel = nullptr; // 3D context (accel3d.cc), nullptr without 3D
    Staging stage;
};

inline Device& dev(FbDev* self) { return static_cast<Device&>(*reinterpret_cast<nv::Gpu*>(self)); }

// vm.cc
bool vm_init(Device& d);
void vm_join(Device& d, uint64_t inst);
void vm_flush(Device& d, uint32_t engine);
// Maps the physically contiguous system memory [phys, phys + bytes) at kVmSysBase in the channel VM
bool vm_map_sys(Device& d, uint64_t phys, uint64_t bytes);
// True when a PRAMIN write to VRAM `vram` reads back at the CPU address `cpu`.
bool cpu_shows_vram(Device& d, volatile uint8_t* cpu, uint64_t vram);
bool bar1_linear(Device& d, uint64_t at);
// VRAM behind a firmware framebuffer in a pre-VM BAR window: `vram` (the BAR offset) first, then each MiB.
// The G86 VESA BIOS places its framebuffer in BAR3, whose legacy window shows VRAM 0 at offset 16 MiB.
bool fb_vram_find(Device& d, volatile uint8_t* cpu, uint64_t bytes, uint64_t& vram);

// fifo.cc
bool fifo_init(Device& d);
bool chan_init(Device& d);
bool chan_start(Device& d);
void fifo_poll_errors(Device& d);
uint32_t ramht_hash(uint32_t handle, uint32_t chid);
volatile uint32_t* push_reserve(Device& d, uint32_t words);
void push_commit(Device& d, volatile uint32_t* end);
void push_kick(Device& d);
// Method data read from memory at `va` (nouveau_pushbuf_data): kicks the push buffer, whose last header expects
// the words, then adds an IB entry for them. The data must be final: wait for its writers first.
inline constexpr uint32_t kIbMaxWords = 1u << 21;
bool push_data(Device& d, uint64_t va, uint32_t words);
uint32_t fence_emit(Device& d);
bool fence_wait(Device& d, uint32_t seq, uint64_t timeout_ns = 2000 * kMsec);
[[nodiscard]] bool fence_done(Device& d, uint32_t seq);
[[nodiscard]] bool fence_poll(Device& d, uint32_t seq, uint64_t timeout_ns);

// gr.cc / grctx.cc
bool gr_init(Device& d);
void gr_tlb_flush(Device& d);
void gr_poll_errors(Device& d);
[[nodiscard]] bool gr_idle(Device& d);
// nv50_grctx_init/fill (grctx.cc, port of nouveau ctxnv50.c): context program and default context values.
bool grctx_generate(Device& d, uint32_t* prog, uint32_t prog_max, uint32_t& prog_len, uint32_t& ctx_bytes);
void grctx_fill(Device& d, uint64_t ctx_vram);

// accel.cc
bool accel_init(Device& d);
void accel_hook(Device& d);
void accel_lost(Device& d);

// accel3d.cc: 3D (class cls_3d) and M2MF (0x5039); false leaves the device 2D only.
bool accel3d_init(Device& d);
void accel3d_hook(Device& d);
void accel3d_lost(Device& d);
void accel3d_hook_scanout(Device& d); // after nv::disp_hook: flips wait for resolved, finished rendering

// Push buffer writer: NV50 method headers (subchannel 13:15, method 2:12, count 18:28; 0x40000000 non-incr).
class Pb {
public:
    Pb(Device& d, uint32_t words) : d_(d), p_(push_reserve(d, words)), end_(p_ ? p_ + words : nullptr) {}
    ~Pb() {
        if (p_ && !over_) push_commit(d_, p_);
    }
    Pb(const Pb&) = delete;
    Pb& operator=(const Pb&) = delete;

    [[nodiscard]] bool ok() const { return p_ != nullptr; }
    void word(uint32_t v) {
        if (p_ && p_ < end_) *p_++ = abi::cpu_to_le32(v);
        else if (p_) over_ = true, d_.fail("push: reservation overflow"); // submission is dropped
    }
    void hdr(uint32_t subc, uint32_t mthd, uint32_t n, bool ni = false) {
        word((ni ? 0x40000000u : 0u) | n << 18 | subc << 13 | (mthd & 0x1ffc));
    }
    template <class... V> void mthd(uint32_t subc, uint32_t m, V... v) {
        hdr(subc, m, sizeof...(v));
        (word(static_cast<uint32_t>(v)), ...);
    }

private:
    Device& d_;
    volatile uint32_t* p_;
    volatile uint32_t* end_;
    bool over_ = false;
};

} // namespace fb::nvt
