// 3dfx Voodoo driver: probe, command FIFO, fences and engine reset
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The FIFO setup, manual bumping, wrap jumps and the engine reset follow the mesa-remeber tdfx kernel driver
// (tdfx_fifo.c), which took them from Glide 3 and xf86-video-tdfx. Voodoo2 counts holes instead of bumps: the words
// run as written, a batch retires once the read pointer passed it.

#include "drivers/3dfx-voodoo/voodoo_internal.h"

namespace fb::voodoo {

VoodooDev g_voodoo;

namespace {

constexpr uint32_t kRingBytes = 256u << 10;
constexpr uint32_t kMarkerDw = 4;
constexpr uint32_t kMaxBatchDw = 64u * 1024u / 4u;
constexpr uint64_t kStallUs = 2000000; // without progress of the read pointer the engine is locked up
constexpr uint32_t kBlindPolls = 2000000;

uint32_t fifo_reg(uint32_t r) { return kCmdFifo0 + r; }
// Glide keeps 16 bytes at the end of the Voodoo2 FIFO unused, the jump goes into the first
uint32_t jmp_dw(const VoodooDev* d) { return is_cvg(d) ? 4u : 1u; }
uint64_t clock_us(VoodooDev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

// First dword a queued, running or open batch still needs; ~0u: none
uint32_t ring_tail(const VoodooDev* d) {
    if (d->seq_retired != d->seq_emitted) return d->running.start;
    if (d->queue_head < d->queue.size()) return d->queue[d->queue_head].start;
    return d->batch_ndw ? d->batch_start : ~0u;
}

void bump(VoodooDev* d, uint32_t ndw) {
    vd_mb();
    while (ndw) {
        const uint32_t n = ndw < kFifoBumpMax ? ndw : kFifoBumpMax;
        w32(d->mmio, fifo_reg(kFifoBump), n);
        ndw -= n;
    }
}

void ring_jump(VoodooDev* d) {
    ring_put(d, kPkt0JmpLocal | d->ring_off << 4);
    d->batch_ndw += 1;
    vd_mb();
    d->wptr = 0;
}

} // namespace

bool hw_idle(VoodooDev* d) {
    if (is_sst(d)) return sst_idle(d);
    if (r32(d->mmio, fifo_reg(kFifoDepth))) return false;
    for (int i = 0; i < 3; ++i)
        if (r32(d->mmio, kStatus) & kStatusBusy) return false;
    return true;
}

// Our ring in command FIFO 0 with manual bumping; the engine is idle
void fifo_install(VoodooDev* d, uint32_t start) {
    const uint32_t base = d->ring_off + start * 4u, pages = (d->ring_dw * 4u >> 12) - 1u;
    w32(d->mmio, fifo_reg(kFifoBaseSize), 0);
    w32(d->mmio, fifo_reg(kFifoBaseAddr), d->ring_off >> 12);
    w32(d->mmio, fifo_reg(kFifoBump), 0);
    w32(d->mmio, fifo_reg(kFifoRdPtrL), base);
    w32(d->mmio, fifo_reg(kFifoRdPtrH), 0);
    w32(d->mmio, fifo_reg(kFifoAMin), base - 4u);
    w32(d->mmio, fifo_reg(kFifoAMax), base - 4u);
    w32(d->mmio, fifo_reg(kFifoDepth), 0);
    w32(d->mmio, fifo_reg(kFifoHoleCount), 0);
    w32(d->mmio, kCmdFifoThresh, d->chip == Chip::kBanshee ? (0x9u << 5) | 0x2u : (0xfu << 5) | 0x8u);
    w32(d->mmio, fifo_reg(kFifoBaseSize), pages | kFifoEnable | kFifoDisableHoles);
    d->last_rdptr = base;
    d->fifo_installed = true;
}

// FBI, 2D engine and the command stream as Glide resets them after a timeout
void engine_reset(VoodooDev* d) {
    const bool sst = is_sst(d);
    if (d->ring)
        usr::KlogLine(*d->ring).s("[3dfx] engine locked up: status ").x(r32(d->mmio, kStatus)).s(", read pointer ")
            .x(r32(d->mmio, sst ? kSstFifoRdPtr : fifo_reg(kFifoRdPtrL))).s(" of ").x(d->ring_off + d->running.end * 4u).s(", depth ")
            .u(r32(d->mmio, sst ? kSstFifoDepth : fifo_reg(kFifoDepth)) & 0xffffu);
    const uint32_t hung = static_cast<uint32_t>(d->seq_retired + 1);
    bool ok = true;
    if (sst) {
        ok = sst_reset(d);
    } else {
        w32(d->mmio, fifo_reg(kFifoBaseSize), 0);
        const uint32_t misc0 = r32(d->mmio, kMiscInit0), misc1 = r32(d->mmio, kMiscInit1);
        w32(d->mmio, kMiscInit0, misc0 | kMisc0GrxReset | kMisc0FbiFifoReset | kMisc0TwoDReset);
        w32(d->mmio, kMiscInit1, misc1 | kMisc1CmdStreamReset);
        for (int i = 0; i < 1000; ++i) (void)r32(d->mmio, kStatus);
        w32(d->mmio, kMiscInit1, misc1);
        w32(d->mmio, kMiscInit0, misc0);
        for (int i = 0; i < 1000; ++i) (void)r32(d->mmio, kStatus);
    }
    d->seq_emitted = d->seq_retired = d->seq_queued;
    d->queue.clear(), d->queue_head = 0;
    d->fifo_installed = false, d->wptr = d->batch_start = d->batch_ndw = 0, d->engine = Engine::kNone;
    invalidate_3d(d);
    bool idle = false;
    for (uint32_t i = 0; ok && i < 100000 && !idle; ++i) idle = hw_idle(d);
    ok = ok && idle;
    if (d->ring) usr::KlogLine(*d->ring).s(ok ? "[3dfx] reset, it works again" : "[3dfx] the reset did not help, no more GPU work");
    if (d->base.gpu_reset) d->base.gpu_reset(&d->base, {ok, true, 0u, hung, static_cast<uint32_t>(d->seq_queued)});
    if (!ok) {
        d->base.hw_lost = true;
        if (sst) sst_shutdown(d); // the monitor back to the VGA card
    }
}

void ring_put(VoodooDev* d, uint32_t v) {
    if (d->chip == Chip::kSst1) return sst_direct_put(d, v);
    if (is_cvg(d)) { // through the FIFO window, which the chip counts
        w32(d->mmio, kSstFifoWindow + d->wptr++ * 4u, v);
        return;
    }
    auto* p = reinterpret_cast<volatile uint32_t*>(reinterpret_cast<volatile uint8_t*>(d->base.pixels) + d->ring_off) + d->wptr++;
    *p = d->swizzle ? v : abi::cpu_to_le32(v);
}

void ring_write(VoodooDev* d, const uint32_t* v, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) ring_put(d, v[i]);
    d->batch_ndw += n;
}

// Room for ndw contiguous dwords in a batch of engine e
bool ring_begin(VoodooDev* d, Engine e, uint32_t ndw) {
    if (d->base.hw_lost) return false;
    if (d->chip == Chip::kSst1) return d->engine = e, true; // written at once (sst_direct_put)
    if (d->engine != e && d->batch_ndw && !ring_kick(d)) return false;
    ndw += kMarkerDw; // the end of the batch stays reserved
    const uint32_t jmp = jmp_dw(d);
    if (ndw + jmp + 1u > d->ring_dw / 2u) return false;
    if (is_cvg(d) && !d->fifo_installed) sst_fifo_install(d, d->wptr); // only words written with it enabled count
    if (d->batch_ndw + ndw > kMaxBatchDw && !ring_kick(d)) return false;
    d->engine = e;
    for (;;) {
        const uint32_t tail = ring_tail(d);
        if (tail == ~0u || tail <= d->wptr) {
            if (d->wptr + ndw + jmp <= d->ring_dw) return true;
            if (ndw < (tail == ~0u ? d->wptr : tail)) { // wrap, the start was read
                if (!d->batch_ndw) d->batch_start = d->wptr;
                ring_jump(d);
                return true;
            }
        } else if (d->wptr + ndw < tail) {
            return true;
        }
        // Voodoo2 runs the open batch already and idles only after its nopCMD
        const uint64_t oldest = d->seq_retired + 1;
        if ((oldest > d->seq_queued || is_cvg(d)) && !ring_kick(d)) return false;
        if (!ring_wait(d, oldest)) return false;
        d->engine = e;
    }
}

// Ends the open batch with a nop; it starts once the ones before it are done
bool ring_kick(VoodooDev* d) {
    if (!d->batch_ndw) return true;
    ring_put(d, pkt1(kNopCmd, 1));
    ring_put(d, 0);
    d->batch_ndw += 2;
    vd_mb();
    if (d->chip == Chip::kSst1) {
        ++d->seq_queued, d->batch_ndw = 0, d->engine = Engine::kNone;
        return (void)ring_poll(d), true;
    }
    if (is_cvg(d)) (void)r32(d->mmio, kSstStatus); // the FIFO window reads undefined data, a register read posts the writes
    if (!d->queue.push({d->batch_start, d->wptr, d->batch_ndw})) return false;
    ++d->seq_queued;
    d->batch_start = d->wptr, d->batch_ndw = 0, d->engine = Engine::kNone;
    (void)ring_poll(d);
    return true;
}

// Retires the running batch once the FIFO is drained and the engine idle, starts the next; true: all done
// Voodoo2: the engine runs the batches as written and touches memory only through the FIFO, in order
bool cvg_poll(VoodooDev* d) {
    const uint64_t now = clock_us(d);
    if (d->seq_emitted != d->seq_queued) d->seq_emitted = d->seq_queued, d->progress_us = now;
    if (d->seq_retired != d->seq_emitted && d->fifo_installed) {
        const uint32_t rdptr = r32(d->mmio, kSstFifoRdPtr);
        if (rdptr != d->last_rdptr) d->last_rdptr = rdptr, d->progress_us = now;
        if (sst_idle(d) && !(r32(d->mmio, kSstFifoHoles) & 0xffffu)) {
            d->seq_retired = d->seq_emitted, d->queue_head = static_cast<uint32_t>(d->queue.size());
        } else {
            // ring distances from the start of the oldest batch
            const uint32_t start = d->queue[d->queue_head].start, done = ((rdptr - d->ring_off) / 4u + d->ring_dw - start) % d->ring_dw;
            for (; d->queue_head < d->queue.size(); ++d->queue_head, ++d->seq_retired)
                if ((d->queue[d->queue_head].end + d->ring_dw - start) % d->ring_dw > done) break;
            if (d->seq_retired != d->seq_emitted && d->ring && now - d->progress_us > kStallUs) {
                engine_reset(d);
                return true;
            }
        }
    }
    if (d->queue_head < d->queue.size()) d->running = d->queue[d->queue_head];
    else d->queue.clear(), d->queue_head = 0;
    return d->seq_retired == d->seq_queued;
}

// Voodoo Graphics: the batches are written already; done once the PCI FIFO is drained and the chip idle
bool sst1_poll(VoodooDev* d) {
    if (d->seq_retired == d->seq_queued) return true;
    const uint64_t now = clock_us(d);
    if (d->seq_emitted != d->seq_queued) d->seq_emitted = d->seq_queued, d->progress_us = now;
    if (sst_idle(d)) d->seq_retired = d->seq_queued;
    else if (d->ring && now - d->progress_us > kStallUs) engine_reset(d);
    return d->seq_retired == d->seq_queued;
}

bool ring_poll(VoodooDev* d) {
    if (d->chip == Chip::kSst1) return sst1_poll(d);
    if (is_cvg(d)) return cvg_poll(d);
    if (d->seq_retired != d->seq_emitted && d->fifo_installed) {
        const uint32_t rdptr = r32(d->mmio, fifo_reg(kFifoRdPtrL));
        const uint64_t now = clock_us(d);
        if (rdptr != d->last_rdptr) d->last_rdptr = rdptr, d->progress_us = now;
        if (rdptr == d->ring_off + d->running.end * 4u && hw_idle(d)) {
            d->seq_retired = d->seq_emitted;
        } else if (d->ring && now - d->progress_us > kStallUs) {
            engine_reset(d);
            return true;
        }
    }
    if (d->seq_retired == d->seq_emitted && d->queue_head < d->queue.size()) {
        const Batch b = d->queue[d->queue_head++];
        if (!d->fifo_installed) fifo_install(d, b.start);
        bump(d, b.ndw);
        d->running = b, ++d->seq_emitted, d->progress_us = clock_us(d);
    }
    if (d->queue_head == d->queue.size()) d->queue.clear(), d->queue_head = 0;
    return d->seq_retired == d->seq_queued;
}

// Returns once batch seq is done; false: the engine was reset instead
bool ring_wait(VoodooDev* d, uint64_t seq) {
    for (uint32_t i = 0;; ++i) {
        (void)ring_poll(d);
        if (d->seq_retired >= seq) return !d->base.hw_lost;
        if (d->base.hw_lost || seq > d->seq_queued) return false;
        if (!d->ring && i > kBlindPolls) return engine_reset(d), false;
        if (d->ring && (i & 1023u) == 1023u && clock_us(d) - d->progress_us > 1000) usr::sleep_ms(*d->ring, 1);
    }
}

void vd_wait_idle(FbDev* self) {
    VoodooDev* d = dev_of(self);
    if (d->base.hw_lost) return;
    (void)ring_kick(d);
    (void)ring_wait(d, d->seq_queued);
}

void vd_flush(FbDev* self) {
    VoodooDev* d = dev_of(self);
    if (!d->base.hw_lost) (void)ring_kick(d);
}

uint64_t vd_fence(FbDev* self) {
    VoodooDev* d = dev_of(self);
    if (d->base.hw_lost) return 0;
    (void)ring_kick(d);
    return d->seq_queued;
}

bool vd_fence_passed(FbDev* self, uint64_t token) {
    VoodooDev* d = dev_of(self);
    return d->seq_retired >= token || ring_poll(d) || d->seq_retired >= token;
}

bool vd_work(FbDev* self, uint32_t n, GpuWork& w) {
    const VoodooDev* d = dev_of(self);
    if (n) return false;
    w.count = static_cast<uint32_t>(d->seq_queued) + (d->batch_ndw ? 1u : 0u);
    w.next = static_cast<uint32_t>(d->seq_queued) + 1u, w.last = static_cast<uint32_t>(d->seq_queued), w.done = static_cast<uint32_t>(d->seq_retired);
    return true;
}

// Memory the texel cache may hold goes to another use
void vd_vram_free(FbDev* self, uint64_t, uint64_t) { dev_of(self)->tex_dirty = true; }

void vd_status(FbDev* self, gpu::Vec<char>& out) {
    VoodooDev* d = dev_of(self);
    auto put = [&](const char* s) {
        while (*s) (void)out.push(*s++);
    };
    auto num = [&](uint64_t v) {
        char b[24];
        int n = 0;
        do b[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        while (n) (void)out.push(b[--n]);
    };
    put(" tmus="), num(d->tmus), put(" vram_kb="), num(d->vram_size >> 10), put(" batches="), num(d->seq_queued), put(" retired="), num(d->seq_retired);
    put(" tile_zs="), num(d->tile_zs);
}

// Video memory of the board from its strapping, as the X driver and the kernel driver read it
uint64_t probe_vram(VoodooDev* d, uint64_t bar) {
    const uint32_t dram0 = r32(d->mmio, kDramInit0), dram1 = r32(d->mmio, kDramInit1);
    const uint64_t chips = dram0 & kDramInit0SgramChips ? 8u : 4u;
    uint64_t size;
    if (d->chip != Chip::kVsa100) // SDRAM boards use 16 Mbit parts only, the SGRAM straps are ignored
        size = dram1 & kDramInit1Sdram ? 16u << 20 : chips * (dram0 & (1u << 27) ? 2u : 1u) << 20;
    else
        size = chips << (dram0 >> 27 & 7u) << 20;
    return size < bar ? size : bar;
}

// xf86-video-tdfx: Banshee 270 MHz, Voodoo3 2000 300 MHz, 3000 and Voodoo4/5 350 MHz
uint32_t chip_max_clock(Chip c, uint16_t device, uint8_t rev) {
    if (c == Chip::kBanshee) return 270000;
    if (c == Chip::kVsa100) return 350000;
    (void)device;
    return rev >= 2 ? 350000 : 300000; // the revision of Voodoo3 3000 boards; open: subsystem IDs tell them apart
}

} // namespace fb::voodoo

namespace fb {
using namespace voodoo;

FbDev* probe_3dfx_voodoo_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.device == abi::kPciDev3dfxVoodoo1 || pinfo.device == abi::kPciDev3dfxVoodoo2) return sst_probe(ring, pinfo);
    // BAR0 registers, BAR1 the linear frame buffer, BAR2 I/O space with the VGA registers
    if (!abi::pci_bar_va(pinfo, 0) || !abi::pci_bar_va(pinfo, 1)) return nullptr;
    if (pinfo.func != 0) return nullptr; // VSA-100: only the first chip
    VoodooDev& d = g_voodoo;
    d = VoodooDev{};
    d.ring = &ring, d.mmio = abi::pci_bar_va(pinfo, 0), d.device = pinfo.device, d.rev = pinfo.rev;
    switch (pinfo.device) {
    case abi::kPciDev3dfxBanshee: d.chip = Chip::kBanshee, d.base.name = "3dfx-banshee"; break;
    case abi::kPciDev3dfxVoodoo4:
    case abi::kPciDev3dfxVoodoo5: d.chip = Chip::kVsa100, d.base.name = "3dfx-vsa100"; break;
    default: d.chip = Chip::kVoodoo3, d.base.name = "3dfx-voodoo3"; break;
    }
    if (const uintptr_t io = abi::pci_bar_va(pinfo, 2)) d.vga = vga::mmio_io(io + (vga::kLegacyBase - 0x300u));
    else if (const uint16_t port = abi::pci_bar_port(pinfo, 2)) d.vga = vga::port_io(static_cast<uint16_t>(port + (vga::kLegacyBase - 0x300u)));
    d.max_clock = chip_max_clock(d.chip, d.device, d.rev);

