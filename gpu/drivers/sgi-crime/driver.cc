// SGI O2 CRIME: probe, the tile pool in main memory, rendering engine control and status
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Engine control follows o2-crm crime-drm crime_re.c: IntfBuf.ctl, the FIFO admission of crmFifoWait, the IRIX
// crimeError recovery and scratch tiles in every TLB entry that nothing else maps.

#include "drivers/sgi-crime/crime.h"

#include "common/klog.h"
#include "common/read_all.h"
#include "core/i2c.h"

namespace fb::crime {

CrimeDev g_crime;

namespace {

constexpr uint64_t kHangUs = 2000000; // crime_re.c RE_TIMEOUT_US
constexpr uint32_t kBlindPolls = 2000000;

bool re_idle(uint32_t s) { return (s & kStatusIdle) && !status_level(s); }

// Waits while cond() is false: spins first, then by milliseconds; false after kHangUs without progress
template <typename F> bool wait_for(CrimeDev* d, F cond) {
    for (uint32_t i = 0; i < 2000; ++i)
        if (cond()) return true;
    if (!d->ring) {
        for (uint32_t i = 0; i < kBlindPolls; ++i)
            if (cond()) return true;
        return false;
    }
    const uint64_t start = now_us(d);
    while (!cond()) {
        if (now_us(d) - start > kHangUs) return false;
        sleep_us(d, 1000);
    }
    return true;
}

void lockup(CrimeDev* d, const char* what) {
    ++d->lockups;
    if (d->ring) usr::KlogLine(*d->ring).s("[crime] RE locked up (").s(what).s("), status ").x(re_r32(d, kReStatus)).s(": resetting");
    const uint32_t hung = static_cast<uint32_t>(d->done) + 1u;
    const bool ok = re_reset(d);
    d->done = d->seq;
    if (d->base.gpu_reset) d->base.gpu_reset(&d->base, {ok, true, 0u, hung, static_cast<uint32_t>(d->seq)});
    if (!ok) {
        d->re_ok = false, d->base.hw_lost = true;
        if (d->ring) usr::KlogLine(*d->ring).s("[crime] RE does not become idle after reset, no more engine work");
    }
}

void write_tlb(CrimeDev* d, uint32_t base, uint32_t regs, uint64_t entry) {
    for (uint32_t r = 0; r < regs; ++r) re_w64(d, base + 8 * r, entry);
}

// The kernel command line value of a word "key=N", 0 without it
uint64_t cmdline_num(CrimeDev* d, const char* key) {
    if (!d->ring) return 0;
    usr::Vec<char> text;
    if (!usr::read_all(*d->ring, "/proc/cmdline", text)) return 0;
    const size_t len = usr::cstr_len(key);
    for (size_t i = 0; i + len < text.size(); ++i) {
        if ((i && text[i - 1] != ' ' && text[i - 1] != '\n') || __builtin_memcmp(text.data() + i, key, len) != 0) continue;
        uint64_t v = 0;
        for (size_t j = i + len; j < text.size() && text[j] >= '0' && text[j] <= '9'; ++j) v = v * 10 + static_cast<uint64_t>(text[j] - '0');
        return v;
    }
    return 0;
}

bool cmdline_word(CrimeDev* d, const char* word) {
    if (!d->ring) return false;
    usr::Vec<char> text;
    if (!usr::read_all(*d->ring, "/proc/cmdline", text)) return false;
    const size_t len = usr::cstr_len(word);
    for (size_t i = 0; i + len < text.size(); ++i) {
        if (__builtin_memcmp(text.data() + i, word, len) != 0) continue;
        const char prev = i ? text[i - 1] : ' ', next = text[i + len];
        if ((prev == ' ' || prev == '\n') && (next == ' ' || next == '\n' || next == '\0')) return true;
    }
    return false;
}

// Pool pages in 64 KiB groups below the 512 MiB the tile IDs reach, mapped uncached: the CPU and the GPU see the same
// memory without cache maintenance (the O2 does not snoop)
bool pool_alloc(abi::IoRing& ring, CrimeDev* d, uint64_t bytes) {
    constexpr uint32_t kGroupPages = kTileBytes / 4096u;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(bytes), abi::kShmDmaPages | abi::kShmDmaGroup, 0);
    q.aux[1] = kGroupPages, q.aux[2] = kDevLimit;
    const int32_t id = usr::ring_call(ring, q);
    if (id <= 0) return false;
    uint64_t va = 0;
    gpu::Vec<uint64_t> pa;
    q = usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(id), 0, 0, abi::kMapWc, 0);
    q.aux[0] = reinterpret_cast<uintptr_t>(&va);
    bool ok = usr::ring_call(ring, q) == 0 && va && pa.resize(bytes / 4096u) && d->tile_dev.resize(bytes >> kTileShift);
    if (ok) {
        q = usr::make_sqe(abi::OpCode::kDmaAlloc, static_cast<uint32_t>(id), 0, static_cast<uint32_t>(bytes), abi::kDmaShmPages, 0);
        q.aux[0] = reinterpret_cast<uintptr_t>(pa.data());
        ok = usr::ring_call(ring, q) == 0;
    }
    // IP32 devices address memory at the physical address modulo 1 GiB (Linux arch/mips/sgi-ip32/ip32-dma.c:19-27)
    for (size_t t = 0; ok && t < d->tile_dev.size(); ++t) {
        const uint64_t first = pa[t * kGroupPages], dev = first & 0x3fffffffu;
        ok = !(first & (kTileBytes - 1)) && dev < kDevLimit;
        for (uint32_t j = 1; ok && j < kGroupPages; ++j) ok = pa[t * kGroupPages + j] == first + uint64_t{j} * 4096u;
        d->tile_dev[t] = static_cast<uint32_t>(dev);
    }
    if (!ok) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmUnmap, static_cast<uint32_t>(id), 0, 0, 0, 0));
        d->tile_dev.reset();
        return false;
    }
    d->pool_shm = static_cast<uint32_t>(id), d->pool_bytes = bytes;
    d->base.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(va));
    return true;
}

