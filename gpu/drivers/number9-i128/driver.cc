// Number Nine Revolution IV (T2R4, Imagine 128 Series 4 "SilverHammer"), Revolution 3D (T2R, Series 3), Imagine 128 and
// Series 2: probe, memory sizing, display lists or direct register writes of the drawing engine, idle and lockups
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/number9-i128/i128_internal.h"

#include "common/hwio.h"
#include "common/klog.h"
#include "common/pci_client.h"

namespace fb::i128 {

I128Dev g_i128;

constexpr Chip kChips[] = {
    {abi::kPciDevNumber9I128T2r4, "Revolution IV", 4, kMaxClock, true, true},
    {abi::kPciDevNumber9I128T2r, "Revolution 3D", 3, kMaxClockIbm526, false, false},
    {abi::kPciDevNumber9I128_2, "Imagine 128 Series 2", 2, kMaxClockIbm526, false, true},
    {abi::kPciDevNumber9I128, "Imagine 128", 1, kMaxClockI128, false, true},
};

const Chip* chip_for(uint16_t device) {
    for (const Chip& c : kChips)
        if (c.device == device) return &c;
    return nullptr;
}

constexpr uint64_t kLockupUs = 2000000; // a list of 256 KB of triangles runs well below this
constexpr uint32_t kSpinPolls = 2000;

uint32_t io_r32(const I128Dev* d, uint32_t off) {
#if defined(__i386__) || defined(__x86_64__)
    if (d->io_port) return usr::inl(static_cast<uint16_t>(d->io_port + off));
#endif
    return r32(d->regs, kRbaseI + kIoMirror + off);
}
void io_w32(I128Dev* d, uint32_t off, uint32_t v) {
#if defined(__i386__) || defined(__x86_64__)
    if (d->io_port) return usr::outl(static_cast<uint16_t>(d->io_port + off), v);
#endif
    w32(d->regs, kRbaseI + kIoMirror + off, v);
}

void sleep_ms(I128Dev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
}
uint64_t now_us(I128Dev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

// Bytes through memory window 0, in little-endian words: the window does not swap
void vram_bytes(I128Dev* d, uint32_t at, uint8_t* data, uint32_t n, bool write) {
    while (n) {
        const uint32_t k = at & 3u, part = n < 4u - k ? n : 4u - k;
        volatile uint32_t& word = d->base.pixels[at >> 2];
        uint8_t b[4] = {};
        if (!write || part < 4u) abi::wr_le32(b, word);
        __builtin_memcpy(write ? b + k : data, write ? data : b + k, part);
        if (write) word = abi::rd_le32(b);
        at += part, data += part, n -= part;
    }
}

// Writes of the window reach memory and its read cache is dropped
static void mw_flush(I128Dev* d) {
    w32(d->regs, kRbaseW + kMw0Ctrl, r32(d->regs, kRbaseW + kMw0Ctrl) & ~kMwIdle);
    w32(d->regs, kRbaseW + kMwcFlush, 0);
    for (uint32_t i = 0; i < kSpinPolls && !(r32(d->regs, kRbaseW + kMw0Ctrl) & kMwIdle); ++i) {}
}

bool engine_idle(I128Dev* d) {
    const uintptr_t de = d->regs + kRbaseD;
    if (d->direct) return !(r32(de, kBusy) & 1u) && !(r32(de, kFlow) & kFlowBusyX);
    return (r32(de, kDlCntrl) & kDlStop) && !(r32(de, kBusy) & 1u) && !(r32(de, kFlow) & kFlowBusy);
}

static void lockup(I128Dev* d);

// Registers of the next command only once the pipeline took the last one (BUSY clear, as the X driver waits)
static void direct_w(I128Dev* d, uint32_t reg, uint32_t v) {
    const uintptr_t de = d->regs + kRbaseD;
    if (d->pipe_full) {
        const uint64_t start = now_us(d);
        for (uint32_t polls = 0; r32(de, kBusy) & 1u; ++polls) {
            if (polls < kSpinPolls) continue;
            if (!d->ring || now_us(d) - start > kLockupUs) return lockup(d);
            sleep_ms(d, 1);
        }
        d->pipe_full = false;
    }
    if (!d->dead) w32(de, reg, v);
}

// Engine state registers keep their value: writing the same again is dropped
static bool shadowed(uint32_t reg) {
    return reg >= kBufCtrl && reg != kDlAdr && reg != kDlCntrl && (reg < kXy0 || reg > kXy3) && reg != k3dTrig;
}
void dl_shadow_reset(I128Dev* d) {
    for (bool& v : d->shadow_valid) v = false;
}

// The pending writes as one list word: A, B, then C
static void flush_word(I128Dev* d) {
    if (!d->pend_n) return;
    uint32_t ctl = (d->pend_n % 3u) << 26; // WCNT: 1 A, 2 A and B, 0 all three
    for (uint32_t i = 0; i < d->pend_n; ++i) ctl |= (d->pend_reg[i] & 0xfcu) << (8 * i) | (d->pend_reg[i] & 0x100u ? 1u << (28 + i) : 0u);
    const uint32_t w[4] = {ctl, d->pend_val[0], d->pend_n > 1 ? d->pend_val[1] : 0u, d->pend_n > 2 ? d->pend_val[2] : 0u};
    if (!d->words.append(w, 4)) d->dead = true;
    d->pend_n = 0;
}

void dl_reg(I128Dev* d, uint32_t reg, uint32_t v) {
    const uint32_t i = reg / 4;
    if (shadowed(reg)) {
        if (d->shadow_valid[i] && d->shadow[i] == v) return (void)++d->reg_skips;
        d->shadow[i] = v, d->shadow_valid[i] = true;
        if (reg >= vertex_reg(0, 0) && reg < k3dTrig && (reg - vertex_reg(0, 0)) / 4 % 8 == kVcW)
            d->shadow_valid[i + kVcU - kVcW] = d->shadow_valid[i + kVcV - kVcW] = false; // U and V follow a new W
    }
    if (reg == kCmd) d->last_cmd = v;
    if (d->direct) return direct_w(d, reg, v);
    d->pend_reg[d->pend_n] = reg, d->pend_val[d->pend_n] = v;
    if (++d->pend_n == 3) flush_word(d);
}

// A trigger is the last write of its word
void dl_trigger(I128Dev* d, uint32_t reg, uint32_t v) {
    dl_reg(d, reg, v);
    if (d->direct) return (void)(d->pipe_full = d->running = true);
    flush_word(d);
    d->trig_3d = reg == k3dTrig;
}

// Room for writes more and the trailer of dl_kick in the list area
void dl_reserve(I128Dev* d, uint32_t writes) {
    if (!d->direct && (d->words.size() + 4u * (d->pend_n + writes + 6u)) * 4u > kListBytes) dl_kick(d);
}

static void lockup(I128Dev* d) {
    const uintptr_t de = d->regs + kRbaseD;
    ++d->lockups;
    if (d->ring && d->direct)
        usr::KlogLine(*d->ring).s("[i128] engine lockup: FLOW ").x(r32(de, kFlow), 2).s(" BUSY ").x(r32(de, kBusy), 1);
    else if (d->ring)
        usr::KlogLine(*d->ring).s("[i128] engine lockup: DL_ADR ").x(r32(de, kDlAdr)).s(" DL_CNTRL ").x(r32(de, kDlCntrl)).s(" FLOW ")
            .x(r32(de, kFlow), 2).s(" BUSY ").x(r32(de, kBusy), 1);
    if (!d->direct) w32(de, kDlCntrl, kDlStop);
    d->running = d->pipe_full = false;
    if (!d->direct && !engine_idle(d)) { // a FLOW PRV the last triangle latched clears with a command
        w32(de, kCmd, kOpcTexInv);
        w32(de, kXy1, 0);
    }
    for (uint32_t i = 0; i < kSpinPolls * 50 && !engine_idle(d); ++i) {}
    if (!engine_idle(d)) {
        // no soft reset: CONFIG1 SFT_RST loses the SGRAM setup
        d->dead = d->base.hw_lost = true;
        if (d->ring) usr::KlogLine(*d->ring).s("[i128] engine still busy, drawing disabled");
    }
    dl_shadow_reset(d);
}

// Waits for the list that runs; no other host access to video memory may happen while the 3D engine draws
static void wait_running(I128Dev* d) {
    if (!d->running) return;
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; !engine_idle(d); ++polls) {
        if (polls < kSpinPolls) continue;
        if (!d->ring) return lockup(d); // the model runs lists at once
        if (now_us(d) - start > kLockupUs) return lockup(d);
        sleep_ms(d, 1);
    }
    d->running = false;
}

void dl_kick(I128Dev* d) {
    if (d->direct) return;
    if (d->trig_3d) { // FLOW PRV can stay set after the last triangle until the next command
        const uint32_t cmd = d->last_cmd;
        dl_reg(d, kCmd, kOpcTexInv);
        dl_trigger(d, kXy1, 0);
        dl_reg(d, kCmd, cmd);
    }
    flush_word(d);
    if (d->words.empty()) return;
    wait_running(d);
    if (d->dead) return d->words.clear();
    const uint32_t bytes = static_cast<uint32_t>(d->words.size() * 4);
    volatile uint32_t* to = d->base.pixels + d->list_off / 4;
    for (size_t i = 0; i < d->words.size(); ++i) to[i] = abi::cpu_to_le32(d->words[i]);
    mw_flush(d);
    const uintptr_t de = d->regs + kRbaseD;
    w32(de, kDlAdr, d->list_off);
    w32(de, kDlCntrl, d->list_off + bytes);
    d->running = true;
    ++d->lists, d->list_words += bytes / kDlWord;
    d->words.clear();
}

void i128_flush(FbDev* self) { dl_kick(dev_of(self)); }

void i128_wait_idle(FbDev* self) {
    I128Dev* d = dev_of(self);
    dl_kick(d);
    wait_running(d);
}

static void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const I128Dev* d = dev_of(self);
    auto num = [&](const char* key, uint64_t v) {
        char s[24];
        int n = 0;
        do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        out.append(" ", 1), out.append(key, __builtin_strlen(key)), out.append("=", 1);
        while (n) out.append(&s[--n], 1);
    };
    num("lists", d->lists), num("list_words", d->list_words), num("reg_skips", d->reg_skips), num("triangles", d->triangles);
    num("fills", d->fills), num("blits", d->blits), num("lockups", d->lockups);
}

