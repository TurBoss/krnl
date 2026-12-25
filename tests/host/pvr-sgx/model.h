// Register model of a PowerVR SGX535 / SGX540 for host tests: every MMIO access of the driver traps into it, DMA memory
// has a CPU and a device view that only cache maintenance brings together, and kicks walk the command memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace model {

struct Vertex { float x, y, z, w, r, g, b, a; };

struct DrawInfo {
    std::vector<uint32_t> state; // MTE state block
    uint32_t isp_a = 0, isp_b = 0, mte = 0;
    uint32_t sec = 0, dms = 0, pri = 0; // PDS binding
    bool pretransformed = false;
    std::vector<Vertex> tris;
};

struct Tex { uint32_t ctl, fmt, addr; };

// What a primary or secondary PDS program issues
struct PdsOut {
    uint32_t doutu[3] = {};
    bool kicked = false, halted = false;
    std::vector<uint32_t> douti;
    std::vector<Tex> doutt;
    std::vector<std::pair<uint32_t, uint32_t>> doutd; // address, control
};

class Sgx {
public:
    Sgx(uint32_t gen, uint32_t revision);
    ~Sgx();
    Sgx(const Sgx&) = delete;

    uint32_t gen() const { return gen_; }
    uintptr_t mmio() const { return reinterpret_cast<uintptr_t>(view_); }
    size_t mmio_size() const { return gen_ == 540 ? 0x4000 : 0x10000; }

    // Host services, as the driver's PlatformOps want them
    uint64_t now_us() { return clock_ += 1; }
    void delay_us(uint32_t us) { clock_ += us; }
    bool alloc_page(uint32_t& pa, uintptr_t& va);
    void free_page(uintptr_t va);
    bool alloc_buf(uint32_t pages, uint32_t* pas, uintptr_t& va, uint32_t& handle, bool wc);
    void free_buf(uint32_t handle);
    void cache_sync(const void* addr, size_t bytes); // write back and invalidate, by 32-byte lines

    void drain() { write_through(false); } // the CPU's write buffers

    // Memory that is not the driver's own, as the scanout: contiguous, both views the same
    uint32_t add_contiguous(uint32_t pages, uintptr_t& va);

    uint32_t reg(uint32_t off) const { return regs_[off / 4]; }
    uint32_t frames() const { return frames_; }
    uint32_t live_allocs() const { return static_cast<uint32_t>(allocs_.size()); }
    bool gpu_read(uint32_t va, void* out, uint32_t bytes);
    bool gpu_write(uint32_t va, const void* in, uint32_t bytes);
    uint32_t gpu_read32(uint32_t va) { uint32_t v = 0; gpu_read(va, &v, 4); return v; }

    // Script: the next n tiler runs report exhausted parameter memory first; the next render never ends
    uint32_t oom_next = 0;
    bool hang_render = false;

    std::vector<std::string> trace; // register writes, cache maintenance and the memory at every kick
    std::vector<std::string> errors;
    std::vector<DrawInfo> draws;    // of the last tiler run
    uint32_t last_clear = 0;
    uint32_t region_checks = 0;      // region tables of a recovery that the host merged
    std::vector<uint32_t> dpm_loads; // pages of every free list the tiler side loaded

    // Called by the signal handlers
    uint32_t peek(uint32_t off) const;
    uint32_t load(uint32_t off);
    void store(uint32_t off, uint32_t val);
    uint8_t* view_ = nullptr;  // the driver's, inaccessible
    uint8_t* alias_ = nullptr; // the same pages, always writable
    static constexpr size_t kMap = 0x10000;

private:
    struct Alloc { uint8_t* cpu; uint8_t* ram; uint8_t* snap; uint32_t pages; uint32_t handle; bool wc; bool page; };
    struct Page { uint8_t* ram; };

    void error(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    void event(uint32_t bits) { regs_[0x12c / 4] |= bits; }
    Alloc& make(uint32_t pages, bool wc, uint32_t* pas);
    void write_through(bool pages_only);
    void dpm_regions(uint32_t request);
    void drop(std::map<uintptr_t, Alloc>::iterator it);
    uint8_t* translate(uint32_t va, bool probe = false);
    uint8_t* phys(uint32_t pa) const;
    void snapshot(const char* what);
    bool run_pds(uint32_t desc_va, uint32_t data_dwords, uint32_t index, PdsOut& out);
    std::vector<uint32_t> fetch_dma(uint32_t addr, uint32_t ctl);
    uint32_t use_address(uint32_t doutu, uint32_t dm);
    void check_kick(const char* what);
    void tile();
    void render();
    void check_dpm_list(uint32_t base, uint32_t span, uint32_t prev, const char* side);
    void twod(uint32_t word);
    uint32_t interleave(uint32_t bank, uint32_t idx) const { const uint32_t r = gen_ == 540 ? 2 : 8; return (2 * (idx / r) + bank) * r + idx % r; }

    uint32_t gen_, revision_;
    std::vector<uint32_t> regs_;
    uint64_t clock_ = 1000;
    uint32_t next_pa_, next_handle_ = 1;
    std::map<uintptr_t, Alloc> allocs_;
    std::map<uint32_t, uintptr_t> handles_;
    std::unordered_map<uint32_t, uint8_t*> pages_; // physical page number to device view
    std::unordered_map<uint32_t, uint8_t*> tlb_;
    std::vector<uint32_t> twod_;
    uint32_t frames_ = 0;
    bool tiled_ = false, isp_unclean_ = false, held_free_ = false, slc_clean_ = false, resume_ = false;
    uint32_t bif_pulse_ = 0, region_request_ = 0;
    bool dpm_ta_ = false, dpm_3d_ = false;
};

} // namespace model
