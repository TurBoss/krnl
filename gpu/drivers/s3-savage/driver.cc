// S3 Savage family: probe, BCI command FIFO, fences, engine reset
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/pci.h"
#include "common/ring_client.h"
#include "drivers/s3-savage/savage.h"

namespace fb::savage {

SavageDev g_savage;

namespace {

uint32_t fifo_used(const SavageDev* s) {
    return s->s3d() ? r32(s->mmio, kStatus0) & kFifoUsedS3d : r32(s->mmio, kAltStatus0) & kFifoUsedS4;
}
uint32_t hw_tag(const SavageDev* s) { return r32(s->mmio, kStatus1) & 0xffffu; }

constexpr uint32_t kSpinLimit = 2000000; // status reads before an engine counts as locked up

} // namespace

bool savage_idle(const SavageDev* s) {
    return s->s3d() ? (r32(s->mmio, kStatus0) & kIdleMaskS3d) == kIdleS3d : (r32(s->mmio, kAltStatus0) & kIdleMaskS4) == kIdleS4;
}

// Dwords to the FIFO, in chunks of half of it; every chunk starts at the window base
void savage_bci(SavageDev* s, const uint32_t* v, uint32_t n) {
    const uint32_t chunk_max = s->bci_limit / 2u;
    while (n) {
        const uint32_t chunk = n < chunk_max ? n : chunk_max;
        uint32_t spins = 0;
        while (fifo_used(s) > s->bci_limit - chunk && ++spins < kSpinLimit) {}
        if (spins >= kSpinLimit) {
            savage_reset(s);
            return;
        }
        for (uint32_t i = 0; i < chunk; ++i) bci_w32(s->mmio, kBci + i * 4u, v[i]);
        sav_mb();
        v += chunk, n -= chunk;
    }
    s->work_since_fence = true;
}

// The 3D engine waits for the 2D engine and then for its writes; the 2D engine for the 3D engine
void savage_engine(SavageDev* s, Engine e) {
    if (s->last == Engine::k3d && e == Engine::k2d) savage_bci1(s, kCmdWait | kWait3d);
    if (s->last == Engine::k2d && e == Engine::k3d) {
        savage_bci1(s, kCmdWait | kWait2d);
        for (uint32_t i = 0; i < k2dWriteNops; ++i) savage_bci1(s, kCmdWait);
    }
    s->last = e;
}

void savage_wait_idle(FbDev* self) {
    SavageDev* s = dev_of(self);
    uint32_t spins = 0;
    while (!savage_idle(s))
        if (++spins >= kSpinLimit) return savage_reset(s);
    s->seq_retired = s->seq_emitted;
}

// Tags pass in order: the one of the newest batch tells how many are still behind
uint64_t savage_hw_fence(FbDev* self) {
    SavageDev* s = dev_of(self);
    if (s->work_since_fence) {
        const uint32_t cmd[2] = {kCmdWait | kWait2d | kWait3d, kCmdEventTag | tag_of(s->seq_emitted + 1u)};
        savage_bci(s, cmd, 2);
        ++s->seq_emitted, s->work_since_fence = false;
    }
    return s->seq_emitted;
}

bool savage_hw_fence_passed(FbDev* self, uint64_t token) {
    SavageDev* s = dev_of(self);
    if (token <= s->seq_retired) return true;
    const uint64_t pending = s->seq_emitted - s->seq_retired;
    if (savage_idle(s)) {
        s->seq_retired = s->seq_emitted;
    } else {
        const uint32_t behind = (tag_of(s->seq_emitted) + 0xffffu - hw_tag(s)) % 0xffffu;
        if (behind < pending) s->seq_retired = s->seq_emitted - behind;
    }
    return token <= s->seq_retired;
}

// CR66 bit 1 resets the 2D engine; the Savage4 resets the 3D engine and the masters through CR3F as well
void savage_reset(SavageDev* s) {
    const vga::Io& io = s->io;
    const bool keep = !s->mobile();
    uint32_t mmpr[4] = {};
    if (keep)
        for (uint32_t i = 0; i < 4; ++i) mmpr[i] = r32(s->mmio, kFifoControl + 4u * i);
    const uint32_t ctl = r32(s->mmio, kBciControl), cob = r32(s->mmio, kCobConfig), thr = r32(s->mmio, kBciThresholds);
    const uint32_t shadow = r32(s->mmio, kShadowStatus), gbd_lo = r32(s->mmio, kGbdLow), gbd_hi = r32(s->mmio, kGbdHigh);
    if (s->ring) usr::KlogLine(*s->ring).s("[savage] engine lockup, reset; status ").x(r32(s->mmio, s->s3d() ? kStatus0 : kAltStatus0));
    if (s->family == Family::kSavage4) {
        const uint8_t cr6f = io.cr(0x6f);
        io.cr(0x6f, cr6f | 1u), io.cr(0x3f, 0x1a), io.cr(0x6f, static_cast<uint8_t>(cr6f & ~1u));
        if (s->ring) usr::sleep_ms(*s->ring, 10);
        io.cr(0x6f, cr6f | 1u), io.cr(0x3f, 0x00), io.cr(0x6f, static_cast<uint8_t>(cr6f & ~1u));
    }
    const uint8_t cr66 = io.cr(0x66);
    for (uint32_t r = 1; r < 10; ++r) {
        io.cr(0x66, cr66 | 2u);
        if (s->ring) usr::sleep_ms(*s->ring, 10);
        io.cr(0x66, static_cast<uint8_t>(cr66 & ~2u));
        if (s->ring) usr::sleep_ms(*s->ring, 10);
        if (savage_idle(s)) break;
    }
    if (keep)
        for (uint32_t i = 0; i < 4; ++i) w32(s->mmio, kFifoControl + 4u * i, mmpr[i]);
    w32(s->mmio, kBciControl, ctl & 0x3ff0u), w32(s->mmio, kBciThresholds, thr), w32(s->mmio, kCobConfig, cob);
    w32(s->mmio, kShadowStatus, shadow), w32(s->mmio, kBciControl, ctl), w32(s->mmio, kGbdLow, gbd_lo), w32(s->mmio, kGbdHigh, gbd_hi);
    // the engine forgot its registers and tags; queued work is lost
    ++s->resets, s->hw_valid = 0, s->last = Engine::kNone, s->plane_mask = 0;
    s->seq_retired = s->seq_emitted, s->work_since_fence = false;
}

// 2D engine, enhanced mode and the BCI as the X driver leaves them (SavageInitialize2DEngine, SavageSetGBD)
void savage_bci_setup(SavageDev* s) {
    const vga::Io& io = s->io;
    const uint8_t cr58 = io.cr(0x58);
    if ((cr58 & 0x13u) != 0x13u) io.cr(0x58, static_cast<uint8_t>((cr58 & 0x80u) | 0x13u));
    io.cr_rmw(0x66, 0xff, 0x01);
    io.cr(0x31, 0x0c);
    w32(s->mmio, kPlaneWriteMask, ~0u), w32(s->mmio, kPlaneReadMask, ~0u);
    w16(s->mmio, kMm8134, 0x27), w16(s->mmio, kMm8136, 0x07);
    w32(s->mmio, kBciControl, (r32(s->mmio, kBciControl) & 0x3ff0u) | kBciCtlEnable);
    const uint32_t gbd_hi = r32(s->mmio, kGbdHigh);
    w32(s->mmio, kGbdHigh, s->family <= Family::kSavage4 ? gbd_hi | kGbdBciEnable : gbd_hi & ~kGbdBciEnable);
    // MS-1 tile layout of the tiled apertures, as the X driver selects it
    w32(s->mmio, kAdvancedFuncCtrl, r32(s->mmio, kAdvancedFuncCtrl) | 0x8000u);
    s->bci_limit = kBciFifo, s->last = Engine::kNone, s->hw_valid = 0, s->plane_mask = 0; // unknown: the first 2D operation sets it
}

namespace {

void savage_stop(FbDev* self) { savage_wait_idle(self); }
void savage_flush(FbDev*) {}

const char* const kFamily[] = {"savage3d", "savage-mx", "savage4", "prosavage", "twister", "prosavage-ddr", "supersavage"};

void savage_status(FbDev* self, gpu::Vec<char>& out) {
    const SavageDev* s = dev_of(self);
    auto put = [&](const char* k, uint64_t v) {
        for (const char* p = k; *p; ++p) out.push(*p);
        char d[24];
        int n = 0;
        do d[n++] = static_cast<char>('0' + v % 10u), v /= 10u;
        while (v);
        while (n) out.push(d[--n]);
    };
    put(" resets=", s->resets), put(" flips=", s->flips), put(" draws=", s->draws), put(" triangles=", s->triangles);
    put(" fills=", s->fills), put(" copies=", s->copies), put(" fence=", s->seq_emitted);
}

struct Chip {
    uint16_t id;
    Family family;
};
constexpr Chip kChips[] = {
    {abi::kPciDevS3Savage3D, Family::kSavage3D},          {abi::kPciDevS3Savage3DMv, Family::kSavage3D},
    {abi::kPciDevS3SavageMxMv, Family::kSavageMX},        {abi::kPciDevS3SavageMx, Family::kSavageMX},
    {abi::kPciDevS3SavageIxMv, Family::kSavageMX},        {abi::kPciDevS3SavageIx, Family::kSavageMX},
    {abi::kPciDevS3Savage4, Family::kSavage4},            {abi::kPciDevS3Savage4B, Family::kSavage4},
    {abi::kPciDevS3ProSavagePm, Family::kProSavage},      {abi::kPciDevS3ProSavageKm, Family::kProSavage},
    {abi::kPciDevS3TwisterP, Family::kTwister},           {abi::kPciDevS3TwisterK, Family::kTwister},
    {abi::kPciDevS3ProSavageDdr, Family::kProSavageDDR},  {abi::kPciDevS3ProSavageDdrK, Family::kProSavageDDR},
    {abi::kPciDevS3SuperSavageMx128, Family::kSuperSavage}, {abi::kPciDevS3SuperSavageMx64, Family::kSuperSavage},
    {abi::kPciDevS3SuperSavageMx64C, Family::kSuperSavage}, {abi::kPciDevS3SuperSavageIx128Sdr, Family::kSuperSavage},
    {abi::kPciDevS3SuperSavageIx128Ddr, Family::kSuperSavage}, {abi::kPciDevS3SuperSavageIx64Sdr, Family::kSuperSavage},
    {abi::kPciDevS3SuperSavageIx64Ddr, Family::kSuperSavage}, {abi::kPciDevS3SuperSavageIxCSdr, Family::kSuperSavage},
    {abi::kPciDevS3SuperSavageIxCDdr, Family::kSuperSavage},
};

// Installed video memory from CR36 per family, as the X driver decodes it
uint32_t vram_mb(const SavageDev* s) {
    static constexpr uint8_t kS3d[] = {8, 4, 4, 2}, kMx[] = {2, 8, 4, 16, 8, 16, 4, 16}, kNb[] = {0, 2, 4, 8, 16, 32, 16, 2};
    const uint8_t cr36 = s->io.cr(0x36);
    switch (s->family) {
    case Family::kSavage3D: return kS3d[(cr36 & 0xc0u) >> 6];
    case Family::kSavage4: {
        const uint32_t i = (cr36 & 0xe0u) >> 5;
        static constexpr uint8_t kS4[] = {2, 4, 8, 12, 16, 32, 64, 32};
        // 4 banks of 2Mx32 SDRAM report 4 MiB for 8
        return i == 1 && (s->io.cr(0x68) & 0xc0u) == 0x40u ? 8u : kS4[i];
    }
    case Family::kSavageMX:
    case Family::kSuperSavage: return kMx[(cr36 & 0x0eu) >> 1];
    default: return kNb[(cr36 & 0xe0u) >> 5];
    }
}

} // namespace

} // namespace fb::savage

