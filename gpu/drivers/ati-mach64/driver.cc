// ati-mach64: probe, command stream, bus mastering and engine control
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/ati-mach64/mach64_internal.h"
#include "common/klog.h"

namespace fb::mach64 {

Mach64Dev g_mach64{};

// --- Command stream ---

uint32_t* emit_begin(Mach64Dev* m, uint32_t dwords) {
    if (m->tail + dwords > m->cap) kick(m);
    return m->cmd + m->tail;
}

void emit(Mach64Dev* m, uint32_t reg, uint32_t v) {
    uint32_t* p = emit_begin(m, 2);
    p[0] = abi::cpu_to_le32(dmareg(reg)), p[1] = abi::cpu_to_le32(v);
    m->tail += 2;
}

// Header of n consecutive registers; the caller stores the n values little-endian
uint32_t* emit_regs(Mach64Dev* m, uint32_t reg, uint32_t n) {
    uint32_t* p = emit_begin(m, n + 1);
    p[0] = abi::cpu_to_le32(dmareg(reg) | (n - 1u) << 16);
    m->tail += n + 1;
    return p + 1;
}

// The command FIFO has 16 entries, each pending one sets a bit of FIFO_STAT
void wait_fifo(uintptr_t mmio, uint32_t entries) {
    for (uint32_t i = 0; i < kBlindPolls; ++i)
        if ((r32(mmio, kRegFifoStat) & kFifoSlots) <= (0x8000u >> entries)) return;
}

bool wait_engine_idle(uintptr_t mmio) {
    wait_fifo(mmio, 16);
    for (uint32_t i = 0; i < kBlindPolls; ++i)
        if (!(r32(mmio, kRegGuiStat) & kGuiActive)) return true;
    return false;
}

// Without bus mastering: the stream as register writes
void replay(Mach64Dev* m) {
    for (uint32_t i = 0; i < m->tail;) {
        const uint32_t h = abi::le32_to_cpu(m->cmd[i++]);
        uint32_t reg = dma_reg_of(h & 0xffffu), n = (h >> 16) + 1u;
        while (n) {
            const uint32_t part = n < 16u ? n : 16u;
            wait_fifo(m->mmio, part);
            for (uint32_t k = 0; k < part; ++k, reg += 4) w32(m->mmio, reg, abi::le32_to_cpu(m->cmd[i++]));
            n -= part;
        }
    }
}

// Bus mastering, lost by an engine reset
void dma_setup(Mach64Dev* m) {
    if (!wait_engine_idle(m->mmio)) return;
    const uint32_t gui = r32(m->mmio, kRegGuiCntl);
    if ((gui & kCmdFifoMask) != kCmdFifo128) { // the depth only changes while it is empty
        w32(m->mmio, kRegGuiCntl, (gui & ~kCmdFifoMask) | kCmdFifo128);
        (void)wait_engine_idle(m->mmio);
    }
    w32(m->mmio, kRegBusCntl, (r32(m->mmio, kRegBusCntl) & ~kBusMasterDis) | kBusExtRegEn);
    m->setup_dirty = false;
}

// The running batch reached its end of list and drained: GUI_STAT first, BM_GUI_TABLE points past the descriptor
bool batch_done(Mach64Dev* m) {
    if (r32(m->mmio, kRegGuiStat) & kGuiActive) return false;
    if ((r32(m->mmio, kRegBmGuiTable) & ~0xfu) != m->running_end) return false;
    return !(r32(m->mmio, kRegFifoStat) & kFifoSlots);
}

// Which batches completed; true if all did
bool poll(Mach64Dev* m) {
    if (m->done == m->seq) return true;
    if (m->dma ? m->running && batch_done(m) : !(r32(m->mmio, kRegGuiStat) & kGuiActive)) m->done = m->seq, m->running = 0;
    return m->done == m->seq;
}

void engine_reset(Mach64Dev* m) {
    const uintptr_t mmio = m->mmio;
    if (m->ring)
        usr::KlogLine(*m->ring).s("[mach64] engine stopped: GUI_STAT ").x(r32(mmio, kRegGuiStat)).s(", BM_GUI_TABLE ")
            .x(r32(mmio, kRegBmGuiTable)).s(" of ").x(m->running_end).s(", FIFO_STAT ").x(r32(mmio, kRegFifoStat));
    const uint32_t hung = static_cast<uint32_t>(m->done) + 1u;
    w32(mmio, kRegBusCntl, r32(mmio, kRegBusCntl) | kBusMasterDis);
    const uint32_t gen = r32(mmio, kRegGenTestCntl);
    w32(mmio, kRegGenTestCntl, gen & ~kGuiEngineEnable);
    w32(mmio, kRegGenTestCntl, gen | kGuiEngineEnable);
    w32(mmio, kRegBusCntl, r32(mmio, kRegBusCntl) | kBusFifoErrAck | kBusHostErrAck);
    w32(mmio, kRegSrcCntl, 0);
    ++m->resets;
    m->done = m->seq, m->running = 0, m->tail = 0, m->setup_dirty = true, m->ctx_valid = false;
    engine_init(m);
    const bool ok = wait_engine_idle(mmio);
    if (m->ring) usr::KlogLine(*m->ring).s(ok ? "[mach64] reset, the engine works again" : "[mach64] the reset did not help, no more GPU work");
    if (m->base.gpu_reset) m->base.gpu_reset(&m->base, {ok, true, 0u, hung, static_cast<uint32_t>(m->seq)});
    if (!ok) m->base.hw_lost = true, m->dma = false;
}

// Returns once batch `seq` completed; false: the engine was reset
bool wait_seq(Mach64Dev* m, uint64_t seq) {
    for (uint32_t spin = 0; spin < 64u; ++spin)
        if (m->done >= seq || poll(m)) return true;
    if (!m->ring) {
        for (uint32_t i = 0; i < kBlindPolls; ++i)
            if (m->done >= seq || poll(m)) return true;
        return engine_reset(m), false;
    }
    // BUSMASTER_EOL_INT never fires for GUI master tables: completion is polled
    uint32_t seen = r32(m->mmio, kRegBmGuiTable);
    const uint64_t start = usr::clock_us(*m->ring);
    for (uint64_t since = start;;) {
        for (uint32_t i = 0; i < 256u; ++i)
            if (m->done >= seq || poll(m)) return true;
        const uint64_t t = usr::clock_us(*m->ring);
        const uint32_t now = r32(m->mmio, kRegBmGuiTable);
        if (now != seen) seen = now, since = t;
        else if (t - since > kStallUs) return engine_reset(m), false;
        if (t - start > kSpinUs) usr::sleep_ms(*m->ring, 1u);
    }
}

// Sends the stream built so far as one batch
void kick(Mach64Dev* m) {
    if (!m->tail || m->base.hw_lost) {
        m->tail = 0;
        return;
    }
    if (!m->dma) {
        replay(m);
        ++m->seq, ++m->batches, m->tail = 0;
        return;
    }
    // one batch runs at a time: its descriptors end the list, a new one cannot be appended
    if (m->running && !wait_seq(m, m->running)) return;
    if (m->setup_dirty) dma_setup(m);
    Slot& s = m->slots[m->build];
    const uint32_t bytes = m->tail * 4u, n = (bytes + kDescChunk - 1u) / kDescChunk;
    auto* desc = reinterpret_cast<uint32_t*>(m->dma_va + m->table_off) + s.first * 4u;
    for (uint32_t i = 0; i < n; ++i, desc += 4) {
        const uint32_t part = bytes - i * kDescChunk < kDescChunk ? bytes - i * kDescChunk : kDescChunk;
        desc[0] = abi::cpu_to_le32(kApertureRegs + kRegBmAddr);
        desc[1] = abi::cpu_to_le32(m->dma_pa + s.off + i * kDescChunk);
        desc[2] = abi::cpu_to_le32(part | kDescHoldOffset | (i == n - 1u ? kDescEol : 0u));
        desc[3] = 0;
    }
    const uint32_t table_pa = m->dma_pa + m->table_off;
    m->running_end = table_pa + ((s.first + n) % kTableEntries) * kDescBytes;
    m64_mb();
    w32(m->mmio, kRegBmGuiTableCmd, table_pa + s.first * kDescBytes); // CIRCULAR_BUF_SIZE_16KB = 0
    w32(m->mmio, kRegSrcCntl, kSrcBmEnable | kSrcBmSync | kSrcBmSysToReg);
    w32(m->mmio, kRegDstHeightWidth, 0); // starts the transfer
    s.seq = m->running = ++m->seq, ++m->batches;
    m->build = (m->build + 1u) % m->slots.size();
    m->cmd = reinterpret_cast<uint32_t*>(m->dma_va + m->slots[m->build].off), m->tail = 0;
}

// --- Hooks of the engine ---

void hw_wait_idle(FbDev* self) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    kick(m);
    if (!wait_seq(m, m->seq) || m->base.hw_lost) return;
    if (!wait_engine_idle(m->mmio)) return engine_reset(m);
    // the read-back cache keeps old pixels for the CPU otherwise
    w32(m->mmio, kRegMemBufCntl, r32(m->mmio, kRegMemBufCntl) | kInvalidateRbCache);
}

