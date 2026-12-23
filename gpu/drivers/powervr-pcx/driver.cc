// PowerVR PCX2 (NEC 1033:0046) render-only card: found on the PCI bus after the display driver, it takes the display's
// 3D hooks when the display has no 3D (or with powervr_pcx=1) and renders into the display's memory; the display keeps
// mode setting, 2D, scanout and the cursor
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "common/pci_client.h"
#include "common/read_all.h"
#include "drivers/powervr-pcx/mmio.h"
#include "drivers/powervr-pcx/pcx_internal.h"

namespace fb {

namespace pcx {

PcxDev g_pcx;

namespace {

constexpr uint32_t kParamSets = 2;
constexpr uint64_t kSysSpace = uint64_t{1} << 40; // offsets of our host memory past the display's

uint32_t hex(const char* s, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) {
        const char c = s[i];
        v = v << 4 | static_cast<uint32_t>(c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0);
    }
    return v;
}

// powervr_pcx=0 / =1 on the kernel command line, -1 without
int cmdline_choice(abi::IoRing& ring) {
    usr::Vec<char> text;
    if (!usr::read_all(ring, "/proc/cmdline", text)) return -1;
    static constexpr char kKey[] = "powervr_pcx=";
    const size_t len = sizeof(kKey) - 1;
    for (size_t i = 0; i + len < text.size(); ++i) {
        if (__builtin_memcmp(text.data() + i, kKey, len) || (i && text[i - 1] != ' ' && text[i - 1] != '\n')) continue;
        return text[i + len] == '1' ? 1 : text[i + len] == '0' ? 0 : -1;
    }
    return -1;
}

void log(PcxDev* d, const char* a, const char* b = "") {
    if (d->io) usr::KlogLine(*d->io).s("[powervr-pcx] ").s(a).s(b);
}

// --- the display's hooks, chained ---

// Display work on memory the card renders: the scene first; renders of the card wait for the display's engine
void sync_scene(PcxDev* d) {
    if (d->dead) return;
    if (d->scene_open || d->clear_pending) render_scene(d, false);
    if (d->running) wait_render(d, d->seq_kicked);
}

void pcx_flush(FbDev* self) {
    PcxDev* d = dev_of(self);
    if (!d->dead && (d->scene_open || d->clear_pending)) render_scene(d, true); // the scene stays open within the frame
    if (d->disp.hw_flush) d->disp.hw_flush(self);
}

// The CPU may write the target next: the scene ends, the next keeps the target by tile copies
void pcx_wait_idle(FbDev* self) {
    PcxDev* d = dev_of(self);
    sync_scene(d);
    if (d->disp.hw_wait_idle) d->disp.hw_wait_idle(self);
}

void pcx_stop(FbDev* self) {
    PcxDev* d = dev_of(self);
    sync_scene(d);
    if (d->disp.hw_stop) d->disp.hw_stop(self);
}

void pcx_vram_free(FbDev* self, uint64_t off, uint64_t bytes) {
    PcxDev* d = dev_of(self);
    tex_forget(d, off, bytes);
    if (d->target.valid() && d->target.vram < off + bytes && off < d->target.vram + uint64_t{d->target.pitch} * d->target.height) {
        sync_scene(d);
        d->target = {};
    }
    if (d->disp.hw_vram_free) d->disp.hw_vram_free(self, off, bytes);
}

void pcx_cpu_wrote(FbDev* self, uint64_t off, uint64_t bytes) {
    PcxDev* d = dev_of(self);
    tex_rendered(d, off, bytes);
    if (d->disp.pipe_cpu_wrote) d->disp.pipe_cpu_wrote(self, off, bytes);
}

// Host memory of textures: the display's where it has some, else ours past its offsets
bool pcx_sys_take(FbDev* self, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    PcxDev* d = dev_of(self);
    PcxDev::SysBlock b{};
    if (d->disp.hw_sys_take) {
        if (!d->disp.hw_sys_take(self, bytes, off, cpu)) return false;
        b = {off, bytes, nullptr, cpu};
    } else {
        if (!bytes || bytes > self->sys_limit || self->sys_used > self->sys_limit - bytes) return false;
        const uint64_t at = d->sys_space.alloc(bytes, 4096);
        void* mem = at ? usr::malloc(static_cast<size_t>(bytes) + 4095) : nullptr;
        if (!mem) {
            if (at) d->sys_space.release(at, bytes);
            return false;
        }
        auto* p = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(mem) + 4095) & ~uintptr_t{4095});
        __builtin_memset(p, 0, static_cast<size_t>(bytes));
        b = {at, bytes, mem, p};
        self->sys_used += bytes;
    }
    if (!d->sys.push(b)) {
        if (b.mem) usr::free(b.mem), d->sys_space.release(b.off, bytes), self->sys_used -= bytes;
        else d->disp.hw_sys_give(self, b.off);
        return false;
    }
    off = b.off, cpu = b.cpu;
    return true;
}