    // Little-endian access through the aperture: the ring is written byte swapped on big-endian hosts
    w32(d.mmio, kMiscInit0, r32(d.mmio, kMiscInit0) & ~(kMisc0ByteSwizzle | kMisc0WordSwizzle));
    d.vram_size = probe_vram(&d, pinfo.bar[1].size);
    if (d.vram_size < (4u << 20)) {
        usr::KlogLine(ring).s("[3dfx] ").s(d.base.name).s(": ").u(static_cast<uint32_t>(d.vram_size >> 10)).s(" KiB of video memory, too little");
        return nullptr;
    }
    const uint32_t lfb = r32(d.mmio, kLfbMemoryConfig);
    uint64_t tiled = lfb & kLfbTileBegin;
    if (d.chip == Chip::kVsa100) tiled |= uint64_t{lfb >> kLfbTileBeginHiShift & 3u} << 13;
    if ((tiled << 12) < d.vram_size)
        usr::KlogLine(ring).s("[3dfx] the aperture is tiled above ").x(static_cast<uint32_t>(tiled << 12)).s(": CPU access there is garbled");
    d.tmus = d.chip == Chip::kBanshee || (d.chip == Chip::kVoodoo3 && d.vram_size <= (8u << 20)) ? 1u : 2u;

    // The end of video memory: the hardware cursor, the null texture and the ring
    d.ring_dw = kRingBytes / 4u;
    d.ring_off = static_cast<uint32_t>(d.vram_size - kRingBytes);
    d.cur_off = d.ring_off - 4096u;
    d.null_tex = d.cur_off + 1024u;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(abi::pci_bar_va(pinfo, 1));
    d.base.vram_bytes = d.cur_off;
    for (uint32_t i = 0; i < 16; i += 4) *reinterpret_cast<volatile uint32_t*>(reinterpret_cast<volatile uint8_t*>(d.base.pixels) + d.null_tex + i) = 0;
    if (!hw_idle(&d)) engine_reset(&d);

