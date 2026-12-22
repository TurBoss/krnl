// ati-rage128: probe, command stream, CCE ring, PCI GART and engine control (mesa-remeber DRM r128_cce.c, r128_gart.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/ati-rage128/r128_internal.h"
#include "drivers/common/firmware.h"
#include "common/klog.h"
#include "common/pci_client.h"

namespace fb::r128 {

R128Dev g_r128{};

// --- Command stream ---

// Room for the trailer of a batch: the pixel cache flush and the fence
constexpr uint32_t kTrailer = 4;

uint32_t* emit_begin(R128Dev* m, uint32_t dwords) {
    if (m->tail + dwords + kTrailer > m->batch.size()) kick(m);
    return m->batch.data() + m->tail;
}

void emit(R128Dev* m, uint32_t reg, uint32_t v) {
    uint32_t* p = emit_begin(m, 2);
    p[0] = pkt0(reg, 1), p[1] = v;
    m->tail += 2;
}

// Header of n consecutive registers, the caller stores the n values
uint32_t* emit_regs(R128Dev* m, uint32_t reg, uint32_t n) {
    uint32_t* p = emit_begin(m, n + 1);
    p[0] = pkt0(reg, n);
    m->tail += n + 1;
    return p + 1;
}

uint32_t pll_r(uintptr_t mmio, uint32_t idx) {
    w8(mmio, kRegClockCntlIndex, static_cast<uint8_t>(idx & 0x3fu));
    return r32(mmio, kRegClockCntlData);
}

void pll_w(uintptr_t mmio, uint32_t idx, uint32_t v) {
    w8(mmio, kRegClockCntlIndex, static_cast<uint8_t>((idx & 0x3fu) | kPllWrEn));
    w32(mmio, kRegClockCntlData, v);
}

bool wait_fifo(uintptr_t mmio, uint32_t entries) {
    for (uint32_t i = 0; i < kBlindPolls; ++i)
        if ((r32(mmio, kRegGuiStat) & kGuiFifoMask) >= entries) return true;
    return false;
}

bool pixcache_flush(uintptr_t mmio) {
    w32(mmio, kRegPcNguiCtlstat, r32(mmio, kRegPcNguiCtlstat) | kPcFlushAll);
    for (uint32_t i = 0; i < kBlindPolls; ++i)
        if (!(r32(mmio, kRegPcNguiCtlstat) & kPcBusy)) return true;
    return false;
}

// MMIO idle wait, the CCE stopped or drained (r128_do_wait_for_idle)
bool wait_engine_idle(uintptr_t mmio) {
    if (!wait_fifo(mmio, 64)) return false;
    for (uint32_t i = 0; i < kBlindPolls; ++i)
        if (!(r32(mmio, kRegGuiStat) & kGuiActive)) return pixcache_flush(mmio);
    return false;
}

// Without the CCE: the PACKET0 and PACKET1 writes of the batch, in FIFO slots
void replay(R128Dev* m) {
    const uint32_t* p = m->batch.data();
    for (uint32_t i = 0; i < m->tail;) {
        const uint32_t h = p[i++], type = h >> 30;
        if (type == 0) {
            uint32_t reg = (h & 0x7fffu) << 2, n = (h >> 16 & 0x3fffu) + 1u;
            const bool one = h & kPkt0OneReg;
            reg &= ~(kPkt0OneReg << 2);
            while (n) {
                const uint32_t part = n < 32u ? n : 32u;
                (void)wait_fifo(m->mmio, part);
                for (uint32_t k = 0; k < part; ++k, reg += one ? 0u : 4u) w32(m->mmio, reg, p[i++]);
                n -= part;
            }
        } else if (type == 1) {
            (void)wait_fifo(m->mmio, 2);
            w32(m->mmio, (h & 0x7ffu) << 2, p[i++]);
            w32(m->mmio, (h >> 11 & 0x7ffu) << 2, p[i++]);
        } else if (type == 3) {
            i += (h >> 16 & 0x3fffu) + 1u; // never built without the CCE
        }
    }
}

// Ring dwords the CCE has not read yet are not free; one stays empty
uint32_t ring_free(const R128Dev* m) {
    const uint32_t rptr = r32(m->mmio, kRegPm4DlRptr) & (m->ring_dw - 1u);
    return (rptr - m->ring_tail - 1u) & (m->ring_dw - 1u);
}

void ring_put(R128Dev* m, const uint32_t* p, uint32_t n) {
    auto* ring = reinterpret_cast<volatile uint32_t*>(m->dma_va + m->ring_off);
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t i = m->ring_tail, v = abi::cpu_to_le32(p[k]);
        ring[i] = v;
        if (i < kRingShadow) ring[m->ring_dw + i] = v; // early chips read past the end before they wrap
        m->ring_tail = (i + 1u) & (m->ring_dw - 1u);
    }
}

