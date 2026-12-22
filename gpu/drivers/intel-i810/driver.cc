// intel-i810: probe, GTT and system memory, the LP ring, fences and engine control
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/lru_cache.h"
#include "drivers/intel-i810/i810_internal.h"

namespace fb::i810 {

I810Dev g_i810{};
gpu::RangeHeap g_sys_heap; // GTT space behind the pool, inside the aperture

namespace {

volatile uint32_t* ring_cpu(I810Dev* d) {
    return reinterpret_cast<volatile uint32_t*>(reinterpret_cast<volatile uint8_t*>(d->base.pixels) + d->ring_off);
}
uint32_t ring_head(I810Dev* d) { return r32(d->mmio, kRegLpHead) & kHeadMask & (kRingBytes - 1u); }
uint32_t hws_seq(const I810Dev* d) { return abi::le32_to_cpu(reinterpret_cast<volatile const uint32_t*>(d->hws_cpu)[kHwsSeq]); }

void advance(I810Dev* d) {
    if (d->tail & 7u) ring_put(d, kMiNoop);
    i810_mb();
    w32(d->mmio, kRegLpTail, d->tail);
}

uint64_t now_us(I810Dev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

} // namespace

// --- LP ring ---

void ring_put(I810Dev* d, uint32_t v) {
    ring_cpu(d)[d->tail / 4u] = abi::cpu_to_le32(v);
    d->tail = (d->tail + 4u) & (kRingBytes - 1u);
}

// Room for dwords and the padding of the next advance; the engine runs what was written while it waits
bool ring_begin(I810Dev* d, uint32_t dwords) {
    if (!d->ring_on || d->base.hw_lost) return false;
    const uint32_t need = dwords * 4u + 8u;
    auto room = [&] { return (ring_head(d) - d->tail - 8u) & (kRingBytes - 1u); };
    if (room() >= need) return true;
    advance(d);
    uint32_t seen = ring_head(d);
    uint64_t since = now_us(d);
    for (uint32_t polls = 0;; ++polls) {
        if (room() >= need) return true;
        const uint32_t h = ring_head(d);
        if (h != seen) seen = h, since = now_us(d), polls = 0;
        else if (d->ring ? now_us(d) - since > kStallUs : polls > kBlindPolls) break;
        if (d->ring && polls > 256u) usr::sleep_ms(*d->ring, 1u);
    }
    engine_reset(d);
    return false;
}

// MI_FLUSH between the blitter and the 3D engine (i810_use_engine)
void use_engine(I810Dev* d, I810Dev::Engine e) {
    if (d->engine != I810Dev::Engine::kNone && d->engine != e && ring_begin(d, 2)) ring_put(d, kMiFlush), ring_put(d, kMiNoop);
    d->engine = e;
}

// Ends the work so far: flush, the sequence number into the status page (i810_ring_emit_seq)
uint64_t emit_seq(I810Dev* d) {
    if (!ring_begin(d, 6)) return d->seq;
    const uint64_t s = d->seq + 1u;
    ring_put(d, kMiFlush), ring_put(d, kMiStoreDwordIdx), ring_put(d, kHwsSeq * 4u), ring_put(d, static_cast<uint32_t>(s));
    ring_put(d, kMiNoop), ring_put(d, kMiNoop);
    advance(d);
    d->seq = s, ++d->batches;
    d->engine = I810Dev::Engine::kNone, d->maps_reset = false;
    return s;
}

bool poll(I810Dev* d) {
    if (d->done == d->seq) return true;
    const uint32_t behind = static_cast<uint32_t>(d->seq) - hws_seq(d);
    if (behind <= d->seq - d->done) d->done = d->seq - behind;
    return d->done == d->seq;
}

// Returns once seq passed; false: the engine stopped and was reset
bool wait_seq(I810Dev* d, uint64_t seq) {
    if (seq > d->seq) seq = d->seq;
    for (uint32_t i = 0; i < 64u; ++i)
        if (d->done >= seq || (poll(d), d->done >= seq)) return true;
    uint32_t seen = ring_head(d);
    const uint64_t start = now_us(d);
    uint64_t since = start;
    for (uint32_t polls = 0;; ++polls) {
        poll(d);
        if (d->done >= seq) return true;
        const uint32_t h = ring_head(d);
        if (h != seen) seen = h, since = now_us(d), polls = 0;
        else if (d->ring ? now_us(d) - since > kStallUs : polls > kBlindPolls) break;
        if (d->ring && now_us(d) - start > kSpinUs) usr::sleep_ms(*d->ring, 1u);
    }
    engine_reset(d);
    return false;
}

// Same sequence as the X driver: disable, head and tail to 0, start, length with valid
void ring_start(I810Dev* d) {
    const uintptr_t mmio = d->mmio;
    w32(mmio, kRegHwsPga, static_cast<uint32_t>(d->hws_pa));
    w32(mmio, kRegLpCtl, r32(mmio, kRegLpCtl) & ~kRingValid);
    w32(mmio, kRegLpTail, 0), w32(mmio, kRegLpHead, 0);
    w32(mmio, kRegLpStart, (r32(mmio, kRegLpStart) & ~kStartMask) | d->ring_off);
    w32(mmio, kRegLpCtl, (r32(mmio, kRegLpCtl) & ~(0x001ff000u | 6u | kRingValid)) | (kRingBytes - kPage) | kRingValid);
    d->tail = 0, d->ring_on = true, d->engine = I810Dev::Engine::kNone, d->maps_reset = false, d->ctx_valid = false;
    reinterpret_cast<volatile uint32_t*>(d->hws_cpu)[kHwsSeq] = abi::cpu_to_le32(static_cast<uint32_t>(d->seq));
    d->done = d->seq;
}

// No engine reset is known: stop the ring and start it again (i810_engine_reset)
void engine_reset(I810Dev* d) {
    const uintptr_t mmio = d->mmio;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[i810] engine lockup: head ").x(r32(mmio, kRegLpHead)).s(" tail ").x(r32(mmio, kRegLpTail))
            .s(" ipeir ").x(r32(mmio, kRegIpeir)).s(" ipehr ").x(r32(mmio, kRegIpehr)).s(" instdone ").x(r32(mmio, kRegInstDone))
            .s(" esr ").x(r16(mmio, kRegEsr));
    const uint32_t hung = static_cast<uint32_t>(d->done) + 1u;
    w32(mmio, kRegLpCtl, r32(mmio, kRegLpCtl) & ~kRingValid);
    ++d->resets;
    d->done = d->seq;
    for (Fence& f : d->fence) f.used = 0;
    ring_start(d);
    bool ok = false;
    if (ring_begin(d, 2)) {
        ring_put(d, kMiNoop), ring_put(d, kMiNoop);
        const uint64_t s = emit_seq(d);
        for (uint32_t i = 0; i < kBlindPolls / 16u && !ok; ++i) (void)ring_head(d), ok = (poll(d), d->done >= s);
    }
    if (d->ring) usr::KlogLine(*d->ring).s(ok ? "[i810] ring restarted, the engine works again" : "[i810] the engine does not run, no more GPU work");
    if (d->base.gpu_reset) d->base.gpu_reset(&d->base, {ok, true, 0u, hung, static_cast<uint32_t>(d->seq)});
    if (!ok) d->base.hw_lost = true, d->ring_on = false, d->done = d->seq;
}

// --- Hooks of the engine ---

void hw_flush(FbDev* self) {
    I810Dev* d = dev_of(self);
    if (d->ring_on && !self->hw_lost) advance(d);
}

uint64_t hw_fence(FbDev* self) {
    I810Dev* d = dev_of(self);
    if (d->engine != I810Dev::Engine::kNone) emit_seq(d);
    return d->seq;
}

bool hw_fence_passed(FbDev* self, uint64_t token) {
    I810Dev* d = dev_of(self);
    return d->done >= token || (poll(d), d->done >= token);
}

void hw_wait_idle(FbDev* self) {
    I810Dev* d = dev_of(self);
    if (!d->ring_on || self->hw_lost) return;
    if (d->engine != I810Dev::Engine::kNone) emit_seq(d);
    if (!wait_seq(d, d->seq)) return;
    for (uint32_t i = 0; i < kBlindPolls && ring_head(d) != (r32(d->mmio, kRegLpTail) & kTailMask); ++i) {}
}

// The display keeps reading the pool: its pages stay with the device until the next driver (kDevMapPciDmaKeep)
void hw_stop(FbDev* self) {
    I810Dev* d = dev_of(self);
    if (!self->hw_lost) hw_wait_idle(self);
    if (self->hw_cursor_move) (void)self->hw_cursor_move(self, 0, 0, false);
    w32(d->mmio, kRegLpCtl, r32(d->mmio, kRegLpCtl) & ~kRingValid);
    d->ring_on = false;
}

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const I810Dev* d = dev_of(self);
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
    put(" pool_kib="), num(d->pool_bytes >> 10);
    put(" batches="), num(d->batches);
    put(" resets="), num(d->resets);
    put(" triangles="), num(d->triangles);
    put(" fence_steals="), num(d->fence_steals);
}

// --- GTT ---

void set_pte(I810Dev* d, uint32_t gtt, uint64_t pa) { w32(d->mmio, kRegPte + gtt / kPage * 4u, static_cast<uint32_t>(pa) | kPteValid); }
void clear_pte(I810Dev* d, uint32_t gtt) { set_pte(d, gtt, d->scratch_pa); }

// The pool at GTT 0 with the ring and the scratch page at its end; everything else points to the scratch page
bool gtt_layout(I810Dev* d, const uint64_t* pages, uint32_t n) {
    if (n * kPage < kPoolMin || n * kPage > kGttSpace) return false;
    for (uint32_t i = 0; i < kGttEntries; ++i) {
        if (i < n) set_pte(d, i * kPage, pages[i]);
        else clear_pte(d, i * kPage);
    }
    (void)r32(d->mmio, kRegPte); // posts the entry writes
    w32(d->mmio, kRegPgetblCtl, static_cast<uint32_t>(d->gtt_pa) | kPgetblEnable);
    d->pool_bytes = n * kPage;
    d->ring_off = d->pool_bytes - kRingBytes;
    d->scratch_off = d->ring_off - kScratchBytes;
    d->base.vram_bytes = d->scratch_off;
    // System pages behind the pool stay inside the aperture: the CPU sees tiled buffers there through the fences
    const uint64_t behind = d->aperture > d->pool_bytes ? d->aperture - d->pool_bytes : 0u;
    g_sys_heap.reset();
    if (behind >= kPage && !g_sys_heap.init(d->pool_bytes, behind)) return false;
    d->base.sys_reach = behind / 4u * 3u;
    return true;
}

const SysMem* sys_at(const I810Dev* d, uint64_t off) {
    for (const SysMem& s : d->sys)
        if (off >= s.off && off - s.off < s.size) return &s;
    return nullptr;
}

// The range lies in GTT space the driver mapped: the pool or one block of system pages
bool mapped(const I810Dev* d, uint64_t start, uint64_t bytes) {
    if (!bytes || start + bytes > kGttSpace) return false;
    if (start + bytes <= d->base.vram_bytes) return true;
    const SysMem* s = sys_at(d, start);
    return s && start + bytes <= s->off + s->size;
}

// System pages behind the pool for BOs that the pool has no room for; the CPU writes them write-combining
void sys_hooks(I810Dev* d) {
    d->base.hw_sys_take = [](FbDev* self, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
        I810Dev* d = dev_of(self);
        const uint64_t size = (bytes + kPage - 1u) & ~uint64_t{kPage - 1u};
        if (!size || size > self->sys_limit || self->sys_used > self->sys_limit - size) return false;
        // from 512 KiB on aligned to their size, which a fence for a tiled colour buffer needs
        const uint64_t align = size < kFenceMin ? kPage : size > kFenceMax ? kFenceMax : pow2_ceil(static_cast<uint32_t>(size));
        const uint64_t at = g_sys_heap.alloc(size, align);
        gpu::Vec<uint64_t> bus;
        uint32_t handle = 0;
        uint8_t* p = at && bus.resize(size / kPage) ? sys_pages(d->ring, static_cast<uint32_t>(size / kPage), bus.data(), handle) : nullptr;
        size_t pos = 0;
        while (pos < d->sys.size() && d->sys[pos].off < at) ++pos;
        if (!p || !d->sys.push({})) {
            if (p) sys_free(d->ring, handle);
            if (at) g_sys_heap.release(at, size);
            return false;
        }
        for (size_t i = d->sys.size() - 1u; i > pos; --i) d->sys[i] = d->sys[i - 1u];
        d->sys[pos] = {at, size, p, handle};
        for (uint64_t i = 0; i < size / kPage; ++i) set_pte(d, static_cast<uint32_t>(at + i * kPage), bus[i]);
        self->sys_used += size;
        off = at, cpu = p;
        return true;
    };
    d->base.hw_sys_give = [](FbDev* self, uint64_t off) {
        I810Dev* d = dev_of(self);
        for (size_t i = 0; i < d->sys.size(); ++i) {
            if (d->sys[i].off != off) continue;
            const SysMem s = d->sys[i];
            fence_drop(d, s.off, s.size);
            for (uint64_t a = 0; a < s.size; a += kPage) clear_pte(d, static_cast<uint32_t>(s.off + a));
            (void)r32(d->mmio, kRegPte);
            sys_free(d->ring, s.handle);
            g_sys_heap.release(s.off, s.size);
            self->sys_used -= s.size;
            for (; i + 1u < d->sys.size(); ++i) d->sys[i] = d->sys[i + 1u];
            d->sys.pop();
            return;
        }
    };
}

// --- Fences ---

uint32_t fence_pitch_code(uint32_t pitch) {
    for (uint32_t c = 0; c < 6u; ++c)
        if (pitch == kTileW << c) return c;
    return ~0u;
}
uint32_t fence_size_code(uint32_t bytes) {
    for (uint32_t c = 0; c < 7u; ++c)
        if (bytes == kFenceMin << c) return c;
    return ~0u;
}

namespace {

// The fence may change once the work through it completed
bool fence_idle(I810Dev* d, Fence& f) {
    if (f.used > d->seq) emit_seq(d);
    return !f.used || wait_seq(d, f.used);
}

void fence_write(I810Dev* d, uint32_t i) {
    const Fence& f = d->fence[i];
    const uint32_t v = f.bytes ? f.start | fence_size_code(f.bytes) << 8 | fence_pitch_code(f.pitch) << 4 | kFenceValid : 0u;
    w32(d->mmio, kRegFence + i * 4u, v);
}

} // namespace

bool fence_need(I810Dev* d, uint32_t start, uint32_t bytes, uint32_t pitch, bool pin) {
    if ((start & ~kFenceStartMask) || start % bytes || fence_size_code(bytes) == ~0u || fence_pitch_code(pitch) == ~0u) return false;
    int32_t slot = -1;
    for (uint32_t i = 0; i < kFences; ++i) {
        Fence& f = d->fence[i];
        if (f.bytes && f.start == start) {
            if (f.bytes != bytes || f.pitch != pitch) {
                if (f.pinned || !fence_idle(d, f)) return false;
                f.bytes = bytes, f.pitch = pitch, fence_write(d, i);
            }
            if (!pin) f.used = d->seq + 1u; // a CPU view adds no GPU work
            f.stamp = ++d->fence_clock, f.pinned |= pin;
            return true;
        }
        if (!f.bytes && slot < 0) slot = static_cast<int32_t>(i);
    }
    if (slot < 0) { // the least recently used one that no CPU view holds
        for (uint32_t i = 0; i < kFences; ++i)
            if (!d->fence[i].pinned && (slot < 0 || d->fence[i].stamp < d->fence[slot].stamp)) slot = static_cast<int32_t>(i);
        if (slot < 0 || !fence_idle(d, d->fence[slot])) return false;
        ++d->fence_steals;
    }
    Fence& f = d->fence[slot];
    f = Fence{start, bytes, pitch, pin ? 0u : d->seq + 1u, ++d->fence_clock, pin};
    fence_write(d, static_cast<uint32_t>(slot));
    return true;
}

void fence_unpin(I810Dev* d, uint32_t start) {
    for (Fence& f : d->fence)
        if (f.bytes && f.start == start) f.pinned = false;
}

// Memory that goes back to the heap: a fence must not detile what comes there next
void fence_drop(I810Dev* d, uint64_t start, uint64_t bytes) {
    for (uint32_t i = 0; i < kFences; ++i) {
        Fence& f = d->fence[i];
        if (!f.bytes || f.start >= start + bytes || f.start + f.bytes <= start) continue;
        (void)fence_idle(d, f);
        f = Fence{};
        fence_write(d, i);
    }
}

void init_hooks(I810Dev* d) {
    FbDev& b = d->base;
    b.hw_present = b.hw_2d_accel = b.hw_3d_accel = b.hw_cursor = true;
    b.depths = kDepth8 | kDepth15 | kDepth16 | kDepth24;
    b.hw_set_mode = hw_set_mode, b.hw_set_scanout = hw_set_scanout;
    b.hw_wait_idle = hw_wait_idle, b.hw_flush = hw_flush, b.hw_stop = hw_stop;
    b.hw_fence = hw_fence, b.hw_fence_passed = hw_fence_passed, b.hw_status = hw_status;
    b.hw_cursor_set = hw_cursor_set, b.hw_cursor_move = hw_cursor_move;
    b.hw_vram_free = [](FbDev* self, uint64_t off, uint64_t bytes) { fence_drop(dev_of(self), off, bytes); };
    b.scanout_align = kPage;
    d->vga = vga_of(d);
    init_2d(d);
    init_tiles(d);
    sys_hooks(d);
    init_pipe(b);
}

namespace {

void identify(I810Dev& d, uint16_t dev) {
    switch (dev) {
    case 0x7123: d.chip = Chip::kI810Dc100, d.base.name = "intel-i810-dc100"; break;
    case 0x7125: d.chip = Chip::kI810E, d.base.name = "intel-i810e"; break;
    case 0x1132: d.chip = Chip::kI815, d.base.name = "intel-i815"; break;
    default: d.chip = Chip::kI810, d.base.name = "intel-i810"; break;
    }
}

// Pages for the pool: an eighth of the memory, at most what the aperture shows
bool pool_init(I810Dev& d, abi::IoRing& ring) {
    uint64_t want = usr::query_system_ram_bytes(ring) / 8u;
    if (want > kPoolMax) want = kPoolMax;
    if (want > d.aperture) want = d.aperture;
    gpu::Vec<uint64_t> bus;
    for (want &= ~uint64_t{(1u << 20) - 1u}; want >= kPoolMin; want = (want / 2u) & ~uint64_t{(1u << 20) - 1u}) {
        const uint32_t n = static_cast<uint32_t>(want / kPage);
        uint32_t handle = 0;
        if (bus.resize(n) && sys_pages(&ring, n, bus.data(), handle)) {
            d.pool_handle = handle;
            return gtt_layout(&d, bus.data(), n);
        }
    }
    return false;
}

// The GTT table on a 64 KiB boundary (intel-gtt allocates it naturally aligned), the scratch, status and cursor pages
bool tables_init(I810Dev& d, abi::IoRing& ring) {
    uint64_t pa = 0;
    uintptr_t va = 0;
    if (!sys_contig(&ring, 2u * kGttBytes - kPage, 1ull << 32, pa, va)) return false;
    const uint64_t skip = ((pa + kGttBytes - 1u) & ~uint64_t{kGttBytes - 1u}) - pa;
    d.gtt_pa = pa + skip, d.gtt_cpu = va + skip;
    return sys_contig(&ring, kPage, 1ull << 32, d.scratch_pa, va) && sys_contig(&ring, kPage, 1ull << 32, d.hws_pa, d.hws_cpu) &&
           sys_contig(&ring, kCursorBytes, 1ull << 29, d.cursor_pa, d.cursor_cpu); // CURSOR_BASEADDR holds bits 28:8
}

} // namespace

} // namespace fb::i810