// Decoders on
static void decoders_on(I128Dev* d) {
    const uint32_t dec = kC1Eg | kC1Ew | kC1Ed | kC1Ei, c1 = io_r32(d, kIoConfig1);
    if ((c1 & dec) != dec) io_w32(d, kIoConfig1, c1 | dec);
}

// Memory window 0 over all of local memory from 0
static void hw_init(I128Dev* d) {
    const uint32_t c1 = io_r32(d, kIoConfig1);
    if (c1 & kC1Ew0) return;
    uint32_t code = 8;
    while ((1u << 20 << (code - 8)) < d->vram) ++code;
    w32(d->regs, kRbaseW + kMw0Ctrl, 0);
    w32(d->regs, kRbaseW + kMw0Sz, code);
    w32(d->regs, kRbaseW + kMw0Org, 0);
    w32(d->regs, kRbaseW + kMw0Mask, ~0u);
    io_w32(d, kIoConfig1, c1 | kC1Ew0);
}

// 2 MB doubled by the 128 bit bus and by two banks (xf86-video-i128 i128_driver.c:1239-1245)
static uint32_t banks_vram(uint32_t config1, uint32_t id) {
    return 2u << 20 << (config1 & kC1Bus128 ? 1 : 0) << (id & kIdBanks2 ? 1 : 0);
}

