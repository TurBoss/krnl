// SGI IMPACT (MGRAS: SI, SSI, MXI) driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/sgi-impact/mmio.h"
#include "drivers/sgi-impact/regs.h"

namespace fb::impact {

namespace pipe = gpu::pipe;
using abi::PipeFmt;
struct Ge;
struct GeHost;

// Register offsets of one board generation
struct Chip {
    const char* name;
    uint8_t hq;
    uint32_t status, fifostatus, giostatus, dmabusy, flags, flags_clr;
    uint32_t cfifo, cfifop, cfifo_vendor;
    uint32_t fifo_reg[6], fifo_val[6];
    uint32_t cnt_mask, cfifo_max;
    uint32_t xmap, vc3, rss, dac_index, dac_data, dispen, monitor_id;
    uint32_t hq_cfg0, hq_cfg1;
    uint8_t pools;
    uint32_t tbl_end;   // GIO table end word, 0: none
    bool kp_484;        // kernel port 484A/484B words
    bool xio;           // XIO widget (Octane): HEART flow control
    bool dcb_halved;    // DCB credit ((v & 0x1f) + 1) >> 1 < N, else v & 0x1f < N - 2
    uint32_t pp1_upload; // PP1 fill mode of the PROM form host->RSS upload
    bool alpha_preload;  // 33 ALPHA writes before a host->RSS transfer
    bool ddc;
    uint32_t pcd, clockcfg, clk_pll, clk_run, gamma_addr, gamma_data;
    uint32_t cmap_addr, cmap_data, cmap_status, ddc_s0, ddc_s1;
    uint32_t hq_ucode, ge_ucode_data, ge_ucode_addr, ge_readback, ctxsw_port;
    bool ge_rb_wait;
    uint32_t cfifo_tok;
    uint32_t intr_status, intr_ack, intr_mask, intr_disable;
};
extern const Chip kHq4, kHq3;

// Memory the board reaches by DMA: contiguous, at most abi::kDmaAllocMaxPages
struct DmaBuf {
    uint8_t* va = nullptr;
    uint64_t pa = 0;
    uint32_t bytes = 0;
};

// One DMA translation table (selector): 32-bit page numbers of 4 KiB pages
struct Table {
    DmaBuf mem;
    uint32_t capacity = 0, entries = 0; // entries allocated (power of two), valid on the board
    uint64_t owner = 0;
    bool board_writes = false;
    uint32_t pool8 = 0; // the third teardown word, 1 and 5 in turn under the IRIX microcode
};
constexpr uint32_t kSelPool = 0;  // kernel staging pool, format conversions
constexpr uint64_t kOwnerPool = 1, kOwnerSys = 16; // of a table: the pool, kOwnerSys + n: system pages SysMem n
constexpr uint64_t kSysMaxAddr = uint64_t{1} << 44; // table entries: 32-bit numbers of 4 KiB pages (IP30: bus = phys)

// System pages of hw_sys_take and hw_sys_map at offsets past FbDev::pixels, the CPU's view contiguous, the board's
// through a table of their bus addresses ImpactDev::sys_bus[first, first + pages)
struct SysMem {
    uint64_t off = 0, bytes = 0, owner = 0;
    uint8_t* cpu = nullptr;
    uint32_t first = 0, pages = 0, page = 0, handle = 0; // handle: of hw_sys_take's pages, 0: the caller's
};

// Pixels of a rectangle in host memory, as the transfers take them
struct HostRect {
    uint64_t off = 0;  // byte offset of the first pixel in the selector's space
    uint32_t pitch = 0, x = 0, y = 0, w = 0, h = 0;
};

// The screen-sized colour buffers of the frame buffer (DB32: two) cache surfaces in host memory. Tiles of the slot are
// valid (the board has the host's pixels) and dirty (the board's are newer). Linear surfaces belong to the CPU after
// every wait for the board; colour buffers in the driver's layout (tiled) only between color_cpu_begin and end.
constexpr uint32_t kTileW = 64, kTileH = 16;
constexpr uint8_t kTileValid = 1, kTileDirty = 2;
struct Slot {
    bool used = false, tiled = false;
    uint64_t off = 0; // the surface in host memory
    uint32_t pitch = 0, w = 0, h = 0, tx = 0, ty = 0;
    PipeFmt fmt = PipeFmt::kNone;
    gpu::Vec<uint8_t> tile; // kTile* of tx * ty tiles
    uint64_t used_at = 0;
};
constexpr uint32_t kSlots = 2;

// Output of the video format generator (impact_vfc.cc): VC3 tables, PLL, DIB and RDRAM layout of a mode
struct VfcMode {
    uint32_t pixclk; // Hz
    uint32_t hactive, hfp, hsync, hbp, vactive, vfp, vsync, vbp;
    uint32_t rss;
    bool db32, zbuf, hsync_pos, vsync_pos;
};
struct VfcOut {
    uint32_t htotal = 0, vtotal = 0, achieved_hz = 0;
    uint8_t pll[3] = {}; // DAC 0x0c r, 0x0f v, 0x09 cntl
    uint32_t flag = 0;   // bit 17 DB32, bit 16 Z
    uint32_t dib_pointer = 0, dib_skip = 0, dib_topscan = 0, dib_ctl[4] = {}, ref_ctl = 0;
    uint32_t drb_size = 0, drb_main = 0, drb_overlay = 0, banks[6] = {}, total_banks = 0, visible_banks = 0;
    uint32_t ntrq = 0, trq[14] = {};
    gpu::Vec<uint16_t> lineseq, frametab;
};

struct ImpactDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    const Chip* chip = nullptr;
    uintptr_t mmio = 0;
    uint32_t cfifo = 0, cfifo_hw = 0;
    // Board
    uint32_t num_ge = 0, num_rss = 1, tram_mb = 0, board_class = 0, monitor_id = 0, ge_rev = 0;
    const char* board_name = "IMPACT";
    bool hung = false, was_reset = false, flow_active = false, alpha_primed = false, dma_flag_ok = true;
    DmaBuf pool;
    gpu::Vec<SysMem> sys; // by offset
    gpu::Vec<uint64_t> sys_bus;
    uint64_t sys_serial = 0;
    uint32_t sys_page = 0; // bytes of the system's pages, 0: not asked yet
    Table tbl[kPools];
    // Display
    uint32_t width = 1280, height = 1024; // of the current timing
    uint32_t drb_draw = 0xc8240, dib_topscan = 0x3ff, did0_mode = 0, did_frame[2] = {0x500, 0x93e};
    uint32_t vc3_ctl = kVc3DctlNormal, cursor_ctl = 1;
    bool blanked = true, mode_set = false, edid_dpms = false;
    VfcOut timing; // of the mode set last (mode_set)
    uint32_t visible_banks = 2, total_banks = 4;
    bool db32 = true, zbuf = true;
    gpu::Vec<uint8_t> edid;
    // Cursor: VC3 32x32, two planes
    int32_t cur_hot_x = 0, cur_hot_y = 0;
    bool cur_on = false;
    // Frame buffer slots and the one shown
    Slot slot[kSlots];
    uint32_t shown = 0;
    uint64_t clock = 0; // LRU of the slots
    // Counters
    uint64_t fills = 0, monos = 0, copies = 0, uploads = 0, readbacks = 0, up_bytes = 0, rb_bytes = 0, triangles = 0;
    uint64_t tex_direct = 0, tex_staged = 0; // texture levels loaded from their system pages, through the pool
    // Geometry engine (impact_ge.h): the platform's services for its bring-up, nullptr: none; its state when up
    const GeHost* ge_host = nullptr;
    Ge* ge = nullptr;
};