namespace fb {
using namespace savage;

FbDev* probe_s3_savage_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    SavageDev& s = g_savage;
    s = SavageDev{};
    s.ring = &ring, s.device = pinfo.device;
    bool known = false;
    for (const Chip& c : kChips)
        if (c.id == pinfo.device) s.family = c.family, known = true;
    if (!known) return nullptr;
    // Savage3D/MX: video memory and MMIO in BAR 0; the others MMIO in BAR 0, video memory in BAR 1
    const uint32_t fb_bar = s.s3d() ? 0u : 1u;
    const uintptr_t bar0 = abi::pci_bar_va(pinfo, 0), fb = abi::pci_bar_va(pinfo, fb_bar);
    const uint64_t mmio_end = (s.s3d() ? kMmioOffsetS3d : 0u) + kMmioSize;
    if (!bar0 || !fb || pinfo.bar[0].map_size < mmio_end) return nullptr;
    s.mmio = bar0 + (s.s3d() ? kMmioOffsetS3d : 0u);
    s.io = vga::mmio_io(s.mmio + kVga);
    s.base.name = kFamily[static_cast<uint32_t>(s.family)];

    // colour I/O addresses and the enhanced registers, like savagefb
    if (!(s.io.rd(0x03) & 1u)) s.io.wr(0x03, static_cast<uint8_t>(s.io.rd(0x03) | 1u));
    if (!(s.io.misc() & 1u)) s.io.misc(static_cast<uint8_t>(s.io.misc() | 1u));
    s3::unlock_ext(s.io);
    if (s.family >= Family::kSavage4) s.io.cr_rmw(0x40, 0xff, 0x01);