// T2R: by the subsystem id, else as the earlier boards (i128_driver.c:1218-1237)
static uint32_t t2r_vram(uint32_t subsys_dev, uint32_t config1, uint32_t id) {
    static constexpr uint8_t kMb[8] = {4, 8, 12, 20, 8, 12, 16, 24};
    if (!(subsys_dev & 0xfff0u)) return uint32_t{kMb[subsys_dev & 7u]} << 20;
    return banks_vram(config1, id);
}

// Memory type and size; false: not usable. Series 2 boards with subsystem 8 and I/O and memory decoding on have DRAM
// (i128_driver.c:692-704), the other series 1 and 2 boards VRAM.
bool size_memory(I128Dev* d, uint32_t subsys_dev, uint64_t bar, uint32_t pci_cmd) {
    const uint32_t c1 = io_r32(d, kIoConfig1), id = io_r32(d, kIoId);
    switch (d->chip->series) {
    case 4: d->mem = Mem::kSgram, d->vram = ((subsys_dev & 7u) + 1u) << 22; break; // 4 MB per step, as the X driver has it
    case 3:
        d->mem = (io_r32(d, kIoConfig2) & kC2MemMask) == kC2Sgram ? Mem::kSgram : Mem::kWram;
        d->vram = t2r_vram(subsys_dev, c1, id);
        break;
    default:
        d->mem = d->chip->series == 2 && (pci_cmd & 3u) == 3u && subsys_dev == 8u ? Mem::kDram : Mem::kVram;
        d->vram = banks_vram(c1, id);
    }
    if (bar < d->vram) d->vram = static_cast<uint32_t>(bar);
    return d->vram >= (d->chip->lists ? 4u << 20 : 2u << 20);
}