void hw_flush_hook(FbDev*) {}

uint64_t hw_fence_hook(FbDev* self) { return dev_of(self)->seq; }

bool hw_fence_passed_hook(FbDev* self, uint64_t token) {
    CrimeDev* d = dev_of(self);
    if (d->done >= token) return true;
    if (!d->re_ok || re_idle(re_r32(d, kReStatus))) d->done = d->seq;
    return d->done >= token;
}

void hw_stop_hook(FbDev* self) {
    CrimeDev* d = dev_of(self);
    if (d->re_ok) hw_wait_idle_hook(self);
    if (self->hw_cursor_move) (void)self->hw_cursor_move(self, 0, 0, false);
}

void hw_status_hook(FbDev* self, gpu::Vec<char>& out) {
    const CrimeDev* d = dev_of(self);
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
    put(" gbe_rev="), num(d->revision);
    put(d->flat_panel ? " output=1600sw" : " output=crt");
    put(" pool_kib="), num(d->pool_bytes >> 10);
    put(" re_resets="), num(d->resets);
    put(" re_lockups="), num(d->lockups);
    put(" re_fifo_full="), num(d->fifo_full);
}

} // namespace

uint64_t now_us(CrimeDev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }
void sleep_us(CrimeDev* d, uint32_t us) {
    if (d->ring) usr::sleep_ms(*d->ring, (us + 999) / 1000);
}
void delay_us(CrimeDev* d, uint32_t us) {
    if (d->ring) i2c::udelay(us);
}

// crime_re.c re_load_scratch_tlbs: every entry on the scratch tile
void re_load_scratch_tlbs(CrimeDev* d) {
    const uint64_t id = kTlbIdValid | tile_id(d, d->scratch_off);
    const uint64_t four = id << 48 | id << 32 | id << 16 | id;
    for (uint32_t t = 0; t < 3; ++t) write_tlb(d, kReTlbFb + t * kReTlbFbStep, kReTlbFbRegs, four);
    write_tlb(d, kReTlbTex, kReTlbTexRegs, four);
    write_tlb(d, kReTlbCid, kReTlbCidRegs, four);
    const uint64_t lin = kLinValid | d->tile_dev[d->scratch_off >> kTileShift] >> 12;
    write_tlb(d, kReTlbLinA, kReTlbLinRegs, lin << 32 | lin);
    write_tlb(d, kReTlbLinB, kReTlbLinRegs, lin << 32 | lin);
    re_w32(d, kReTlbSync, 0);
}