void hw_flush(FbDev* self) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    if (m->tail && (!m->running || poll(m))) kick(m);
}

uint64_t hw_fence(FbDev* self) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    kick(m);
    return m->seq;
}

bool hw_fence_passed(FbDev* self, uint64_t token) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    return m->done >= token || poll(m) || m->done >= token;
}

void hw_stop(FbDev* self) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    if (!m->base.hw_lost) hw_wait_idle(self);
    w32(m->mmio, kRegSrcCntl, 0);
    w32(m->mmio, kRegBusCntl, r32(m->mmio, kRegBusCntl) | kBusMasterDis);
}

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const auto* m = reinterpret_cast<const Mach64Dev*>(self);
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
    put(m->dma ? " commands=busmaster batches=" : " commands=mmio batches="), num(m->batches);
    put(" resets="), num(m->resets);
    if (m->panel) put(" display=panel(boot)");
}

// Bytes through the aperture in its swap unit
void vram_bytes(Mach64Dev* m, uint32_t at, uint8_t* data, uint32_t n, bool write) {
    auto* base = reinterpret_cast<volatile uint8_t*>(m->base.pixels);
    if (!m->aper_swap) {
        for (uint32_t i = 0; i < n; ++i) {
            if (write) base[at + i] = data[i];
            else data[i] = base[at + i];
        }
        return;
    }
    const uint32_t u = m->aper_swap;
    while (n) {
        const uint32_t k = at & (u - 1u), part = n < u - k ? n : u - k;
        uint8_t b[4] = {};
        auto* p = base + (at - k);
        if (u == 4u) {
            volatile uint32_t& w = *reinterpret_cast<volatile uint32_t*>(p);
            if (!write || part < 4u) abi::wr_le32(b, w);
            __builtin_memcpy(write ? b + k : data, write ? data : b + k, part);
            if (write) w = abi::rd_le32(b);
        } else {
            volatile uint16_t& w = *reinterpret_cast<volatile uint16_t*>(p);
            if (!write || part < 2u) abi::wr_le16(b, w);
            __builtin_memcpy(write ? b + k : data, write ? data : b + k, part);
            if (write) w = abi::rd_le16(b);
        }
        at += part, data += part, n -= part;
    }
    m64_mb();
}