    d.base.hw_present = d.base.hw_2d_accel = d.base.hw_3d_accel = true;
    d.base.hw_stencil = d.base.hw_depth24 = is_vsa(&d);
    d.base.scanout_align = 4096;
    d.base.hw_wait_idle = vd_wait_idle, d.base.hw_flush = vd_flush, d.base.hw_fence = vd_fence, d.base.hw_fence_passed = vd_fence_passed;
    d.base.hw_work = vd_work, d.base.hw_vram_free = vd_vram_free, d.base.hw_status = vd_status;
    d.base.hw_fill_area = vd_fill_area, d.base.hw_copy_area = vd_copy_area, d.base.hw_fill_rect = vd_fill_rect, d.base.hw_blit_2d = vd_blit_2d;
    d.base.hw_set_mode = vd_set_mode, d.base.hw_set_scanout = vd_set_scanout, d.base.depths = kDepth8 | kDepth16 | kDepth24 | kDepth32;
    d.base.hw_cursor = true, d.base.hw_cursor_set = vd_cursor_set, d.base.hw_cursor_move = vd_cursor_move;
    init_pipe(&d);
    read_edid(&d);
    usr::KlogLine(ring).s("[3dfx] ").s(d.base.name).s(", ").u(static_cast<uint32_t>(d.vram_size >> 20)).s(" MiB, ").u(d.tmus).s(d.tmus > 1 ? " TMUs" : " TMU")
        .s(d.vga.ok() ? "" : ", no VGA register access: the firmware mode stays");