// IRIX crimeError: a zero store to IntfBuf reset, 10 us, IntfBuf.ctl; queued writes are lost
bool re_reset(CrimeDev* d) {
    ++d->resets;
    re_w32(d, kReIntfReset, 0);
    mb();
    delay_us(d, 10);
    re_w32(d, kReIntfCtl, d->intf_ctl);
    mb();
    d->fifo_full = intf_full(d->intf_ctl), d->room = 0;
    if (!wait_for(d, [&] { return re_idle(re_r32(d, kReStatus)); })) return false;
    re_load_scratch_tlbs(d);
    for (Bound& b : d->bound) b = Bound{};
    d->tex_bound = ~0ull, d->drawmode = ~0u;
    mb();
    d->re_ok = wait_for(d, [&] { return re_idle(re_r32(d, kReStatus)); });
    return d->re_ok;
}

bool re_wait_idle(CrimeDev* d) {
    if (!d->re_ok) return false;
    mb();
    if (wait_for(d, [&] { return re_idle(re_r32(d, kReStatus)); })) {
        d->done = d->seq, d->room = d->fifo_full;
        return true;
    }
    lockup(d, "idle wait");
    return false;
}

// crmFifoWait: room for n stores, the FIFO level at most full - n
bool re_fifo(CrimeDev* d, uint32_t n) {
    if (!d->re_ok) return false;
    if (d->room >= n) {
        d->room -= n;
        return true;
    }
    mb();
    uint32_t s = 0;
    const uint32_t limit = d->fifo_full - (n < d->fifo_full ? n : d->fifo_full);
    if (!wait_for(d, [&] { return status_level(s = re_r32(d, kReStatus)) <= limit; })) {
        lockup(d, "FIFO wait");
        return false;
    }
    const uint32_t free = d->fifo_full > status_level(s) ? d->fifo_full - status_level(s) : 0;
    d->room = free > n ? free - n : 0;
    return true;
}

void hw_wait_idle_hook(FbDev* self) {
    CrimeDev* d = dev_of(self);
    if (d->re_ok && d->done < d->seq) (void)re_wait_idle(d);
}

bool setup(CrimeDev* d) {
    FbDev& b = d->base;
    // the last two tiles are the driver's: the scratch tile and the GBE lists
    if (d->pool_bytes < kPoolMin || d->tile_dev.size() != d->pool_bytes >> kTileShift) return false;
    d->scratch_off = d->pool_bytes - 2 * kTileBytes, d->list_off = d->pool_bytes - kTileBytes;
    __builtin_memset(pool(d, d->scratch_off), 0, 2 * kTileBytes);
    b.name = "sgi-crime";
    b.hw_present = true;
    b.vram_bytes = d->scratch_off;
    b.hw_flush = hw_flush_hook, b.hw_wait_idle = hw_wait_idle_hook, b.hw_stop = hw_stop_hook;
    b.hw_fence = hw_fence_hook, b.hw_fence_passed = hw_fence_passed_hook;
    b.hw_status = hw_status_hook;
    d->intf_ctl = kIntfCtl;
    if (!re_reset(d) && d->ring) usr::KlogLine(*d->ring).s("[crime] RE did not become idle after reset");
    init_2d(d);
    init_3d(d);
    return display_init(d);
}

} // namespace fb::crime

namespace fb {
using namespace crime;

FbDev* probe_sgi_crime(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformSgiCrime || !dev.mmio_va || dev.mmio_size < kWindowBytes) return nullptr;
    CrimeDev& d = g_crime;
    d = CrimeDev{};
    d.ring = &ring, d.mmio = static_cast<uintptr_t>(dev.mmio_va);
    d.flat_panel = cmdline_word(&d, "crime.1600sw=1");
    // crime.mem=MiB: the pool, halved down to 8 MiB while main memory has no room
    uint64_t want = cmdline_num(&d, "crime.mem=") << 20;
    if (!want) want = kPoolDefault;
    want = want < kPoolMin ? kPoolMin : want > (256ull << 20) ? 256ull << 20 : want;
    want &= ~uint64_t{kTileBytes - 1};
    while (!pool_alloc(ring, &d, want) && want > kPoolMin) want /= 2;
    if (!d.pool_bytes) {
        usr::KlogLine(ring).s("[crime] no memory for the tile pool");
        return nullptr;
    }
    if (!setup(&d)) {
        usr::KlogLine(ring).s("[crime] no usable display mode");
        return nullptr;
    }
    usr::KlogLine(ring).s("[crime] GBE revision ").u(d.revision).s(d.flat_panel ? ", 1600SW flat panel" : ", CRT").s(", pool ").u(d.pool_bytes >> 20)
        .s(" MiB").s(d.re_ok ? "" : ", rendering engine not idle");
    return &d.base;
}

} // namespace fb
