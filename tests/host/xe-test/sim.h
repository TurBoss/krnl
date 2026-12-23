// DG1 MMIO simulator for the intel-xe host test: uncore, pcode, GGTT, display sinks and the BCS0 execlists engine;
// with mtl set a Meteor Lake GT (12.70, media GT, stolen memory behind LMEMBAR, Xe-HP execlists, Gfx12.5 blitter)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace sim {

struct Sink {
    enum Kind { kNone, kTmds, kDp } kind = kNone;
    std::vector<uint8_t> edid;
    // DP receiver
    uint8_t max_rate_code = 0x14, max_lanes = 4;
    // display 14 Type-C ports: how the sink is attached, and the DP-alt pin assignment (3 C, 4 D, 5 E)
    enum Tc { kTcNative, kTcLegacy, kTcDpAlt, kTcTbt } tc = kTcNative;
    uint8_t pin = 3;
    bool tps3 = true;
    uint8_t want_vs = 1;          // clock recovery needs this voltage swing on every lane
    uint32_t fail_eq_rate = 0;    // channel equalization never completes at this link rate
    std::map<uint32_t, uint8_t> dpcd;
    uint8_t i2c_off = 0, i2c_seg = 0;
    bool trained = false;
    uint32_t trained_rate = 0, trained_lanes = 0, cr_attempts = 0;
    std::vector<uint8_t> patterns; // TRAINING_PATTERN_SET history
};

struct Cmd {
    std::vector<uint32_t> dw;
};

struct Engine {
    const char* name = "";
    uint32_t base = 0, cls = 0;   // MMIO base, engine class expected in the descriptor
    bool pending = false, active = false;
    bool hung = false; // a request never ends, until the engine is reset
    uint32_t resets = 0;
    uint64_t desc = 0, port1 = 0;
    uint32_t lrca = 0, ctx_id = 0;
    uint32_t head = 0, tail = 0, ring_start = 0, ring_size = 0;
    uint64_t pml4 = 0;
    uint32_t context_control = 0, mi_mode_ctx = 0;
    uint32_t csb_wp = 11;
    uint64_t csb_mmio[12]{};
    std::map<uint32_t, uint32_t> lri; // registers loaded by MI_LOAD_REGISTER_IMM in the ring
    uint32_t loads = 0, force_restores = 0, lite_restores = 0, restores = 0;
    uint32_t color_blts = 0, block_copies = 0, fast_colors = 0, fast_copies = 0, flushes = 0, tlb_inval_cmds = 0, seqno_writes = 0, mmio_csb_reads = 0;
    uint32_t pipe_controls = 0, post_sync_writes = 0, pipeline_selects = 0, pipeline = ~0u, mesh_controls = 0;
    std::vector<Cmd> history; // last executed commands
    std::vector<uint64_t> batches; // MI_BATCH_BUFFER_START addresses (render engine, not executed)
    std::vector<std::string> errors;
    std::map<uint32_t, uint32_t> ctx_regs; // registers restored from the context image
};

struct Sim {
    std::map<uint32_t, uint32_t> regs;
    std::vector<uint64_t> gtt;
    static constexpr uint64_t kLmem = 4ull << 30;
    uint8_t* lmem = nullptr; // all of LMEM, backed on first use; the CPU reaches the first lmem_bar bytes (BAR2)
    uint64_t lmem_bar = 0;
    uint64_t gsm_base = 0xff800000ull, dsm_reg = 0xfb800001ull;
    uint64_t now_ms = 0;
    std::vector<std::pair<uint32_t, uint32_t>> trace; // register writes in order (no GSM)
    std::string log;
    bool echo = false;

    // knobs
    bool lmem_init = true, de_present = true;
    uint32_t pcode_init_polls = 3, pcode_polls = 0;
    bool pcode_never = false;
    bool fw_needs_fallback = false;
    bool fw_kicked[6]{};
    // Meteor Lake: GMD_IDs, GGC, STOLEN_RESERVED size code (bits 8:7), media fuses
    bool mtl = false;
    uint32_t gmd_gfx = 12u << 22 | 70u << 14, gmd_media = 13u << 22, gmd_disp = 14u << 22;
    uint32_t ggc = 3u << 6 | 2u << 8; // GGMS 8 MiB, GMS 64 MiB
    uint32_t stolen_rsv = 2u << 7;   // 4 MiB
    uint32_t media_fuse = 0xfau | 0xeu << 16; // VCS0, VCS2, VECS0
    uint32_t mcr_locks = 0, mcr_unlocked_writes = 0;
    bool mcr_held = false;
    bool engine_hang = false, csb_stale = false, drop_post_sync = false; // drop: PIPE_CONTROL writes outside HWS
    uint32_t exec_budget = 2048;
    uint32_t mem_latency[2] = {0x0b080302, 0x1c18140f}; // L0..L3, L4..L7 in us
    uint32_t sagv_block_us = 10;
    std::vector<uint32_t> pcode_cmds;
    std::vector<uint32_t> pcode_voltage;

    Sink sinks[7]; // indexed by DDI port (A=0, B=1, D=3, E=4; Meteor Lake TC1..TC4 = 3..6)