void pcx_sys_give(FbDev* self, uint64_t off) {
    PcxDev* d = dev_of(self);
    for (size_t i = 0; i < d->sys.size(); ++i) {
        if (d->sys[i].off != off) continue;
        const PcxDev::SysBlock b = d->sys[i];
        tex_forget(d, b.off, b.bytes);
        d->sys[i] = d->sys.back();
        d->sys.pop();
        if (b.mem) {
            usr::free(b.mem), d->sys_space.release(b.off, b.bytes), self->sys_used -= b.bytes;
            return;
        }
        break;
    }
    if (d->disp.hw_sys_give) d->disp.hw_sys_give(self, off);
}

uint8_t* pcx_sys_cpu(const FbDev* self, uint64_t off, uint64_t bytes) { return cpu_of(dev_of(self), off, bytes); }

// Scanout of a target the card rendered: after its render
bool pcx_set_scanout(FbDev* self, uint32_t off, bool vsync) {
    PcxDev* d = dev_of(self);
    if (d->running) wait_render(d, d->seq_kicked);
    return d->disp.hw_set_scanout(self, off, vsync);
}
bool pcx_queue_scanout(FbDev* self, uint32_t off) {
    PcxDev* d = dev_of(self);
    if (d->running) wait_render(d, d->seq_kicked);
    return d->disp.hw_queue_scanout(self, off);
}

// 2D work of the display on memory the scene may render
bool pcx_fill_rect(FbDev* self, uint32_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.hw_fill_rect(self, off, pitch, x, y, w, h, rgb);
}
bool pcx_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.hw_blit_2d(self, dst, src, pitch, dx, dy, sx, sy, w, h);
}
bool pcx_blit_mono(FbDev* self, uint32_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits, size_t n) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.hw_blit_mono1bpp(self, off, pitch, x, y, w, h, fg, bg, bits, n);
}
bool pcx_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t px) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.hw_fill_area(self, a, w, h, bytes, px);
}
bool pcx_copy_area(FbDev* self, const Area& a, const Area& b, uint32_t w, uint32_t h, uint32_t bytes) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.hw_copy_area(self, a, b, w, h, bytes);
}
bool pcx_write(FbDev* self, uint64_t dst, const void* data, uint32_t bytes) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.pipe_write(self, dst, data, bytes);
}
bool pcx_write_rows(FbDev* self, uint64_t dst, uint64_t pitch, const void* data, uint32_t row, uint32_t rows) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.pipe_write_rows(self, dst, pitch, data, row, rows);
}
bool pcx_copy(FbDev* self, uint64_t dst, uint64_t src, uint64_t bytes) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.pipe_copy(self, dst, src, bytes);
}
bool pcx_copy_rows(FbDev* self, uint64_t dst, uint64_t dp, uint64_t src, uint64_t sp, uint32_t row, uint32_t rows) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.pipe_copy_rows(self, dst, dp, src, sp, row, rows);
}
bool pcx_vram_clear(FbDev* self, uint64_t off, uint64_t bytes) {
    sync_scene(dev_of(self));
    return dev_of(self)->disp.hw_vram_clear(self, off, bytes);
}
// Textures in the card's layout are not the display's: those blits go through the CPU
bool pcx_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter f, bool mx_, bool my_) {
    if (!ds.pitch || !ss.pitch || ds.driver_zs || ss.driver_zs) return pipe_decline(*self, "powervr-pcx: blit of the card's layout");
    sync_scene(dev_of(self));
    return dev_of(self)->disp.pipe_blit(self, ds, dr, ss, sr, f, mx_, my_);
}