// --- Probe ---

// Clock limits by PCI ID (atyfb aty_chips[]): Rage Pro, LT Pro, XL/XC, Mobility
void identify(Mach64Dev& m, uint16_t dev) {
    struct Id {
        uint16_t dev;
        Chip chip;
        ClockLimits lim;
        const char* name;
    };
    static constexpr Id kIds[] = {
        {0x4742, Chip::kRagePro, {230, 100, 100}, "ati-mach64-rage-pro"},  {0x4744, Chip::kRagePro, {230, 100, 100}, "ati-mach64-rage-pro"},
        {0x4749, Chip::kRagePro, {230, 100, 100}, "ati-mach64-rage-pro"},  {0x4750, Chip::kRagePro, {230, 100, 100}, "ati-mach64-rage-pro"},
        {0x4751, Chip::kRagePro, {230, 100, 100}, "ati-mach64-rage-pro"},  {0x4c42, Chip::kRageLtPro, {236, 75, 100}, "ati-mach64-rage-lt-pro"},
        {0x4c44, Chip::kRageLtPro, {230, 100, 100}, "ati-mach64-rage-lt-pro"}, {0x4c49, Chip::kRageLtPro, {230, 100, 100}, "ati-mach64-rage-lt-pro"},
        {0x4c50, Chip::kRageLtPro, {230, 100, 100}, "ati-mach64-rage-lt-pro"}, {0x4c51, Chip::kRageLtPro, {230, 100, 100}, "ati-mach64-rage-lt-pro"},
        {0x474d, Chip::kRageXl, {230, 83, 63}, "ati-mach64-rage-xl"},      {0x474e, Chip::kRageXl, {230, 83, 63}, "ati-mach64-rage-xc"},
        {0x474f, Chip::kRageXl, {230, 83, 63}, "ati-mach64-rage-xl"},      {0x4752, Chip::kRageXl, {230, 83, 63}, "ati-mach64-rage-xl"},
        {0x4753, Chip::kRageXl, {230, 83, 63}, "ati-mach64-rage-xc"},      {0x474c, Chip::kRageXl, {230, 83, 63}, "ati-mach64-rage-xc"},
        {0x4c4d, Chip::kRageMobility, {230, 83, 125}, "ati-mach64-rage-mobility"}, {0x4c4e, Chip::kRageMobility, {230, 83, 125}, "ati-mach64-rage-mobility"},
        {0x4c52, Chip::kRageMobility, {230, 83, 125}, "ati-mach64-rage-mobility"}, {0x4c53, Chip::kRageMobility, {230, 83, 125}, "ati-mach64-rage-mobility"},
    };
    for (const Id& i : kIds)
        if (i.dev == dev) {
            m.chip = i.chip, m.limits = i.lim, m.base.name = i.name;
            return;
        }
    m.base.name = "ati-mach64";
}

