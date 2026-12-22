// 3Dlabs GLINT Gamma with one or two GLINT MX (Oxygen GMX 2000): probe, memory, logical command DMA, Sync fences of
// each MX, reset. Never tried on hardware: Linux glint_drv.c / glint_dma.c / glint_irq.c, X driver tx_dac.c.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/pci_client.h"
#include "drivers/3dlabs-glint/gl_internal.h"

namespace fb::gl {

GlDev g_gl;

namespace {

constexpr uint32_t kSlotBytes = 65536, kSlots = 8, kPageTableBytes = kPageTableEntries * 4;
constexpr uint32_t kKickPolls = 100000;

uintptr_t dma_va_base() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return driver_fixed_va(0x0000001000360000ULL);
#elif defined(__i386__)
    return driver_fixed_va(0x20320000U);
#else
    return driver_fixed_va(0x10360000U);
#endif
}

GlDev* ctx_of(glint::Ring& r) { return static_cast<GlDev*>(r.ctx); }

// Logical address setup of the DRI1 driver: command mode, page table (Linux glint_gamma_dma_hw_init)
void dma_hw_init(GlDev* d) {
    glint::w32(d->mmio, kGCommandMode, kCommandMode);
    glint::w32(d->mmio, kGDmaControl, 0);
    glint::w32(d->mmio, kGPageTableAddr, d->page_table_pa);
    glint::w32(d->mmio, kGPageTableLength, kPageTableLength);
    if (dual(d)) glint::w32(d->mmio, kGCsrAperture, glint::r32(d->mmio, kGCsrAperture) | kCsrSecondary);
}

// The Gamma takes a new DMACount once its command unit is ready (Linux glint_gamma_dma_start)
void gamma_start(glint::Ring& r, uint32_t s, uint32_t bytes) {
    glint::w32(r.mmio, glint::kDmaAddress, r.pa + s * r.slot_bytes);
    for (uint32_t i = 0; i < kKickPolls && glint::r32(r.mmio, kGCommandStatus) != kCommandReady; ++i) {}
    glint::w32(r.mmio, glint::kDmaCount, bytes / 4);
}

// Each MX puts the Sync tag into its output FIFO, then the Gamma interrupts
void gamma_trailer(glint::Ring& r, uint64_t) {
    glint::ring_reg(r, glint::kFilterMode, kFilterSyncTag);
    glint::ring_reg(r, glint::kSync, 0);
    glint::ring_reg(r, kCommandInterrupt, 0);
}

// A batch is done once every MX reported its Sync; one batch runs at a time, so the tags count batches
void gamma_read_output(glint::Ring& r, bool count) {
    GlDev* d = ctx_of(r);
    uint64_t done = ~0ull;
    for (uint32_t n = 0; n < d->nmx; ++n) {
        const uint32_t at = n * kMxStride;
        for (uint32_t reads = 0, words; reads < 1024 && (words = glint::r32(r.mmio, at + glint::kOutFifoWords));)
            for (; words && reads < 1024; --words, ++reads)
                if (glint::r32(r.mmio, at + glint::kOutputFifo) == glint::kSync && count && d->sync[n] < r.started) ++d->sync[n];
        done = d->sync[n] < done ? d->sync[n] : done;
    }
    if (count && done != ~0ull && done > r.done) r.done = done;
}

void gamma_irq_ack(glint::Ring& r) {
    glint::w32(r.mmio, kGCommandIntFlags, kCommandInt);
    glint::w32(r.mmio, kGIntFlags, kGIntMask);
}

// DMACount 0 does not stop a transfer: abort it and set up the logical addresses again (Linux glint_gamma_reset_hw)
bool gamma_reset(glint::Ring& r) {
    GlDev* d = ctx_of(r);
    glint::w32(d->mmio, kGCommandMode, kCommandMode | kAbortInput | kAbortOutput);
    dma_hw_init(d);
    gamma_read_output(r, false);
    for (uint32_t n = 0; n < d->nmx; ++n) d->sync[n] = r.queued;
    ++d->resets;
    return !glint::r32(d->mmio, glint::kDmaCount);
}

void on_reset(glint::Ring& r, bool ok, uint64_t hung) {
    GlDev* d = ctx_of(r);
    usr::KlogLine(*d->io).s("[glint] engine reset after batch ").u(static_cast<uint32_t>(hung)).s(ok ? ", recovered" : ", lost");
    d->engine_dirty = true;
    if (!ok) d->base.hw_lost = true;
    if (ok) emit_reset(d);
    if (d->base.gpu_reset) d->base.gpu_reset(&d->base, {ok, true, 0u, static_cast<uint32_t>(hung), static_cast<uint32_t>(r.queued)});
}

int32_t dma_keep(GlDev* d, bool keep) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, abi::kDevMapPciDmaKeep, 0);
    q.aux[0] = d->bdf, q.aux[1] = keep;
    return usr::ring_call(*d->io, q);
}