namespace fb {
using namespace i810;

FbDev* probe_intel_i810_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    // the aperture is the BAR above 512 KiB, usually BAR0 (i810fb i810_allocate_pci_resource)
    const uint32_t ab = pinfo.bar[0].map_size > 0x80000u ? 0u : 1u, mb = 1u - ab;
    const uintptr_t aperture = abi::pci_bar_va(pinfo, ab), mmio = abi::pci_bar_va(pinfo, mb);
    if (!aperture || !mmio || pinfo.bar[mb].map_size < 0x80000u || pinfo.bar[ab].map_size < kPoolMin) return nullptr;
    I810Dev& d = g_i810;
    d = I810Dev{};
    d.ring = &ring, d.mmio = mmio, d.device_id = pinfo.device;
    d.bdf = static_cast<uint32_t>(pinfo.bus) << 8 | static_cast<uint32_t>(pinfo.slot) << 3 | pinfo.func;
    d.aperture = pinfo.bar[ab].map_size < kGttSpace ? pinfo.bar[ab].map_size : kGttSpace;
    identify(d, pinfo.device);
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(aperture);
    // an earlier driver's ring stops first: its commands must not run on the new GTT
    w32(mmio, kRegLpCtl, r32(mmio, kRegLpCtl) & ~kRingValid);
    abi::Sqe keep = usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, abi::kDevMapPciDmaKeep, 0);
    keep.aux[0] = d.bdf, keep.aux[1] = 1;
    if (const int32_t r = usr::ring_call(ring, keep); r < 0) usr::KlogLine(ring).s("[i810] memory is not kept after a crash, error ").u(static_cast<uint32_t>(-r));
    if (!tables_init(d, ring) || !pool_init(d, ring)) {
        usr::KlogLine(ring).s("[i810] no memory for the GTT");
        return nullptr;
    }
    usr::KlogLine(ring).s("[i810] ").s(d.base.name).s(" [8086:").x(pinfo.device).s("], aperture ").u(static_cast<uint32_t>(d.aperture >> 20))
        .s(" MiB, pool ").u(d.pool_bytes >> 10).s(" KiB");
    ring_start(&d);
    init_hooks(&d);
    if (read_edid(&d)) d.base.edid_data = d.edid.data(), d.base.edid_len = d.edid.size();
    uint32_t w = 1024, h = 768;
    modes::ModeTiming t;
    if (d.edid_info.valid && modes::mode_preferred(d.edid_info, kMaxDotKhz, t)) w = t.hdisplay, h = t.vdisplay;
    // 16 bpp, the one 3D depth, when front, back and depth buffer fit
    for (;;) {
        const uint64_t frame = uint64_t{screen_pitch(w, 16)} * h;
        if (frame * 3u <= d.base.vram_bytes && hw_set_mode(&d.base, w, h, 16)) return &d.base;
        if (w <= 640u) break;
        w = w > 1024u ? 1024u : w > 800u ? 800u : 640u, h = w * 3u / 4u;
    }
    return hw_set_mode(&d.base, 640, 480, 8) ? &d.base : nullptr;
}

} // namespace fb