// MEM_SIZE of the GTB-DSP chips (atyfb); the Rage Pro GI reports 4 MB more in CNFG_STAT1
size_t vram_size(const Mach64Dev& m) {
    static constexpr uint8_t kHalfMb[16] = {1, 2, 0, 4, 0, 0, 0, 8, 0, 12, 0, 16, 0, 0, 0, 0};
    size_t s = size_t{kHalfMb[m.mem_cntl & kMemSizeMask] ? kHalfMb[m.mem_cntl & kMemSizeMask] : 1u} << 19;
    if (m.device_id == 0x4749 && (r32(m.mmio, kRegCnfgStat1) & (1u << 30))) s += 4u << 20;
    return s;
}

// One contiguous block: the descriptor table on a 16 KB boundary, batch slots of 32 KB around it
bool dma_init(Mach64Dev& m, abi::IoRing& ring) {
    const uint32_t bytes = abi::kDmaAllocMaxPages * 4096u;
    uint64_t pa = 0, va = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, 0, 160);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa), q.aux[1] = reinterpret_cast<uintptr_t>(&va), q.aux[2] = 0x100000000ULL;
    if (usr::ring_call(ring, q) != 0 || !pa || !va || pa + bytes > 0x100000000ULL) return false;
    m.dma_va = static_cast<uintptr_t>(va), m.dma_pa = static_cast<uint32_t>(pa), m.dma_bytes = bytes;
    return dma_layout(m);
}

bool dma_layout(Mach64Dev& m) {
    const uint32_t bytes = m.dma_bytes;
    m.table_off = static_cast<uint32_t>(align_to(m.dma_pa, kTableBytes) - m.dma_pa);
    m.slots.clear();
    for (uint32_t off = 0; off + kSlotBytes <= bytes && m.slots.size() < kTableEntries / kSlotDescs;) {
        if (off < m.table_off + kTableBytes && off + kSlotBytes > m.table_off) {
            off = m.table_off + kTableBytes;
            continue;
        }
        const Slot s{off, static_cast<uint32_t>(m.slots.size()) * kSlotDescs, 0};
        if (!m.slots.push(s)) return false;
        off += kSlotBytes;
    }
    if (m.slots.size() < 2u) return false;
    m.cmd = reinterpret_cast<uint32_t*>(m.dma_va + m.slots[0].off), m.cap = kSlotBytes / 4u, m.build = 0, m.dma = true;
    return true;
}

void init_hooks(Mach64Dev& m) {
    FbDev& b = m.base;
    b.hw_present = b.hw_2d_accel = b.hw_3d_accel = b.hw_cursor = true;
    b.depths = kDepth8 | kDepth15 | kDepth16 | kDepth24 | kDepth32;
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area, b.hw_clear_z16 = hw_clear_z16;
    b.hw_set_mode = hw_set_mode, b.hw_set_scanout = hw_set_scanout;
    b.hw_wait_idle = hw_wait_idle, b.hw_flush = hw_flush, b.hw_stop = hw_stop;
    b.hw_fence = hw_fence, b.hw_fence_passed = hw_fence_passed, b.hw_status = hw_status;
    b.hw_cursor_set = hw_cursor_set, b.hw_cursor_move = hw_cursor_move;
    init_pipe(b);
}