    // The mode the firmware set up stays without VGA register access; Banshee and Voodoo3 draw 3D at 16 bpp only
    abi::FbBootInfo boot{};
    const uint32_t depth = is_vsa(&d) ? 32u : 16u;
    if (!d.vga.ok() && usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&boot), sizeof(boot), 6, 111)) == 0 &&
        boot.present && boot.width && boot.height && (boot.bpp == 16u || boot.bpp == 24u || boot.bpp == 32u) && uint64_t{boot.pitch} * boot.height <= d.base.vram_bytes) {
        d.base.width = boot.width, d.base.height = boot.height, d.base.pitch = boot.pitch;
        (void)d.base.set_depth(boot.bpp);
        d.base.fb_bytes = size_t{boot.pitch} * boot.height;
        d.scanout_off = r32(d.mmio, kVidDesktopStartAddr) & 0xffffffu;
        d.vidproc = r32(d.mmio, kVidProcCfg);
        return &d.base;
    }
    modes::ModeTiming m;
    uint32_t w = 1024, h = 768;
    if (d.edid.valid && modes::mode_preferred(d.edid, d.max_clock, m)) w = m.hdisplay, h = m.vdisplay;
    if (vd_set_mode(&d.base, w, h, depth) || vd_set_mode(&d.base, 1024, 768, depth) || vd_set_mode(&d.base, 640, 480, depth)) return &d.base;
    return nullptr;
}

} // namespace fb