// The fence the CCE wrote last gives the completed batches
bool poll(R128Dev* m) {
    if (m->done == m->seq) return true;
    const uint32_t ahead = static_cast<uint32_t>(m->seq) - r32(m->mmio, kRegFence);
    if (ahead <= m->seq - m->done) m->done = m->seq - ahead;
    return m->done == m->seq;
}

// GUI soft reset, which stops the CCE (r128_do_engine_reset)
void reset_core(R128Dev* m) {
    const uintptr_t mmio = m->mmio;
    (void)pixcache_flush(mmio);
    const uint32_t index = r32(mmio, kRegClockCntlIndex), mclk = pll_r(mmio, kPllMclkCntl);
    pll_w(mmio, kPllMclkCntl, mclk | kForceGcp | kForcePipe3dCp);
    const uint32_t gen = r32(mmio, kRegGenResetCntl);
    w32(mmio, kRegGenResetCntl, gen | kSoftResetGui);
    (void)r32(mmio, kRegGenResetCntl);
    w32(mmio, kRegGenResetCntl, gen & ~kSoftResetGui);
    (void)r32(mmio, kRegGenResetCntl);
    pll_w(mmio, kPllMclkCntl, mclk);
    w32(mmio, kRegClockCntlIndex, index);
    w32(mmio, kRegGenResetCntl, gen);
    w32(mmio, kRegPm4DlWptr, 0);
    w32(mmio, kRegPm4DlRptr, 0);
    m->ring_tail = 0;
}

void cce_stop(R128Dev* m) {
    w32(m->mmio, kRegPm4MicroCntl, 0);
    w32(m->mmio, kRegPm4BufferCntl, kPm4NoUpdate); // PM4_NONPM4
}

// Bus mastering through the PCI GART, AGP cards forced to it (r128_gart_hw_setup)
void gart_setup(R128Dev& m) {
    if (m.agp_card) w32(m.mmio, kRegBmChunk0Val, r32(m.mmio, kRegBmChunk0Val) | kBmForceToPci);
    w32(m.mmio, kRegPciGartPage, m.dma_pa + m.table_off);
}

// r128_cce_resume: the ring behind the GART, the microcode, then the CCE runs free
bool cce_start(R128Dev& m) {
    const uintptr_t mmio = m.mmio;
    if (!wait_engine_idle(mmio)) reset_core(&m);
    gart_setup(m);
    w32(mmio, kRegPm4BufferOffset, m.ring_off | kAgpOffset);
    w32(mmio, kRegPm4DlWptr, 0);
    w32(mmio, kRegPm4DlRptr, 0);
    w32(mmio, kRegPm4BufferWmCntl, 16u / 4u | (8u / 4u) << 8 | (8u / 4u) << 16 | (128u / 64u) << 24);
    (void)r32(mmio, kRegPm4BufferAddr);
    w32(mmio, kRegBusCntl, r32(mmio, kRegBusCntl) & ~kBusMasterDis);
    (void)wait_engine_idle(mmio);
    w32(mmio, kRegPm4MicrocodeAddr, 0);
    for (uint32_t i = 0; i + 1u < m.ucode.size(); i += 2) {
        w32(mmio, kRegPm4MicrocodeDataH, m.ucode[i]);
        w32(mmio, kRegPm4MicrocodeDataL, m.ucode[i + 1]);
    }
    reset_core(&m);
    w32(mmio, kRegFence, static_cast<uint32_t>(m.seq));
    m.done = m.seq;
    if (!wait_engine_idle(mmio)) return false;
    w32(mmio, kRegPm4BufferCntl, kPm4Mode64 | kPm4NoUpdate | (fixed::log2_floor(kRingBytes / 8u)));
    (void)r32(mmio, kRegPm4BufferAddr);
    w32(mmio, kRegPm4MicroCntl, kPm4MicroFreerun);
    m.cce = true;
    return true;
}