// Slots back to back in the logical address space from 0, the page table behind them at bus address pa + their bytes
bool map_ring(GlDev* d, uint8_t* va, uint64_t pa, uint32_t slots) {
    const uint32_t bytes = slots * kSlotBytes;
    d->page_table = reinterpret_cast<uint32_t*>(va + bytes);
    d->page_table_pa = static_cast<uint32_t>(pa + bytes);
    for (uint32_t i = 0; i < kPageTableEntries; ++i)
        d->page_table[i] = abi::cpu_to_le32(i < bytes >> kPageShift ? static_cast<uint32_t>(pa + (uint64_t{i} << kPageShift)) | kPteFlags : 0u);
    glint::mb();
    dma_hw_init(d);
    return glint::ring_init(d->ring, va, 0, kSlotBytes, slots);
}

void setup_ring(GlDev* d) {
    glint::Ring& r = d->ring;
    r.mmio = d->mmio, r.io = d->io, r.ctx = d;
    r.start = gamma_start, r.trailer = gamma_trailer, r.read_output = gamma_read_output, r.irq_ack = gamma_irq_ack;
    r.reset = gamma_reset, r.on_reset = on_reset;
    for (uint32_t slots = kSlots; slots >= 2; slots /= 2) {
        uint64_t pa = 0;
        const uint32_t bytes = slots * kSlotBytes;
        abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, dma_va_base(), bytes + kPageTableBytes, 0, 131);
        q.aux[0] = reinterpret_cast<uintptr_t>(&pa);
        if (usr::ring_call(*d->io, q) || !pa || pa + bytes + kPageTableBytes > 0xffffffffull) continue;
        d->dma_va = dma_va_base();
        if (map_ring(d, reinterpret_cast<uint8_t*>(d->dma_va), pa, slots)) return;
    }
    usr::KlogLine(*d->io).s("[glint] no DMA memory, commands go through the input FIFO");
    (void)glint::ring_init(r, nullptr, 0, 0, 0);
}

// An earlier driver may have left a batch running and Sync tags in the output FIFOs
void take_over(GlDev* d) {
    for (const uint64_t end = usr::clock_us(*d->io) + 100000; glint::r32(d->mmio, glint::kDmaCount) && usr::clock_us(*d->io) < end;)
        usr::sleep_ms(*d->io, 1);
    if (glint::r32(d->mmio, glint::kDmaCount)) (void)gamma_reset(d->ring);
    gamma_read_output(d->ring, false);
    if (const int32_t r = dma_keep(d, true); r < 0) usr::KlogLine(*d->io).s("[glint] memory is not kept after a crash, error ").u(static_cast<uint32_t>(-r));
}

void claim_irq(GlDev* d) {
    glint::w32(d->mmio, kGDelayTimer, 0);
    glint::w32(d->mmio, kGCommandIntEnable, 0);
    glint::w32(d->mmio, kGIntEnable, 0);
    gamma_irq_ack(d->ring);
    if (!d->irq || usr::ring_call(*d->io, usr::make_sqe(abi::OpCode::kIrqClaim, d->irq, 0, 0, 0, 133)) != 0) return;
    d->ring.irq = d->irq, d->ring.irq_mask = kGIntMask, d->ring.irq_claimed = true;
    glint::w32(d->mmio, kGIntEnable, kGIntMask);
    glint::w32(d->mmio, kGCommandIntEnable, kCommandInt);
    glint::w32(d->mmio, kGDelayTimer, kDelayTimer);
}