    uint64_t vram = uint64_t{vram_mb(&s)} << 20;
    const uint64_t fb_len = s.s3d() ? kMmioOffsetS3d : pinfo.bar[fb_bar].size;
    if (vram > fb_len) vram = fb_len;
    if (vram > pinfo.bar[fb_bar].map_size) vram = pinfo.bar[fb_bar].map_size;
    if (vram < (2u << 20)) {
        usr::KlogLine(ring).s("[savage] unknown memory configuration, CR36 ").x(s.io.cr(0x36));
        return nullptr;
    }
    // the 3D engine reaches the first 32 MiB, everything goes there
    if (vram > k3dLimit) vram = k3dLimit;
    usr::KlogLine(ring).s("[savage] ").s(s.base.name).s(" ").x(pinfo.device).s(", video memory ").u(static_cast<uint32_t>(vram >> 20)).s(" MiB");

    s.base.hw_present = true, s.base.hw_2d_accel = true, s.base.hw_3d_accel = true;
    s.base.hw_stencil = !s.s3d();
    s.base.pixels = reinterpret_cast<volatile uint32_t*>(fb);
    s.base.vram_bytes = static_cast<size_t>(vram);
    s.base.scanout_align = 4096;
    s.base.depths = kDepth8 | kDepth15 | kDepth16 | kDepth32;
    s.base.hw_set_mode = savage_hw_set_mode, s.base.hw_set_scanout = savage_hw_set_scanout, s.base.hw_get_modes = savage_hw_get_modes;
    s.base.hw_wait_idle = savage_wait_idle, s.base.hw_flush = savage_flush, s.base.hw_stop = savage_stop;
    s.base.hw_fence = savage_hw_fence, s.base.hw_fence_passed = savage_hw_fence_passed;
    s.base.hw_status = savage_status;

    savage_bci_setup(&s);
    savage_wait_idle(&s.base);
    savage_hw_fence(&s.base);
    savage_init_2d(&s);
    savage_init_pipe(s.base);
    savage_read_edid(&s);

    uint32_t w = 1024, h = 768;
    modes::ModeTiming pref;
    if (s.edid.valid && modes::mode_preferred(s.edid, 0, pref)) w = pref.hdisplay, h = pref.vdisplay;
    // the largest depth whose front, back and depth buffer fit
    const uint32_t depth = uint64_t{w} * h * 4u * 3u <= vram ? 32u : 16u;
    if (savage_hw_set_mode(&s.base, w, h, depth) || savage_hw_set_mode(&s.base, 1024, 768, 16) || savage_hw_set_mode(&s.base, 640, 480, 16))
        return &s.base;
    return nullptr;
}

} // namespace fb