void pcx_status(FbDev* self, gpu::Vec<char>& out) {
    PcxDev* d = dev_of(self);
    if (d->disp.hw_status) d->disp.hw_status(self, out);
    const DevStats& s = d->stats;
    const Stats& sc = d->scene.stats();
    (void)out.fmt(" pcx=%s pcx_irq=%u pcx_renders=%lu pcx_irq_done=%lu pcx_polled=%lu pcx_timeouts=%lu pcx_irq_missed=%lu"
                     " pcx_bands=%lu pcx_band_drops=%lu pcx_keep_tiles=%lu pcx_layers=%lu pcx_skipped=%lu pcx_tris=%lu pcx_culled=%lu"
                     " pcx_tex_builds=%lu pcx_tex_inplace=%lu pcx_tex_evicts=%lu pcx_tex_fail=%lu pcx_tex_reduced=%lu pcx_tex_kib=%lu"
                     " pcx_lmem_free_kib=%u pcx_last_us=%lu",
                     d->chip ? d->chip->name : "none", d->irq_claimed ? d->irq : 0u, static_cast<unsigned long>(s.renders),
                     static_cast<unsigned long>(s.irq_done), static_cast<unsigned long>(s.poll_done), static_cast<unsigned long>(s.timeouts),
                     static_cast<unsigned long>(s.irq_missed), static_cast<unsigned long>(s.bands), static_cast<unsigned long>(s.band_drops),
                     static_cast<unsigned long>(s.keep_tiles), static_cast<unsigned long>(s.layers), static_cast<unsigned long>(s.skipped),
                     static_cast<unsigned long>(sc.tris), static_cast<unsigned long>(sc.culled), static_cast<unsigned long>(s.tex_builds),
                     static_cast<unsigned long>(s.tex_inplace), static_cast<unsigned long>(s.tex_evicts), static_cast<unsigned long>(s.tex_fail),
                     static_cast<unsigned long>(s.tex_reduced), static_cast<unsigned long>(s.tex_bytes >> 10), d->heap.avail() >> 10,
                     static_cast<unsigned long>(s.last_us));
}