// Local buffer of MX n from its EDO bank setup (Linux glint_probe_lb)
uint64_t lb_bytes(const GlDev* d, uint32_t n) {
    const uint32_t ctl = mx_rd(d, n, kLbMemoryCtl), edo = mx_rd(d, n, kLbMemoryEdo), bank = (edo & kLbEdoBankMask) >> kLbEdoBankShift;
    if (!(edo & kLbEdoEnabled) || !bank) return 0;
    return (uint64_t{256} << 10 << (bank - 1)) * (ctl & kLbTwoBanks ? 2 : 1);
}

void gl_hw_flush(FbDev* self) { (void)glint::ring_kick(dev_of(self)->ring); }
uint64_t gl_hw_fence(FbDev* self) { return glint::ring_kick(dev_of(self)->ring); }
bool gl_hw_fence_passed(FbDev* self, uint64_t token) { return glint::ring_poll(dev_of(self)->ring, token); }

void gl_stop(FbDev* self) {
    GlDev* d = dev_of(self);
    if (!self->hw_lost) gl_wait_idle(self);
    glint::w32(d->mmio, kGIntEnable, 0);
    glint::w32(d->mmio, kGCommandIntEnable, 0);
    if (!self->hw_lost) (void)dma_keep(d, false);
}

void gl_hw_status(FbDev* self, gpu::Vec<char>& out) {
    const GlDev* d = dev_of(self);
    auto s = [&](const char* t) { (void)out.append(t, usr::cstr_len(t)); };
    auto u = [&](uint64_t v) {
        char b[24];
        (void)out.append(b, usr::append_uint(b, 0, v));
    };
    s(" mx="), u(d->nmx), s(" lb_kib="), u(d->lb_bytes >> 10), s(" dma="), s(d->ring.va ? "slots" : "fifo");
    s(" irq="), s(d->ring.irq_claimed ? "command" : "poll"), s(" depth="), u(self->depth()), s(" batches="), u(d->ring.done);
    s(" draws="), u(d->draws), s(" tris="), u(d->tris), s(" uploads="), u(d->tex_uploads), s(" resets="), u(d->resets);
    if (d->mode.clock) s(" clock="), u(d->mode.clock);
}

} // namespace

// Engine state of the start and after each reset (Linux glint_gamma_emit_reset); two MX own alternate scanlines
void emit_reset(GlDev* d) {
    struct Pair {
        uint16_t tag;
        uint32_t v;
    };
    using namespace glint;
    static constexpr Pair kState[] = {
        {kFilterMode, kFilterSyncTag}, {kScissorMode, kScissorScreen}, {kScreenSize, 0}, {gl::kPixelSize, 0},
        {kWindowOrigin, 0}, {kFbReadMode, 0}, {kLbReadMode, 0}, {kFbWriteMode, 0}, {kLbWriteMode, 0}, {kFbPixelOffset, 0},
        {kFbSourceOffset, 0}, {kLbSourceOffset, 0}, {gl::kLbWindowOffset, 0}, {kFbWindowBase, 0}, {kLbWindowBase, 0},
        {kTextureDownloadOffset, 0}, {kTextureReadMode, 0}, {kDitherMode, 0}, {kAlphaBlendMode, 0}, {kColorDdaMode, 0},
        {kTextureColorMode, 0}, {kTextureAddressMode, 0}, {kWindow, 0}, {kDepthMode, 0}, {kStencilMode, 0},
        {kRouterMode, 0}, {kFogMode, 0}, {kAntialiasMode, 0}, {kAlphaTestMode, 0}, {kAreaStippleMode, 0},
        {kLineStippleMode, 0}, {kLogicalOpMode, 0}, {kStatisticMode, 0}, {gl::kPatternRamMode, 0}, {gl::kChromaTestMode, 0},
        {kFbHardwareWriteMask, ~0u}, {kFbSoftwareWriteMask, ~0u}, {kDeltaMode, kDeltaTargetMx},
    };
    constexpr uint32_t n = sizeof(kState) / sizeof(Pair);
    if (!room(d, 2 * (n + 6 + kTxBaseAddrs))) return;
    if (dual(d)) {
        reg(d, gl::kBroadcastMask, 1), reg(d, gl::kScanlineOwnership, 1);
        reg(d, gl::kBroadcastMask, 2), reg(d, gl::kScanlineOwnership, 5);
        reg(d, gl::kBroadcastMask, 3);
    }
    reg(d, kRasterizerMode, dual(d) ? kRmMultiGlint : 0u);
    for (uint32_t i = 0; i < n; ++i) reg(d, kState[i].tag, kState[i].v);
    for (uint32_t i = 0; i < kTxBaseAddrs; ++i) reg(d, kTxBaseAddr0 + i, 0);
    d->engine_dirty = true, d->engine_3d = false;
    d->stores.forget();
}