extern ImpactDev g_impact;
inline ImpactDev* dev_of(FbDev* self) { return reinterpret_cast<ImpactDev*>(self); }

// Board time (driver.cc), through the ring
uint64_t now_us(ImpactDev* d);
void sleep_ms(ImpactDev* d, uint32_t ms);
bool dma_alloc(ImpactDev* d, uint32_t bytes, DmaBuf& out);
// Zeroed system pages below kSysMaxAddr for at least bytes, the bus address of each in bus; sys_free gives them back
uint8_t* sys_pages(ImpactDev* d, uint64_t bytes, gpu::Vec<uint64_t>& bus, uint32_t& page, uint32_t& handle);
void sys_free(ImpactDev* d, uint32_t handle);
void fault(ImpactDev* d, const char* what);
bool board_start(ImpactDev* d); // impact_board.cc

// Registers and the command FIFO (impact_fifo.cc)
inline uint32_t rd(const ImpactDev* d, uint32_t off) { return r32(d->mmio, off); }
inline void wr(ImpactDev* d, uint32_t off, uint32_t v) { w32(d->mmio, off, v); }
bool poll(ImpactDev* d, uint32_t off, uint32_t mask, uint32_t want, uint32_t us, const char* what);
bool wait_fifo(ImpactDev* d, uint32_t slots);
bool wait_fifo_empty(ImpactDev* d);
bool wait_dma_done(ImpactDev* d);
bool wait_dma_ready(ImpactDev* d);
bool wait_read_done(ImpactDev* d);
bool wait_idle(ImpactDev* d);
bool is_idle(ImpactDev* d);
bool dcb_wait(ImpactDev* d, uint32_t limit);
void fifo_w32(ImpactDev* d, uint32_t lo, uint32_t v);
void fifo_pair(ImpactDev* d, uint64_t w);
void kport_cmd(ImpactDev* d, uint64_t w);
void kport_w32(ImpactDev* d, uint32_t lo, uint32_t v);
bool fifo_write(ImpactDev* d, const uint64_t* w, uint32_t n);
// A run of commands with flow control, built on the stack
struct Cmds {
    ImpactDev* d;
    uint64_t w[48];
    uint32_t n = 0;
    explicit Cmds(ImpactDev* dev) : d(dev) {}
    Cmds& rss(uint32_t reg, uint32_t v) { return add(wr_rss(reg, v)); }
    Cmds& exec(uint32_t reg, uint32_t v) { return add(ex_rss(reg, v)); }
    Cmds& hq(uint32_t hdr, uint32_t v) { return add(cmd(hdr, v)); }
    Cmds& add(uint64_t v) {
        if (n == sizeof(w) / sizeof(w[0])) flush();
        w[n++] = v;
        return *this;
    }
    bool flush() {
        const bool ok = fifo_write(d, w, n);
        n = 0;
        return ok;
    }
};
void hw_wait_idle_hook(FbDev* self);
void hw_flush_hook(FbDev* self);
uint64_t hw_fence_hook(FbDev* self);
bool hw_fence_passed_hook(FbDev* self, uint64_t token);