bool mmio_stream_init(Mach64Dev& m) {
    if (!m.mmio_buf.resize(kSlotBytes / 4u)) return false;
    m.cmd = m.mmio_buf.data(), m.cap = static_cast<uint32_t>(m.mmio_buf.size()), m.dma = false;
    return true;
}

} // namespace fb::mach64

namespace fb {
using namespace mach64;

FbDev* probe_ati_mach64_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t lin = abi::pci_bar_va(pinfo, 0);
    if (!lin) return nullptr;
    Mach64Dev& m = g_mach64;
    m = Mach64Dev{};
    m.ring = &ring, m.device_id = pinfo.device, m.rev = pinfo.rev, m.irq = pinfo.irq;
    m.bdf = static_cast<uint32_t>(pinfo.bus) << 8 | static_cast<uint32_t>(pinfo.slot) << 3 | pinfo.func;
    identify(m, pinfo.device);
    // the auxiliary register aperture of the GT-Pro family, else the tail of the 8 MB lower aperture
    if (abi::pci_bar_va(pinfo, 2) && pinfo.bar[2].map_size >= 4096u) m.mmio = abi::pci_bar_va(pinfo, 2);
    else if (pinfo.bar[0].map_size >= 8u << 20) m.mmio = lin + kApertureRegs;
    else return nullptr;
    w32(m.mmio, kRegBusCntl, r32(m.mmio, kRegBusCntl) | kBusExtRegEn); // the bus master registers in block 1
    m.mem_cntl = r32(m.mmio, kRegMemCntl), m.ram_type = r32(m.mmio, kRegCnfgStat0) & 7u;
    size_t vram = vram_size(m);
    if (vram > pinfo.bar[0].map_size) vram = pinfo.bar[0].map_size;
    if (vram > kVramLimit) vram = kVramLimit;
    if (vram < (2u << 20)) return nullptr;
    // big-endian hosts take the upper aperture at 8 MB, which swaps per pixel size; the lower one stays as it is
    uintptr_t pixels = lin;
    if (abi::is_big_endian()) {
        if (pinfo.bar[0].map_size < 16u << 20) return nullptr;
        pixels = lin + (8u << 20);
    }
    m.base.pixels = reinterpret_cast<volatile uint32_t*>(pixels);
    m.base.vram_bytes = vram - 4096u; // the cursor image above
    m.panel = m.chip == Chip::kRageLtPro || m.chip == Chip::kRageMobility;
    usr::KlogLine(ring).s("[mach64] ").s(m.base.name).s(" [1002:").x(pinfo.device).s("], video memory ").u(static_cast<uint32_t>(vram >> 10)).s(" KiB");

    if (!dma_init(m, ring)) {
        usr::KlogLine(ring).s("[mach64] no bus master memory, commands by MMIO");
        if (!mmio_stream_init(m)) return nullptr;
    }
    clocks_init(&m);
    engine_init(&m);

    init_hooks(m);
    m.cursor_off = static_cast<uint32_t>(m.base.vram_bytes);
    if (read_edid(&m)) m.base.edid_data = m.edid.data(), m.base.edid_len = m.edid.size();
    if (adopt_boot_mode(&m)) return &m.base;
    if (m.panel) usr::KlogLine(ring).s("[mach64] the panel timing is unknown without a boot mode, trying the CRT path");
    m.panel = false;
    // the largest depth whose front, back and 16-bit depth buffer fit (mesa-remeber: a 4 MB Rage Pro runs 16 bpp)
    static constexpr uint32_t kFirstDepths[2] = {32, 16};
    uint32_t w = 1024, h = 768;
    modes::ModeTiming t;
    if (m.edid_info.valid && modes::mode_preferred(m.edid_info, m.limits.pll * 1000u, t)) w = t.hdisplay, h = t.vdisplay;
    for (;;) {
        for (const uint32_t depth : kFirstDepths) {
            const uint64_t frame = uint64_t{(w + 7u) & ~7u} * h;
            if (frame * (2u * depth / 8u + 2u) <= m.base.vram_bytes && hw_set_mode(&m.base, w, h, depth)) return &m.base;
        }
        if (w <= 640u) break;
        w = w > 1024u ? 1024u : w > 800u ? 800u : 640u, h = w * 3u / 4u;
    }
    if (!hw_set_mode(&m.base, 640, 480, 16)) return nullptr;
    return &m.base;
}

} // namespace fb