void gl_wait_idle(FbDev* self) {
    GlDev* d = dev_of(self);
    if (self->hw_lost) return;
    if (room(d, 2)) reg(d, glint::kWaitForCompletion, 0);
    (void)glint::ring_idle(d->ring);
}

bool fb_target(const GlDev* d, uint64_t off, uint32_t pitch, uint32_t cpp, uint32_t w, uint32_t h, Target& t) {
    if (!cpp || pitch % cpp || off >> 32 || off + uint64_t{pitch} * h > d->base.vram_bytes) return false;
    t = Target{0, 0, cpp, w, h};
    uint32_t code;
    if (dual(d)) {
        // rows alternate between the MX: even aperture rows, engine rows of the aperture's width
        if (pitch != d->stride || off % (2ull * d->stride) || w > d->eng_pitch) return false;
        t.base = static_cast<uint32_t>(off / (2ull * d->stride)) * d->eng_pitch, t.pitch = d->eng_pitch;
        return true;
    }
    if (off % cpp || !mx_pp(pitch / cpp, code) || w > pitch / cpp) return false;
    t.base = static_cast<uint32_t>(off / cpp), t.pitch = pitch / cpp;
    return true;
}

} // namespace fb::gl

namespace fb {
using namespace gl;

FbDev* probe_3dlabs_glint_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t regs = abi::pci_bar_va(pinfo, 0);
    if (!regs || pinfo.bar[0].map_size < kMxStride) return nullptr;
    GlDev& d = g_gl;
    d = GlDev{};
    d.io = &ring, d.mmio = regs, d.irq = pinfo.irq;
    d.bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    d.ring.ctx = &d, d.ring.mmio = regs, d.ring.io = &ring;