// DMA tables and transfers (impact_dma.cc)
bool dma_reset(ImpactDev* d);
bool table_install(ImpactDev* d, uint32_t sel, const uint64_t* bus, uint32_t pages, uint32_t page_bytes, uint64_t owner, bool board_writes);
void table_teardown(ImpactDev* d, uint32_t sel);
bool pool_table(ImpactDev* d, bool board_writes);
// Board <-> host transfers of 32-bit board words (0x00BBGGRR), rows of the screen buffer `bank`
bool upload(ImpactDev* d, uint32_t sel, const HostRect& r, uint32_t bank);
bool readback(ImpactDev* d, uint32_t sel, const HostRect& r, uint32_t bank);
bool dma_to_ge(ImpactDev* d, uint32_t sel); // DMACTRL and start of a host->GE transfer, then its done flag
// Pixels of a surface format to board words and back, through the staging pool
bool put_rect(ImpactDev* d, const uint8_t* src, uint32_t pitch, PipeFmt fmt, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t bank);
// keep_x: the board has no fourth byte, the one in host memory stays (X8 of linear 2D surfaces); else 0xff
bool get_rect(ImpactDev* d, uint8_t* dst, uint32_t pitch, PipeFmt fmt, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t bank, bool keep_x = false);
uint32_t to_board(PipeFmt fmt, const uint8_t* px);
void from_board(PipeFmt fmt, uint32_t word, uint8_t* px, bool keep_x = false);
uint32_t bank_drb(const ImpactDev* d, uint32_t bank);
// PP1 buffer field of TrueColor 24: the first buffer 0x4000, the second 0x4000 << 2
inline uint32_t buf_field(uint32_t bank) { return kPp1BufFirst << (bank ? 2 : 0); }