const char* mem_name(Mem m) { return m == Mem::kSgram ? "SGRAM" : m == Mem::kWram ? "WRAM" : m == Mem::kDram ? "DRAM" : "VRAM"; }

} // namespace fb::i128

namespace fb {
using namespace i128;

FbDev* probe_number9_i128_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    // BAR0 memory window 0, BAR4 the register blocks, the configuration block in an I/O BAR (BAR5)
    const uintptr_t fb_va = abi::pci_bar_va(p, 0), regs = abi::pci_bar_va(p, 4);
    if (!fb_va || !regs || p.bar[4].map_size < kRegsSize) return nullptr;
    const Chip* chip = chip_for(p.device);
    if (!chip) return nullptr;
    I128Dev& d = g_i128;
    d = I128Dev{};
    d.ring = &ring, d.chip = chip, d.regs = regs, d.base.name = "number9-i128";
    d.direct = !chip->lists;
    for (uint32_t i = 0; i < abi::kPciNumBars; ++i)
        if (abi::pci_bar_is_io(p, i) && p.bar[i].size >= 0x40) d.io_port = abi::pci_bar_port(p, i);
    decoders_on(&d);
    const uint32_t bdf = abi::pci_encode_bdf(p.bus, p.slot, p.func);
    uint32_t subsys = 0, cmd = 0;
    (void)usr::pci_cfg_read32(ring, bdf, abi::kPciRegSubsys, &subsys);
    (void)usr::pci_cfg_read32(ring, bdf, abi::kPciRegCommand, &cmd);
    if (!size_memory(&d, subsys >> 16, p.bar[0].map_size, cmd & 0xffffu)) return nullptr;
    usr::KlogLine(ring).s("[i128] ").s(chip->name).s(", ").u(d.vram >> 20).s(" MB ").s(mem_name(d.mem))
        .s(", configuration ").s(d.io_port ? "in I/O space" : "through its memory mirror");
    if (!dac_detect(&d)) return nullptr;

    hw_init(&d);
    d.list_off = d.direct ? d.vram : d.vram - kListBytes;
    if (d.direct) engine_init_2d(&d);
    else w32(regs + kRbaseD, kDlCntrl, kDlStop);
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(fb_va);
    d.base.vram_bytes = d.list_off;
    d.base.hw_present = d.base.hw_2d_accel = true;
    d.base.hw_3d_accel = chip->lists;
    d.base.hw_status = hw_status;
    d.base.hw_flush = i128_flush, d.base.hw_wait_idle = i128_wait_idle;
    d.base.hw_set_mode = i128_hw_set_mode, d.base.hw_set_scanout = i128_hw_set_scanout;
    d.base.scanout_align = 4096;
    d.base.depths = kDepth8 | kDepth15 | kDepth16 | kDepth32; // DSIZE has no packed 24 bit pixels
    init_2d(d.base);
    if (chip->lists) init_pipe(d.base);
    if (!i128_display_init(&d)) return nullptr;
    return &d.base;
}

} // namespace fb