void engine_reset(R128Dev* m) {
    const uintptr_t mmio = m->mmio;
    if (m->ring)
        usr::KlogLine(*m->ring).s("[r128] engine stopped: GUI_STAT ").x(r32(mmio, kRegGuiStat)).s(", PM4_STAT ").x(r32(mmio, kRegPm4Stat))
            .s(", RPTR ").x(r32(mmio, kRegPm4DlRptr)).s(" WPTR ").x(r32(mmio, kRegPm4DlWptr)).s(", fence ").x(r32(mmio, kRegFence));
    const uint32_t hung = static_cast<uint32_t>(m->done) + 1u;
    const bool had_cce = m->cce;
    if (had_cce) cce_stop(m);
    reset_core(m);
    ++m->resets;
    m->done = m->seq, m->tail = 0, m->ctx_valid = false;
    w32(mmio, kRegFence, static_cast<uint32_t>(m->seq));
    bool ok = wait_engine_idle(mmio);
    if (ok && had_cce) ok = cce_start(*m);
    if (!ok) m->cce = false;
    engine_init(m);
    if (m->ring) usr::KlogLine(*m->ring).s(ok ? "[r128] reset, the engine works again" : "[r128] the reset did not help, no more GPU work");
    if (m->base.gpu_reset) m->base.gpu_reset(&m->base, {ok, true, 0u, hung, static_cast<uint32_t>(m->seq)});
    if (!ok) m->base.hw_lost = true;
}

// Returns once batch `seq` completed; false: the engine was reset
bool wait_seq(R128Dev* m, uint64_t seq) {
    for (uint32_t spin = 0; spin < 64u; ++spin)
        if (m->done >= seq || poll(m)) return true;
    if (!m->ring) {
        for (uint32_t i = 0; i < kBlindPolls; ++i)
            if (m->done >= seq || poll(m)) return true;
        return engine_reset(m), false;
    }
    // no interrupt of the fence: it is polled, a stall is a read pointer that stops short of the end
    uint32_t seen = r32(m->mmio, kRegPm4DlRptr);
    const uint64_t start = usr::clock_us(*m->ring);
    for (uint64_t since = start;;) {
        for (uint32_t i = 0; i < 256u; ++i)
            if (m->done >= seq || poll(m)) return true;
        const uint64_t t = usr::clock_us(*m->ring);
        const uint32_t now = r32(m->mmio, kRegPm4DlRptr);
        if (now != seen) seen = now, since = t;
        else if (t - since > kStallUs) return engine_reset(m), false;
        if (t - start > kSpinUs) usr::sleep_ms(*m->ring, 1u);
    }
}

// Space for n dwords in the ring
bool ring_wait(R128Dev* m, uint32_t n) {
    for (uint32_t spin = 0; spin < kBlindPolls; ++spin) {
        if (ring_free(m) >= n) return true;
        if (spin == 64u && m->seq > m->done && !wait_seq(m, m->done + 1u)) return false;
    }
    engine_reset(m);
    return false;
}

// Sends the batch built so far: a pixel cache flush and its fence end it
void kick(R128Dev* m) {
    if (!m->tail || m->base.hw_lost) {
        m->tail = 0;
        return;
    }
    uint32_t* p = m->batch.data() + m->tail;
    *p++ = pkt0(kRegPcGuiCtlstat, 1), *p++ = kPcFlushGui;
    *p++ = pkt0(kRegFence, 1), *p++ = static_cast<uint32_t>(m->seq + 1u);
    m->tail += kTrailer;
    // the pixel cache is invalidated at the start: the texture engine read stale lines (mesa-remeber DRM)
    static constexpr uint32_t kHeader[2] = {pkt0(kRegPcGuiCtlstat, 1), kPcRiGui | kPcFlushGui};
    if (!m->cce) {
        (void)wait_fifo(m->mmio, 1);
        w32(m->mmio, kRegPcGuiCtlstat, kHeader[1]);
        replay(m);
    } else {
        if (!ring_wait(m, m->tail + 2u)) return void(m->tail = 0);
        ring_put(m, kHeader, 2);
        ring_put(m, m->batch.data(), m->tail);
        r128_mb();
        w32(m->mmio, kRegPm4DlWptr, m->ring_tail);
    }
    ++m->seq, ++m->batches, m->tail = 0;
}