// Display (impact_display.cc): DCB devices, colour maps, cursor, blanking, scanout buffer
void vc3_write(ImpactDev* d, uint8_t reg, uint16_t data);
void vc3_load(ImpactDev* d, uint16_t addr, const uint16_t* w, uint32_t n);
uint32_t vc3_verify(ImpactDev* d, uint16_t addr, const uint16_t* w, uint32_t n);
void xmap_write(ImpactDev* d, uint8_t idx, uint32_t reg, uint32_t v);
void xmap_dib(ImpactDev* d, uint8_t idx, uint32_t v);
void dac_write(ImpactDev* d, uint8_t idx, uint8_t v);
void set_blank(ImpactDev* d, bool blank);
void cmap_init(ImpactDev* d);
void cursor_reset(ImpactDev* d);
void show_bank(ImpactDev* d, uint32_t bank);
void did_layout(ImpactDev* d, uint32_t h); // VC3 DID frame tables of the X server layout for h lines
void vc3_dctl_write(ImpactDev* d);
void rss_init(ImpactDev* d);
bool display_init(ImpactDev* d);
bool hw_cursor_set_hook(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move_hook(FbDev* self, int32_t x, int32_t y, bool visible);

// Modes (impact_mode.cc, impact_vfc.cc, impact_ddc.cc)
// Why vfc_compile refused a mode
enum class VfcError : uint8_t { kNone, kGeometry, kTiming, kLayout, kTables, kNoMemory };
bool vfc_compile(const VfcMode& m, VfcOut& o, bool tables, VfcError* why);
bool mode_set(ImpactDev* d, const abi::DrmModeInfo& m);
void prom_mode(const ImpactDev* d, abi::DrmModeInfo& m);
bool hw_set_mode_hook(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
void hw_get_modes_hook(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out);
bool ddc_read_edid(ImpactDev* d, gpu::Vec<uint8_t>& out);
bool mode_boot_timing(ImpactDev* d); // the timing of the boot after a board reset, mode_set stays false

// System pages for BOs (impact_dma.cc): host memory and them at an offset, bytes from off to the end of its range
uint8_t* host(ImpactDev* d, uint64_t off);
uint64_t host_room(const ImpactDev* d, uint64_t off);
const SysMem* sys_at(const ImpactDev* d, uint64_t off);
bool sys_table(ImpactDev* d, uint32_t sel, const SysMem& m); // its pages in selector sel
void init_sys(FbDev& b);

// 2D and the frame buffer slots (impact_2d.cc)
bool fill_rect(ImpactDev* d, uint32_t bank, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t word);
bool mono_rect(ImpactDev* d, uint32_t bank, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits, uint32_t stride);
bool copy_rect(ImpactDev* d, uint32_t sbank, uint32_t sx, uint32_t sy, uint32_t dbank, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h);
// The slot of the surface at host offset off (claim: take one for it, of w x h pixels, 0: as many as fit), -1: none
int32_t slot_of(ImpactDev* d, uint64_t off, uint32_t pitch, PipeFmt fmt, bool claim, bool tiled = false, uint32_t w = 0, uint32_t h = 0);
// The board's pixels of the rectangle current; overwrite: the caller replaces all of them
bool slot_need(ImpactDev* d, uint32_t i, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool overwrite);
void slot_touch(ImpactDev* d, uint32_t i, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
bool slot_flush(ImpactDev* d, uint32_t i);
void slots_sync(ImpactDev* d);
void slots_forget(ImpactDev* d, uint64_t off, uint64_t bytes);
void slots_wrote(ImpactDev* d, uint64_t off, uint64_t bytes);
bool slots_reset(ImpactDev* d); // after a mode set: the screen alone, in buffer 0 and shown
void init_2d(FbDev& b);

} // namespace fb::impact