// What the display draws in 3D goes: the card has the 3D hooks, targets in linear rows
void take_hooks(PcxDev* d) {
    FbDev& b = *d->fb;
    d->disp = b;
    b.pipe_shader_create = nullptr, b.pipe_shader_destroy = nullptr, b.pipe_draw = nullptr, b.pipe_draw_supported = nullptr;
    b.pipe_raster = nullptr, b.pipe_raster_flush = nullptr, b.pipe_raster_present = nullptr, b.pipe_raster_clear = nullptr;
    b.pipe_resolve_host = nullptr, b.pipe_discard_host = nullptr;
    b.pipe_dispatch_supported = nullptr, b.pipe_dispatch = nullptr, b.draw_fixed = nullptr, b.draw_begin = nullptr, b.fixed_fragment_ok = nullptr;
    b.pipe_query_create = nullptr, b.pipe_query_destroy = nullptr, b.pipe_query_begin = nullptr, b.pipe_query_end = nullptr, b.pipe_query_result = nullptr;
    b.pipe_tex_copy = nullptr, b.pipe_tex_write_shm = nullptr, b.pipe_ms_linearize = nullptr, b.pipe_blit_region = nullptr;
    b.color_layout = nullptr, b.color_show = nullptr, b.color_cpu_begin = nullptr, b.color_cpu_end = nullptr, b.color_read = nullptr, b.color_2d = nullptr;
    b.hw_fence = nullptr, b.hw_fence_passed = nullptr, b.hw_vram_retire = nullptr, b.hw_flip_fenced = nullptr;
    b.hw_sys_map = nullptr, b.hw_sys_unmap = nullptr;
    b.high_start = b.high_end = 0, b.high_write = nullptr, b.high_read = nullptr, b.zs_high = false;
    b.pipe_tex_views = false, b.linear_tex = false, b.tile_scanout = false;
    b.hw_flush = pcx_flush, b.hw_wait_idle = pcx_wait_idle, b.hw_stop = pcx_stop, b.hw_vram_free = pcx_vram_free;
    b.pipe_cpu_wrote = pcx_cpu_wrote, b.hw_status = pcx_status;
    b.hw_sys_take = pcx_sys_take, b.hw_sys_give = pcx_sys_give, b.hw_sys_cpu = pcx_sys_cpu;
    if (b.hw_set_scanout) b.hw_set_scanout = pcx_set_scanout;
    if (b.hw_queue_scanout) b.hw_queue_scanout = pcx_queue_scanout;
    if (b.hw_fill_rect) b.hw_fill_rect = pcx_fill_rect;
    if (b.hw_blit_2d) b.hw_blit_2d = pcx_blit_2d;
    if (b.hw_blit_mono1bpp) b.hw_blit_mono1bpp = pcx_blit_mono;
    if (b.hw_fill_area) b.hw_fill_area = pcx_fill_area;
    if (b.hw_copy_area) b.hw_copy_area = pcx_copy_area;
    if (b.pipe_write) b.pipe_write = pcx_write;
    if (b.pipe_write_rows) b.pipe_write_rows = pcx_write_rows;
    if (b.pipe_copy) b.pipe_copy = pcx_copy;
    if (b.pipe_copy_rows) b.pipe_copy_rows = pcx_copy_rows;
    if (b.hw_vram_clear) b.hw_vram_clear = pcx_vram_clear;
    if (b.pipe_blit) b.pipe_blit = pcx_blit;
    init_pipe(d);
}

} // namespace

void sync_display(PcxDev* d) {
    if (d->disp.hw_wait_idle) d->disp.hw_wait_idle(d->fb);
}

// The card on the bus, its registers and local memory, the engine, parameter memory and the display's hooks
bool attach(abi::IoRing* io, FbDev& display, const abi::PciDevInfo& p, const ChipInfo& chip, uintptr_t regs, volatile uint8_t* lmem, uint32_t lmem_bytes) {
    PcxDev* d = &g_pcx;
    d->fb = &display, d->io = io, d->chip = &chip, d->regs = regs, d->lmem = lmem, d->lmem_bytes = lmem_bytes;
    d->bdf = abi::pci_encode_bdf(p.bus, p.slot, p.func), d->irq = p.irq;
    const Caps caps{chip.c_erratum, chip.blend_factors, chip.surface_bilinear, chip.min_planes, chip.max_planes};
    if (!d->sys_space.init(mx(uint64_t{display.vram_bytes}, uint64_t{display.fb_bytes}) + kSysSpace, kSysSpace) || !hw_init(d) ||
        !d->scene.init(caps, SupportTex{kWhiteTexWord, kFogRampTexWord})) {
        log(d, "no memory for the driver state");
        return false;
    }
    if (d->io) usr::pci_dma_on(*d->io, p); // idle after hw_init: no render before the first STARTRENDER
    if (!param_sets_init(d, kParamSets)) {
        log(d, "no DMA memory for the parameter sets in one 16 MiB window");
        param_sets_fini(d);
        return false;
    }
    d->irq_claimed = d->io && d->irq && usr::ring_call(*d->io, usr::make_sqe(abi::OpCode::kIrqClaim, d->irq, 0, 0, 0, 140)) == 0;
    take_hooks(d);
    return true;
}

} // namespace pcx