// Vertex and indirect buffers in chunks of the DMA area, each reused once the batches that read it completed
bool vtx_alloc(R128Dev* m, uint32_t bytes, uint32_t& gart, uint32_t*& cpu) {
    const uint32_t size = align_to(bytes, kVbAlign);
    if (!m->cce || !size || size > kVtxChunk || m->vtx.empty()) return false;
    if (m->vtx_used + size > kVtxChunk) {
        const uint32_t next = (m->vtx_cur + 1u) % static_cast<uint32_t>(m->vtx.size());
        VtxChunk& c = m->vtx[next];
        if (c.seq > m->seq) kick(m); // the open batch reads it
        if (c.seq > m->done && !wait_seq(m, c.seq)) return false;
        m->vtx_cur = next, m->vtx_used = 0;
    }
    VtxChunk& c = m->vtx[m->vtx_cur];
    c.seq = m->seq + 1u;
    gart = c.off + m->vtx_used;
    cpu = reinterpret_cast<uint32_t*>(m->dma_va + gart);
    m->vtx_used += size;
    return true;
}

// --- Hooks of the engine ---

void hw_wait_idle(FbDev* self) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    kick(m);
    if (!wait_seq(m, m->seq) || m->base.hw_lost) return;
    if (!m->cce && !wait_engine_idle(m->mmio)) engine_reset(m);
}

void hw_flush(FbDev* self) { kick(reinterpret_cast<R128Dev*>(self)); }

uint64_t hw_fence(FbDev* self) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    kick(m);
    return m->seq;
}

bool hw_fence_passed(FbDev* self, uint64_t token) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    return m->done >= token || poll(m) || m->done >= token;
}

// The CCE stops reading system memory
void hw_stop(FbDev* self) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    if (!m->base.hw_lost) hw_wait_idle(self);
    if (m->cce) cce_stop(m), m->cce = false, reset_core(m), engine_init(m);
    w32(m->mmio, kRegBusCntl, r32(m->mmio, kRegBusCntl) | kBusMasterDis);
}

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const auto* m = reinterpret_cast<const R128Dev*>(self);
    auto put = [&](const char* s) {
        while (*s) (void)out.push(*s++);
    };
    auto num = [&](uint64_t v) {
        char b[24];
        uint32_t n = 0;
        do b[n++] = static_cast<char>('0' + v % 10u), v /= 10u;
        while (v);
        while (n) (void)out.push(b[--n]);
    };
    put(m->cce ? " commands=cce batches=" : " commands=mmio batches="), num(m->batches);
    put(" resets="), num(m->resets);
    put(m->tile_color ? " tiles=depth,color" : m->tile_depth ? " tiles=depth" : " tiles=none");
    if (m->panel) put(" display=panel(boot)");
}

// Bytes through the aperture in its swap unit
void vram_bytes(R128Dev* m, uint32_t at, uint8_t* data, uint32_t n, bool write) {
    const uint32_t bpp = m->base.bpp, unit = abi::is_big_endian() ? (bpp == 32u ? 4u : bpp == 16u ? 2u : 0u) : 0u;
    aperture_bytes(reinterpret_cast<volatile uint8_t*>(m->base.pixels), unit, at, data, n, write);
    r128_mb();
}

// --- Probe ---

