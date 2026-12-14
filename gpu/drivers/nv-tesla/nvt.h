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

// Channel instance block layout (our allocation, offsets per nouveau nv50/g84 ramfc_write).
inline constexpr uint32_t kInstSize = 0x10000;
inline constexpr uint32_t kRamhtOff = 0x6000, kRamhtSize = 0x1000, kRamhtBits = 9;
inline constexpr uint32_t kObjOff = 0x7000; // context DMAs and graphics objects

// Object handles in the channel RAMHT.
inline constexpr uint32_t kHandleVm = 0xbeef0000;   // push buffer / notifier context DMA over the VM
inline constexpr uint32_t kHandle2d = 0xbeef502d;
inline constexpr uint32_t kHandleM2mf = 0xbeef5039;

struct Chan {
    Mem inst, push, gpfifo, fence, grctx;
    uint32_t id = 1; // nouveau: channel 0 is unusable on NV50 PFIFO
    uint32_t ramfc = 0, eng = 0, cache = 0;
    uint32_t gp_put = 0, gp_entries = 0;
    uint32_t push_put = 0, push_words = 0, push_start = 0;
    uint32_t seq = 0, seq_kicked = 0;
};

struct Gr {
    uint32_t ctx_size = 0; // bytes, from the context program generator
    uint32_t units = 0;    // 0x001540
};

struct Accel;

// Page tables of the BAR1 VM and the channel VM, one per 512 MiB PDE.
struct Vm {
    gpu::Vec<Mem> bar, gpu;
};

struct Device : nv::Gpu {
    const Chip* chip = nullptr;
    uint64_t stolen = 0; // IGP: system address of VRAM 0
    uint64_t bar3_size = 0; // PCI BAR3 (NV50 "BAR2") decoded size
    Vm* vm = nullptr;
    Mem bar_mem;          // BAR VM instance block (nv50_bar mem)
    uint64_t vm_end = 0;  // end of the linear GPU mapping of VRAM at kVmBase
    Chan chan;
    Gr gr;
    Accel* accel = nullptr;
    bool posted_here = false;
};

inline Device& dev(FbDev* self) { return static_cast<Device&>(*reinterpret_cast<nv::Gpu*>(self)); }

// vm.cc
bool vm_init(Device& d);
void vm_join(Device& d, uint64_t inst);
void vm_flush(Device& d, uint32_t engine);
bool bar1_linear(Device& d, uint64_t at);

// fifo.cc
bool fifo_init(Device& d);
bool chan_init(Device& d);
volatile uint32_t* push_reserve(Device& d, uint32_t words);
void push_commit(Device& d, volatile uint32_t* end);
void push_kick(Device& d);
uint32_t fence_emit(Device& d);
bool fence_wait(Device& d, uint32_t seq, uint64_t timeout_ns = 2000 * kMsec);
[[nodiscard]] bool fence_done(Device& d, uint32_t seq);

// gr.cc / grctx.cc
bool gr_init(Device& d);
bool gr_chan_init(Device& d);
// nv50_grctx_init/fill: the context program (`prog`, may be null to size it) and default context values.
bool grctx_generate(Device& d, uint32_t* prog, uint32_t prog_max, uint32_t& prog_len, uint32_t& ctx_words);
bool grctx_fill(Device& d, uint64_t ctx_vram);

// accel.cc
bool accel_init(Device& d);
void accel_hook(Device& d);

// Push buffer writer: NV50 method headers (subchannel 13:15, method 2:12, count 18:28; 0x40000000 non-incr).
class Pb {
public:
    Pb(Device& d, uint32_t words) : d_(d), p_(push_reserve(d, words)), end_(p_ ? p_ + words : nullptr) {}
    ~Pb() {
        if (p_) push_commit(d_, p_);
    }
    Pb(const Pb&) = delete;
    Pb& operator=(const Pb&) = delete;

    [[nodiscard]] bool ok() const { return p_ != nullptr; }
    void word(uint32_t v) {
        if (p_ && p_ < end_) *p_++ = abi::cpu_to_le32(v);
        else if (p_) d_.fail("push: reservation overflow");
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
};

} // namespace fb::nvt