// After the display probe: the PCX2 renders for a display without 3D, powervr_pcx=1 for any, powervr_pcx=0 never
void attach_powervr_pcx(abi::IoRing& ring, FbDev& display) {
    using namespace pcx;
    usr::Vec<char> list;
    if (!usr::read_all(ring, "/dev/pci", list)) return;
    const char* ln = nullptr;
    const ChipInfo* chip = nullptr;
    for (const char* p = list.data(); *p;) {
        const char* row = p;
        while (*p && *p != '\n') ++p;
        const size_t len = static_cast<size_t>(p - row);
        if (*p) ++p;
        if (len < 17 || row[2] != ':' || row[5] != '.' || row[12] != ':' || hex(row + 8, 4) != abi::kPciVendNec) continue;
        const uint32_t dev = hex(row + 13, 4);
        if (dev == kPciPcx1) {
            usr::KlogLine(ring).s("[powervr-pcx] PCX1 at ").s("not supported (untested)");
            continue;
        }
        if (dev == kPciPcx2) ln = row;
    }
    if (!ln) return;
    const int choice = cmdline_choice(ring);
    const bool has_3d = display.pipe_caps != nullptr;
    if (choice == 0 || (has_3d && choice != 1)) {
        usr::KlogLine(ring).s("[powervr-pcx] PCX2 found, not attached: ").s(choice == 0 ? "powervr_pcx=0" : "the display has 3D (powervr_pcx=1 attaches)");
        return;
    }
    if (!display.vram_bus || !display.pixels) {
        usr::KlogLine(ring).s("[powervr-pcx] PCX2 found, not attached: the display's memory has no bus address for the card");
        return;
    }
    const auto pid = static_cast<uint32_t>(usr::ring_call(ring, usr::make_sqe(abi::OpCode::kGetId, 0, 0, 0, 0, 108)));
    if (usr::pci_bind(ring, ln, "gpu-srv", pid) < 0) return;
    abi::PciDevInfo pinfo{};
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&pinfo), sizeof(pinfo), 3, 109);
    q.aux[0] = abi::pci_encode_bdf(static_cast<uint8_t>(hex(ln, 2)), static_cast<uint8_t>(hex(ln + 3, 2)), static_cast<uint8_t>(ln[6] - '0'));
    q.aux[1] = 1u << 1; // local memory write-combining, registers uncached
    const bool mapped = usr::ring_call(ring, q) == 0 && pinfo.present;
    const uint64_t regs = mapped ? abi::pci_bar_va(pinfo, 0) : 0, lmem = mapped ? abi::pci_bar_va(pinfo, 1) : 0;
    if (!regs || !lmem || pinfo.bar[0].map_size < kRegsBytes || pinfo.bar[1].map_size < kLmemBytes) {
        usr::KlogLine(ring).s("[powervr-pcx] BARs do not hold registers and 4 MB local memory");
        (void)usr::pci_unbind(ring, ln);
        return;
    }
    chip = chip_lookup(pinfo.device, pinfo.rev);
    const uint32_t id = mmio_r32(static_cast<uintptr_t>(regs), kId * 4u), rev = mmio_r32(static_cast<uintptr_t>(regs), kRevision * 4u);
    if (!chip || id == 0xffffffffu) {
        usr::KlogLine(ring).s("[powervr-pcx] registers not decoded, ID ").x(id);
        (void)usr::pci_unbind(ring, ln);
        return;
    }
    if (!attach(&ring, display, pinfo, *chip, static_cast<uintptr_t>(regs), reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(lmem)), kLmemBytes)) {
        (void)usr::pci_unbind(ring, ln);
        return;
    }
    usr::KlogLine(ring).s("[powervr-pcx] ").s(chip->name).s(" rev ").x(pinfo.rev, 2).s(" ID ").x(id).s(" REVISION ").x(rev).s(", ")
        .s(g_pcx.irq_claimed ? "end of render interrupt" : "polled").s(", renders for ").s(display.name ? display.name : "the display")
        .s(choice == 1 ? " (powervr_pcx=1)" : " (no 3D of its own)");
}

} // namespace fb