// Families of xf86-video-r128 r128_probe.h: Mobility M3/M4 with a panel and CRTC2, Pro with a flat panel port
const char* identify(R128Dev& m, uint16_t dev) {
    const uint8_t hi = static_cast<uint8_t>(dev >> 8);
    switch (dev) {
    case 0x4c45: case 0x4c46: case 0x4d46: case 0x4d4c:
        m.chip = Chip::kMobility, m.crtc2 = true;
        return "ati-rage128-mobility";
    case 0x5245: case 0x5246: case 0x5247: case 0x524b: case 0x524c: case 0x5345: case 0x5346: case 0x5347:
    case 0x5348: case 0x534b: case 0x534c: case 0x534d: case 0x534e:
        m.chip = Chip::kPlain;
        return hi == 0x52 ? "ati-rage128" : "ati-rage128-4x";
    default:
        m.chip = Chip::kPro;
        return dev >= 0x5446 && dev <= 0x5455 ? "ati-rage128-pro-ultra" : "ati-rage128-pro";
    }
}

// One block below 4 GB: the GART table on a 32 KB boundary, a dummy page, the ring and its mirror, vertex chunks
bool dma_layout(R128Dev& m) {
    const uint32_t bytes = m.dma_bytes;
    m.table_off = static_cast<uint32_t>(align_to(m.dma_pa, kGartTableBytes) - m.dma_pa);
    m.dummy_off = m.table_off + kGartTableBytes;
    m.ring_off = align_to(m.dummy_off + 4096u, 4096u);
    uint32_t off = align_to(m.ring_off + kRingBytes + kRingShadow * 4u, 4096u);
    // the area before the table, if it is large enough, takes chunks as well
    m.vtx.clear();
    for (uint32_t at = 0; at + kVtxChunk <= m.table_off; at += kVtxChunk)
        if (!m.vtx.push(VtxChunk{at, 0})) return false;
    for (; off + kVtxChunk <= bytes; off += kVtxChunk)
        if (!m.vtx.push(VtxChunk{off, 0})) return false;
    if (m.ring_off + kRingBytes + kRingShadow * 4u > bytes || m.vtx.size() < 2u) return false;
    m.vtx_cur = static_cast<uint32_t>(m.vtx.size()) - 1u, m.vtx_used = kVtxChunk; // the first allocation moves to chunk 0
    // the block at GART address 0, the rest of the window on the dummy page
    auto* table = reinterpret_cast<uint32_t*>(m.dma_va + m.table_off);
    for (uint32_t i = 0; i < kGartEntries; ++i)
        table[i] = abi::cpu_to_le32(i < bytes / 4096u ? m.dma_pa + i * 4096u : m.dma_pa + m.dummy_off);
    __builtin_memset(reinterpret_cast<void*>(m.dma_va + m.dummy_off), 0, 4096);
    return true;
}

bool dma_init(R128Dev& m, abi::IoRing& ring) {
    const uint32_t bytes = abi::kDmaAllocMaxPages * 4096u;
    uint64_t pa = 0, va = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, 0, 160);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa), q.aux[1] = reinterpret_cast<uintptr_t>(&va), q.aux[2] = 0x100000000ULL;
    if (usr::ring_call(ring, q) != 0 || !pa || !va || pa + bytes > 0x100000000ULL) return false;
    m.dma_va = static_cast<uintptr_t>(va), m.dma_pa = static_cast<uint32_t>(pa), m.dma_bytes = bytes;
    return dma_layout(m);
}

// r128/r128_cce.bin: 256 words, each as big-endian high and low halves
bool load_ucode(R128Dev& m, abi::IoRing& ring) {
    fw::Reader rd(ring);
    uint8_t* img = nullptr;
    size_t len = 0;
    if (!rd.load("r128/r128_cce.bin", &img, &len, kUcodeWords * 8u, kUcodeWords * 8u)) return false;
    bool ok = len == kUcodeWords * 8u && m.ucode.resize(kUcodeWords * 2u);
    for (uint32_t i = 0; ok && i < kUcodeWords * 2u; ++i) m.ucode[i] = abi::rd_be32(img + i * 4u);
    usr::free(img);
    return ok;
}

bool batch_init(R128Dev& m) {
    m.tail = 0;
    return m.batch.resize(kBatchDwords);
}