    // the rasterizers are the other functions of the slot (Linux glint_find_rasterizers)
    for (uint8_t fn = 0; fn < 8 && d.nmx < kMaxMx; ++fn) {
        uint32_t id = 0, bar2 = 0;
        const uint32_t bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, fn);
        if (fn == pinfo.func || !usr::pci_cfg_read32(ring, bdf, 0, &id) ||
            id != (uint32_t{abi::kPciDev3dlabsGlintMx} << 16 | abi::kPciVend3dlabs))
            continue;
        (void)usr::pci_cfg_read32(ring, bdf, 0x18, &bar2);
        d.mx_bar2[d.nmx++] = bar2 & ~0xfu;
    }
    if (!d.nmx || pinfo.bar[0].map_size < uint64_t{d.nmx} * kMxStride) {
        usr::KlogLine(ring).s("[glint] Gamma without GLINT MX");
        return nullptr;
    }
    if (dual(&d)) glint::w32(regs, kGCsrAperture, glint::r32(regs, kGCsrAperture) | kCsrSecondary);

    // the frame buffer aperture of the Gamma, else the one of the only MX (Linux glint_probe_memory)
    uintptr_t mem = abi::pci_bar_va(pinfo, 2);
    uint64_t bar_bytes = pinfo.bar[2].map_size;
    abi::PciDevInfo mx0{};
    if ((!mem || !bar_bytes) && !dual(&d)) {
        for (uint8_t fn = 0; fn < 8; ++fn) {
            uint32_t id = 0;
            const uint32_t bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, fn);
            if (usr::pci_cfg_read32(ring, bdf, 0, &id) && id == (uint32_t{abi::kPciDev3dlabsGlintMx} << 16 | abi::kPciVend3dlabs) &&
                usr::pci_map_retry(ring, bdf, mx0, 1u << 2, 4)) {
                mem = abi::pci_bar_va(mx0, 2), bar_bytes = mx0.bar[2].map_size;
                break;
            }
        }
    }
    if (!mem || !bar_bytes) {
        usr::KlogLine(ring).s("[glint] no frame buffer aperture");
        return nullptr;
    }
    const uint64_t per_mx = uint64_t{1} << 20 << ((mx_rd(&d, 0, kFbMemoryCtl) >> 29) & 7);
    d.fb_bytes = per_mx < bar_bytes ? per_mx : bar_bytes;
    if (dual(&d)) {
        const uint32_t multiap = (glint::r32(regs, kGChipConfig) & kMultiApMask) >> kMultiApShift;
        if (!multiap) {
            usr::KlogLine(ring).s("[glint] two rasterizers without interleaved aperture");
            return nullptr;
        }
        uint64_t ap = uint64_t{8} << 20 << multiap, all = 2 * per_mx;
        all = all < ap ? all : ap;
        d.fb_bytes = all < bar_bytes ? all : bar_bytes;
    }
    d.lb_bytes = lb_bytes(&d, 0);
    for (uint32_t n = 1; n < d.nmx; ++n) {
        const uint64_t l = lb_bytes(&d, n);
        d.lb_bytes = l < d.lb_bytes ? l : d.lb_bytes;
    }
    d.lb_bytes &= ~uint64_t{4095};
    d.vram = reinterpret_cast<volatile uint8_t*>(mem);
    usr::KlogLine(ring).s("[glint] Gamma, ").u(d.nmx).s(" MX, frame buffer ").u(static_cast<uint32_t>(d.fb_bytes >> 10)).s(" KiB, local buffer ")
        .u(static_cast<uint32_t>(d.lb_bytes >> 10)).s(" KiB per MX");

    FbDev& b = d.base;
    b.name = "3dlabs-glint";
    b.hw_present = true, b.hw_2d_accel = true;
    b.pixels = reinterpret_cast<volatile uint32_t*>(mem), b.vram_bytes = static_cast<size_t>(d.fb_bytes);
    b.scanout_align = 4096;
    b.hw_flush = gl_hw_flush, b.hw_wait_idle = gl_wait_idle, b.hw_fence = gl_hw_fence, b.hw_fence_passed = gl_hw_fence_passed;
    b.hw_stop = gl_stop, b.hw_status = gl_hw_status;

    setup_ring(&d);
    take_over(&d);
    claim_irq(&d);
    emit_reset(&d);
    gl_init_2d(b);
    gl_init_pipe(b);

    d.rgb640 = rgb640_probe(&d);
    if (d.rgb640) b.depths = kDepth8 | kDepth15 | kDepth16 | kDepth32, b.hw_set_mode = gl_hw_set_mode;
    else usr::KlogLine(ring).s("[glint] RAMDAC is not an IBM RGB640: the boot mode stays");

    abi::FbBootInfo binfo{};
    const bool boot = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&binfo), sizeof(binfo), 6, 111)) == 0 &&
                      binfo.present && binfo.width && binfo.height && (binfo.bpp == 32 || binfo.bpp == 16);
    if (d.rgb640) {
        const uint32_t w = boot ? binfo.width : 1280u, h = boot ? binfo.height : 1024u;
        // the largest depth whose front and back buffer leave a quarter of the frame buffer
        const uint32_t depth = 2 * uint64_t{screen_pitch(d.nmx, w, 32)} * h <= d.fb_bytes * 3 / 4 ? 32 : 16;
        if (gl_hw_set_mode(&b, w, h, depth) || gl_hw_set_mode(&b, 1024, 768, depth) || gl_hw_set_mode(&b, 640, 480, 16)) return &b;
    }
    if (!boot || dual(&d)) return nullptr;
    b.width = binfo.width, b.height = binfo.height, b.pitch = binfo.pitch;
    (void)b.set_depth(binfo.bpp);
    b.fb_bytes = size_t{binfo.pitch} * binfo.height;
    return &b;
}

} // namespace fb
