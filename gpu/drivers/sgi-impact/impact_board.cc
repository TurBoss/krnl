// SGI IMPACT boards: register maps, board info, the start of the board the PROM brought up
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-impact/impact.h"
#include "drivers/sgi-impact/impact_ge.h"

namespace fb::impact {

ImpactDev g_impact;

const Chip kHq4 = {
    .name = "IMPACTSR (HQ4)", .hq = 4,
    .status = kHq4Status, .fifostatus = kHq4FifoStatus, .giostatus = kHq4GioStatus, .dmabusy = kHq4DmaBusy,
    .flags = kHq4Flags, .flags_clr = kHq4FlagsClr,
    .cfifo = kHq4Cfifo, .cfifop = kHq4CfifoKernel, .cfifo_vendor = kHq4CfifoVendor,
    .fifo_reg = {0x040000, 0x040008, 0x040010, 0x040020, 0x040028, 0x040030}, .fifo_val = {0x47, 0x14, 0x64, 0x40, 0x10, 0},
    .cnt_mask = 0xff, .cfifo_max = 128,
    .xmap = kHq4Xmap, .vc3 = kHq4Vc3, .rss = kHq4Rss, .dac_index = kHq4DacIndex, .dac_data = kHq4DacData, .dispen = 0x070d88,
    .monitor_id = kHq4MonitorId, .hq_cfg0 = kHq4Ctl0, .hq_cfg1 = kHq4Ctl1,
    .pools = 5, .tbl_end = 0, .kp_484 = true, .xio = true, .dcb_halved = true, .pp1_upload = 0x6300, .alpha_preload = true,
    .ddc = true, .pcd = kHq4Pcd, .clockcfg = kHq4ClockCfg, .clk_pll = 0xc8000000, .clk_run = 0xe8000000,
    .gamma_addr = kHq4GammaAddr, .gamma_data = kHq4GammaData,
    .cmap_addr = kHq4CmapAddr, .cmap_data = kHq4CmapData, .cmap_status = kHq4CmapStatus, .ddc_s0 = kHq4DdcS0, .ddc_s1 = kHq4DdcS1,
    .hq_ucode = kHq4Ucode, .ge_ucode_data = kHq4GeUcodeData, .ge_ucode_addr = kHq4GeUcodeAddr, .ge_readback = 0x058230,
    .ctxsw_port = kHq4CtxswPort, .ge_rb_wait = false, .cfifo_tok = 0,
    .intr_status = kHq4IntrStatus, .intr_ack = kHq4IntrAck, .intr_mask = kHq4IntrMask, .intr_disable = kHq4IntrDisable,
};

// Indigo2 GIO: krnl has no IP22/IP28 port; the table documents the offsets for one
const Chip kHq3 = {
    .name = "IMPACT (HQ3)", .hq = 3,
    .status = 0x070000, .fifostatus = 0x070004, .giostatus = 0x070100, .dmabusy = 0x070104, .flags = 0, .flags_clr = 0,
    .cfifo = 0x070080, .cfifop = 0x050080, .cfifo_vendor = 0,
    .fifo_reg = {0x050020, 0x050024, 0x050028, 0x05002c, 0x050030, 0x050034}, .fifo_val = {0x20, 0x14, 0x64, 0x28, 0x14, 0xfff},
    .cnt_mask = 0x7f, .cfifo_max = 64,
    .xmap = 0x061c00, .vc3 = 0x062000, .rss = 0x07c000, .dac_index = 0x061811, .dac_data = 0x061910, .dispen = 0x060d88,
    .monitor_id = 0x061308, .hq_cfg0 = 0x050000, .hq_cfg1 = 0x050114,
    .pools = 4, .tbl_end = 0x050900, .kp_484 = false, .xio = false, .dcb_halved = false, .pp1_upload = 0x6200, .alpha_preload = false,
    .ddc = false, .pcd = 0, .clockcfg = 0x062408, .clk_pll = 0x40000000, .clk_run = 0x60000000,
    .gamma_addr = 0x061810, .gamma_data = 0x061890,
    .cmap_addr = 0x060c30, .cmap_data = 0x060d18, .cmap_status = 0x061208, .ddc_s0 = 0, .ddc_s1 = 0,
    .hq_ucode = 0x040000, .ge_ucode_data = 0x050040, .ge_ucode_addr = 0x050044, .ge_readback = 0x050230,
    .ctxsw_port = 0, .ge_rb_wait = true, .cfifo_tok = 4,
    .intr_status = 0x050008, .intr_ack = 0x05000c, .intr_mask = 0x050018, .intr_disable = 0x05001c,
};

namespace {

void append(gpu::Vec<char>& out, const char* s) {
    while (*s) (void)out.push(*s++);
}

void append_u(gpu::Vec<char>& out, uint64_t v) {
    char buf[21];
    uint32_t n = 0;
    do buf[n++] = static_cast<char>('0' + v % 10); while (v /= 10);
    while (n) (void)out.push(buf[--n]);
}

void kv(gpu::Vec<char>& out, const char* k, uint64_t v) {
    append(out, " "), append(out, k), append(out, "="), append_u(out, v);
}

void hw_status_hook(FbDev* self, gpu::Vec<char>& out) {
    const ImpactDev* d = dev_of(self);
    kv(out, "ge", d->num_ge), kv(out, "rss", d->num_rss), kv(out, "tram_mb", d->tram_mb), kv(out, "monitor", d->monitor_id);
    kv(out, "db32", d->db32), kv(out, "shown", d->shown), kv(out, "hung", d->hung);
    kv(out, "fills", d->fills), kv(out, "monos", d->monos), kv(out, "copies", d->copies), kv(out, "uploads", d->uploads);
    kv(out, "readbacks", d->readbacks), kv(out, "up_kb", d->up_bytes >> 10), kv(out, "rb_kb", d->rb_bytes >> 10);
    kv(out, "triangles", d->triangles);
}

// IRIX GatherInfo: board config byte (GEs 1:0, product ID 6:5), clock byte (RSS and TRAM codes)
void board_info(ImpactDev* d) {
    const uint32_t cfg = r8(d->mmio, d->chip->vc3 + kVc3ConfigByte), clk = r8(d->mmio, d->chip->vc3 + kVc3ClockByte);
    const uint32_t cls = cfg >> 5 & 3;
    uint32_t rss = 1, t0 = 0;
    d->num_ge = cfg & 3, d->board_class = cls;
    if (cls == 0) {
        const uint32_t t34 = clk >> 4 & 7;
        t0 = 1u << (clk & 3);
        rss = t34 == 7 || t34 == 3 ? 1 : 2;
    } else if (cls >= 2) {
        rss = d->num_ge;
        t0 = (clk & 3) == 3 ? 0 : 4;
    }
    d->num_rss = rss ? rss : 1, d->tram_mb = t0;
    static const char* const kNames[] = {"Solid Impact", "High Impact", "Super Solid Impact", "Maximum Impact"};
    if (d->num_ge == 1 && d->num_rss == 1) d->board_name = kNames[d->tram_mb ? 1 : 0];
    else if (d->num_ge == 2 && d->num_rss == 2) d->board_name = kNames[d->tram_mb ? 3 : 2];
    else if (d->num_ge == 2 && d->num_rss == 1 && d->tram_mb) d->board_name = "High-AA Impact";
    if (d->chip->monitor_id) d->monitor_id = r8(d->mmio, d->chip->monitor_id) >> 4 & 0xf;
}

} // namespace

// The PROM's 1280x1024 timing stays until a mode is set; the screen is slot 0, the buffer the PROM shows
bool board_start(ImpactDev* d) {
    board_info(d);
    abi::DrmModeInfo prom{};
    prom_mode(d, prom);
    d->width = prom.width, d->height = prom.height;
    FbDev& b = d->base;
    b.name = "sgi-impact";
    b.hw_present = true;
    b.width = d->width, b.height = d->height, b.pitch = d->width * 4;
    b.set_depth(32);
    b.depths = kDepth32;
    b.fb_bytes = size_t{b.pitch} * b.height;
    b.vram_heap_start = b.fb_bytes;
    b.hw_info = d->board_name;
    b.hw_status = hw_status_hook;
    b.hw_wait_idle = hw_wait_idle_hook;
    b.hw_flush = hw_flush_hook;
    b.hw_fence = hw_fence_hook;
    b.hw_fence_passed = hw_fence_passed_hook;
    b.hw_cursor = true;
    b.hw_cursor_set = hw_cursor_set_hook;
    b.hw_cursor_move = hw_cursor_move_hook;
    b.hw_set_mode = hw_set_mode_hook;
    b.hw_get_modes = hw_get_modes_hook;
    init_2d(b);
    const GeStart ge = ge_bringup(d); // kUp: board reset, DMA and display set up again under the IRIX microcode
    if (ge == GeStart::kFailed) return false;
    if (ge == GeStart::kNone && (!dma_reset(d) || !pool_table(d, false) || !display_init(d))) return false;
    if (slot_of(d, 0, b.pitch, PipeFmt::kB8G8R8A8Unorm, true, false, d->width, d->height) != 0 ||
        !slot_need(d, 0, 0, 0, d->width, d->height, true) || !fill_rect(d, 0, 0, 0, d->width, d->height, 0))
        return false; // zero like the host memory behind it
    show_bank(d, 0);
    init_3d(b);
    return !d->hung;
}

} // namespace fb::impact