    // Meteor Lake display 14: PM demand requests, memory subsystem info, latencies, CDCLK PLL history
    struct Disp14 {
        std::vector<std::pair<uint32_t, uint32_t>> pmd_reqs; // XELPDP_INITIATE_PMDEMAND_REQUEST 0/1 per request
        uint32_t mem_ss_info = 0x342;                        // LPDDR5, 4 channels, 3 QGV points
        uint32_t latency[4] = {0x00040002, 0x000c0008, 0x00140010, 0x0000000a}; // LP0/1, LP2/3, LP4/5, SAGV
        uint32_t crawls = 0, relocks = 0;
        // CX0 PHY per port: message bus register space per lane, C20 SRAM, power states
        struct Lane {
            std::vector<uint8_t> reg = std::vector<uint8_t>(4096);
            uint32_t status = 0; // P2M_MSGBUS_STATUS
            uint32_t pd = 0;     // powerdown state
        };
        struct Phy {
            Lane lane[2];
            std::vector<uint16_t> sram = std::vector<uint16_t>(65536);
            bool programmed = false; // C10 config committed on the master lane or C20 context toggled
            uint32_t c10_commits = 0, c20_toggles = 0, transactions = 0;
            std::vector<uint32_t> pd_log; // lane 0 state after each powerdown update
        };
        std::map<uint32_t, Phy> phy; // by port
        bool soc_phy_ready = true;
    } d14;

    // GMBUS
    uint32_t gm_pin = 0, gm_status = 0, gm_remaining = 0, gm_ptr = 0, gm_seg = 0;
    bool gm_active = false;

    Engine eng;               // BCS0
    Engine rcs;               // RCS0
    std::vector<uint8_t*> dma_objs; // by handle - 1
    uint64_t dma_next = 0;
    std::map<uint64_t, uint8_t*> dma; // system memory pages the driver allocated, by page frame
    std::function<void(uint64_t)> on_batch; // runs the draws of a render batch
    uint32_t stores = 0;      // MI_STORE_DATA_IMM executed in batches
    Engine* cur = &eng;       // engine the current command/error belongs to
    uint32_t tlb_inval_writes = 0, gfx_tlb_inval_writes = 0;
    uint32_t dss_enable = 0x3f, eu_disable = 0; // fuses: 6 DSS, all EU pairs

    // Integrated parts: lmem is physical memory (a memfd), GGTT entries map aperture pages onto it, PTEs carry no LM
    bool igpu = false;
    int memfd = -1;
    uint8_t* aperture = nullptr;
    uint64_t aperture_bytes = 0, phys_pages = 0;
    std::map<uint32_t, std::pair<uint8_t*, uint32_t>> igpu_dma; // by handle: CPU mapping and pages
    uint32_t vebox_vdbox_disable = 0;

    explicit Sim(uint64_t bar_bytes, bool integrated = false);
    void gtt_update(uint64_t idx); // integrated: the aperture page follows its GGTT entry
    ~Sim();
    uint32_t rd(uint32_t reg);
    void wr(uint32_t reg, uint32_t v);
    void wr64(uint32_t off, uint64_t v);
    void sleep(uint32_t ms);

    // address translation for the checks
    bool ggtt_xlate(uint64_t gtt_addr, uint64_t& lmem_off) const;
    bool ppgtt_xlate(uint64_t va, uint64_t& lmem_off, uint64_t* pte_out = nullptr) const;
    uint32_t lm32(uint64_t off) const;
    void lm32w(uint64_t off, uint32_t v);
    uint64_t lm64(uint64_t off) const { return lm32(off) | static_cast<uint64_t>(lm32(off + 4)) << 32; }

    // trace helpers: index of the first write matching, or -1
    long first_write(uint32_t reg, uint32_t mask, uint32_t val, size_t from = 0) const;
    long first_write_any(uint32_t reg, size_t from = 0) const;
    uint32_t last_write(uint32_t reg) const;

private:
    bool disp14_rd(uint32_t reg, uint32_t& v);
    bool disp14_wr(uint32_t reg, uint32_t v);
    bool cx0_rd(uint32_t reg, uint32_t& v);
    bool cx0_wr(uint32_t reg, uint32_t v);
    void cx0_msgbus(uint32_t port, uint32_t lane, uint32_t v);
    uint32_t stored(uint32_t reg) const;
    uint32_t aux_ctl_of(uint32_t ch) const { return mtl && ch >= 3 ? 0x16f210 + (ch - 3) * 0x200 : 0x64010 + ch * 0x100; }
    void aux_xfer(uint32_t ch, uint32_t ctl);
    void gmbus1(uint32_t v);
    uint8_t dp_lane_status(Sink& s, uint32_t addr);
    bool dp_source_ok(uint32_t port, uint32_t lanes, uint32_t rate, uint32_t pattern, std::string& why);
    bool dp_source_ok_14(uint32_t port, uint32_t lanes, uint32_t rate, uint32_t pattern, std::string& why);
    bool cx0_pll_acked(uint32_t port);
    bool tc_owned(uint32_t port);
    uint32_t gm_pin_of(uint32_t port) const;
    Sink* gm_sink();
    void pipe14_enable_check();
    Engine* engine_of(uint32_t reg);
    void engine_load(Engine& e);
    void engine_tick(Engine& e);
    void engine_restore(Engine& e, bool full);
    void engine_exec(Engine& e);
    void csb_write(Engine& e, uint32_t lo, uint32_t hi);
    bool exec_cmd(Engine& e, uint32_t& pos, uint32_t avail);
    bool exec_render(Engine& e, const std::vector<uint32_t>& d);
    uint8_t* gpu_span(uint64_t va, uint64_t bytes);
    void exec_stores(uint64_t va);
    bool gpu_rw32(uint64_t va, uint32_t* rd_val, const uint32_t* wr_val);
    void err(const std::string& e);
};

extern Sim* g;

} // namespace sim