void init_hooks(R128Dev& m) {
    FbDev& b = m.base;
    b.hw_present = b.hw_2d_accel = b.hw_cursor = true;
    b.hw_3d_accel = m.cce;
    b.depths = kDepth8 | kDepth15 | kDepth16 | kDepth24 | kDepth32;
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
    b.hw_set_mode = hw_set_mode, b.hw_set_scanout = hw_set_scanout;
    b.hw_wait_idle = hw_wait_idle, b.hw_flush = hw_flush, b.hw_stop = hw_stop;
    b.hw_fence = hw_fence, b.hw_fence_passed = hw_fence_passed, b.hw_status = hw_status;
    b.hw_cursor_set = hw_cursor_set, b.hw_cursor_move = hw_cursor_move;
    if (m.tile_color) b.target_row_align = kTileLines, init_color_tiles(b); // tiled buffers take whole tile rows
    if (m.cce) init_pipe(b);
}

} // namespace fb::r128

namespace fb {
using namespace r128;

FbDev* probe_ati_rage128_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t lin = abi::pci_bar_va(pinfo, 0), regs = abi::pci_bar_va(pinfo, 2);
    if (!lin || !regs || pinfo.bar[2].map_size < 16384u) return nullptr;
    R128Dev& m = g_r128;
    m = R128Dev{};
    m.ring = &ring, m.device_id = pinfo.device, m.mmio = regs;
    m.bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    m.base.name = identify(m, pinfo.device);
    m.agp_card = usr::pci_find_cap(ring, m.bdf, abi::kPciCapIdAgp) != 0; // r128_drv.c
    m.mem_cntl = r32(m.mmio, kRegMemCntl);
    size_t vram = r32(m.mmio, kRegConfigMemsize) & 0x0fffffffu;
    if (vram > pinfo.bar[0].map_size) vram = pinfo.bar[0].map_size;
    if (vram < (4u << 20)) return nullptr;
    m.base.pixels = reinterpret_cast<volatile uint32_t*>(lin);
    m.base.vram_bytes = vram - kCursorBytes; // the cursor image above
    m.cursor_off = static_cast<uint32_t>(m.base.vram_bytes);
    usr::KlogLine(ring).s("[r128] ").s(m.base.name).s(" [1002:").x(pinfo.device).s("], video memory ").u(static_cast<uint32_t>(vram >> 10)).s(" KiB");

    if (!batch_init(m)) return nullptr;
    if (!dma_init(m, ring)) usr::KlogLine(ring).s("[r128] no bus master memory: 2D by MMIO, no 3D");
    else if (!load_ucode(m, ring)) usr::KlogLine(ring).s("[r128] r128/r128_cce.bin not found: 2D by MMIO, no 3D");
    else if (!cce_start(m)) usr::KlogLine(ring).s("[r128] the CCE did not start: 2D by MMIO, no 3D"), cce_stop(&m), reset_core(&m);
    clocks_init(&m);
    engine_init(&m);
    init_hooks(m);
    if (read_edid(&m)) m.base.edid_data = m.edid.data(), m.base.edid_len = m.edid.size();
    if (adopt_boot_mode(&m)) return &m.base;
    if (m.panel) usr::KlogLine(ring).s("[r128] the panel timing is unknown without a boot mode, trying the CRT path");
    m.panel = false;
    // the largest depth whose front, back and depth buffer fit, in tile rows
    static constexpr uint32_t kFirstDepths[2] = {32, 16};
    uint32_t w = 1024, h = 768;
    modes::ModeTiming t;
    if (m.edid_info.valid && modes::mode_preferred(m.edid_info, m.clk.vco_max, t)) w = t.hdisplay, h = t.vdisplay;
    for (;;) {
        for (const uint32_t depth : kFirstDepths) {
            const uint64_t frame = uint64_t{align_to(w, kTilePx)} * align_to(h, kTileLines);
            if (frame * (3u * depth / 8u) <= m.base.vram_bytes && hw_set_mode(&m.base, w, h, depth)) return &m.base;
        }
        if (w <= 640u) break;
        w = w > 1024u ? 1024u : w > 800u ? 800u : 640u, h = w * 3u / 4u;
    }
    if (!hw_set_mode(&m.base, 640, 480, 16)) return nullptr;
    return &m.base;
}

} // namespace fb
