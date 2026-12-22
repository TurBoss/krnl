// S3 ViRGE family: probe, register FIFO, fences, engine reset
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/pci.h"
#include "common/ring_client.h"
#include "drivers/s3-virge/virge.h"

namespace fb::virge {

VirgeDev g_virge;

namespace {

constexpr uint32_t kSpinLimit = 2000000; // status reads before the engine counts as locked up

// Free command FIFO slots; the GX2 series reports them in other bits (X driver, kernel driver)
uint32_t fifo_free(const VirgeDev* s) {
    const uint32_t st = r32(s->mmio, kSubsysStat);
    return s->gx2_series() ? st >> 9 & 0x60u : st >> 8 & 0x1fu;
}

bool wait_fifo(VirgeDev* s, uint32_t slots) {
    for (uint32_t spins = 0; fifo_free(s) < slots;)
        if (++spins >= kSpinLimit) return false;
    return true;
}

} // namespace

bool virge_idle(const VirgeDev* s) { return (r32(s->mmio, kSubsysStat) & kStatIdleMask) >= kStatIdle; }

// Consecutive registers through the command FIFO, at most 8 between the free slot checks
void virge_regs(VirgeDev* s, uintptr_t reg, const uint32_t* v, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        if (!(i % 8u) && !wait_fifo(s, n - i < 8u ? n - i : 8u)) return virge_reset(s);
        w32(s->mmio, reg + 4u * i, v[i]);
    }
}

void virge_wait_idle(FbDev* self) {
    VirgeDev* s = dev_of(self);
    for (uint32_t spins = 0; !virge_idle(s);)
        if (++spins >= kSpinLimit) return virge_reset(s);
    s->seq_retired = s->seq_emitted;
}

// No tag register: a fence passes once the engine is idle with an empty FIFO
uint64_t virge_hw_fence(FbDev* self) { return ++dev_of(self)->seq_emitted; }

bool virge_hw_fence_passed(FbDev* self, uint64_t token) {
    VirgeDev* s = dev_of(self);
    if (token > s->seq_retired && virge_idle(s)) s->seq_retired = s->seq_emitted;
    return token <= s->seq_retired;
}

// CR66 bit 1 (CR63 on the VX) resets the engine, repeated as the ViRGE/MX may not come back at once; the older chips
// lose the memory port setup with it (kernel driver s3v_engine_reset)
void virge_reset(VirgeDev* s, bool lockup) {
    const vga::Io& io = s->io;
    const bool keep = s->chip == Chip::kVirge || s->chip == Chip::kVx || s->chip == Chip::kDxGx;
    uint32_t mpc[4] = {};
    if (keep)
        for (uint32_t i = 0; i < 4; ++i) mpc[i] = r32(s->mmio, kFifoControl + 4u * i);
    if (lockup && s->ring) usr::KlogLine(*s->ring).s("[virge] engine lockup, reset; status ").x(r32(s->mmio, kSubsysStat));
    w32(s->mmio, kDmaEnable, 0);
    const uint8_t idx = s->reset_cr(), cr = io.cr(idx);
    for (uint32_t r = 0; r < 10; ++r) {
        io.cr(idx, cr | 2u);
        if (s->ring) usr::sleep_ms(*s->ring, 10);
        io.cr(idx, static_cast<uint8_t>(cr & ~2u));
        if (s->ring) usr::sleep_ms(*s->ring, 10);
        if (virge_idle(s)) break;
    }
    if (keep)
        for (uint32_t i = 0; i < 4; ++i) w32(s->mmio, kFifoControl + 4u * i, mpc[i]);
    const uint32_t adv = r32(s->mmio, kAdvFunc);
    w32(s->mmio, kAdvFunc, adv | kAdvDmaReset), w32(s->mmio, kAdvFunc, adv & ~kAdvDmaReset);
    s->resets += lockup ? 1u : 0u, s->tri_valid = false, s->dirty_3d = false;
    s->seq_retired = s->seq_emitted;
}

// After 3D work the first 2D command writes pixels of the last triangle into its first scanline: a 1x1 fill into
// scratch memory takes them (measured on a ViRGE/DX, kernel driver s3v_flush_3d)
void virge_flush_3d(VirgeDev* s) {
    if (!s->dirty_3d) return;
    s->dirty_3d = false;
    const uint32_t b[13] = {s->scratch, s->scratch, 0, 0, 8u << 16 | 8u, ~0u, ~0u, 0, 0, 0, 0,
                            kCmdAutoexec | kCmdHwClip | kCmdDraw | dest_fmt(2) | kCmdMonoPat | rop(kRopPat) | kCmdXp | kCmdYp | kCmdBitblt, 1};
    virge_regs(s, kBltSrcBase, b, 13);
    virge_reg(s, kBltSrcXy, 0), virge_reg(s, kBltDstXy, 0);
}

namespace {

void virge_stop(FbDev* self) { virge_wait_idle(self); }
void virge_flush(FbDev*) {}

const char* const kChipName[] = {"virge", "virge-vx", "virge-dx", "virge-gx2", "virge-mx", "virge-mx+mv", "trio3d", "trio3d-2x"};

void virge_status(FbDev* self, gpu::Vec<char>& out) {
    const VirgeDev* s = dev_of(self);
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

struct ChipId {
    uint16_t id;
    Chip chip;
};
constexpr ChipId kChips[] = {
    {abi::kPciDevS3Virge, Chip::kVirge},          {abi::kPciDevS3VirgeVx, Chip::kVx},         {abi::kPciDevS3VirgeDxGx, Chip::kDxGx},
    {abi::kPciDevS3VirgeGx2, Chip::kGx2},         {abi::kPciDevS3VirgeMx, Chip::kMx},         {abi::kPciDevS3VirgeMxPlus, Chip::kMx},    
    {abi::kPciDevS3VirgeMxPlusMv, Chip::kMxMv}, {abi::kPciDevS3Trio3d, Chip::kTrio3d},      {abi::kPciDevS3Trio3d2x, Chip::kTrio3d2x},
};

// Installed video memory in KiB from CR36 (and CR37 on the VX), as the X driver decodes it; 0: unknown
uint32_t vram_kb(const VirgeDev* s, uint32_t& offscreen_kb) {
    const uint8_t c1 = s->io.cr(0x36);
    offscreen_kb = 0;
    switch (s->chip) {
    case Chip::kVx: {
        const uint32_t off = s->io.cr(0x37) >> 5 & 3u;
        offscreen_kb = off == 1 ? 4096u : off == 2 ? 2048u : 0u;
        return (2u + 2u * (c1 >> 5 & 3u)) * 1024u;
    }
    case Chip::kTrio3d2x:
        switch (c1 >> 5) {
        case 0: offscreen_kb = 4096; return 8192; // 8 MiB, the first 4 for the display
        case 1:
        case 2: return 4096;
        case 6: return 2048;
        default: return 0;
        }
    case Chip::kTrio3d: return (c1 >> 5) == 0 || (c1 >> 5) == 2 ? 4096u : (c1 >> 5) == 4 ? 2048u : 0u;
    case Chip::kGx2:
    case Chip::kMx:
    case Chip::kMxMv: return (c1 >> 6) == 1 ? 4096u : (c1 >> 6) == 3 ? 2048u : 0u;
    default: return (c1 >> 5) == 0 ? 4096u : (c1 >> 5) == 4 ? 2048u : (c1 >> 5) == 6 ? 1024u : 0u;
    }
}

} // namespace

} // namespace fb::virge

namespace fb {
using namespace virge;

FbDev* probe_s3_virge_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    VirgeDev& s = g_virge;
    s = VirgeDev{};
    s.ring = &ring, s.device = pinfo.device;
    bool known = false;
    for (const ChipId& c : kChips)
        if (c.id == pinfo.device) s.chip = c.chip, known = true;
    if (!known) return nullptr;
    // linear aperture and the new MMIO window (on by default with PCI) in BAR 0
    const uintptr_t bar0 = abi::pci_bar_va(pinfo, 0);
    if (!bar0 || pinfo.bar[0].map_size < kMmioOffset + kMmioSize) return nullptr;
    s.mmio = bar0 + kMmioOffset;
    s.io = vga::mmio_io(s.mmio + kVga);
    s.base.name = kChipName[static_cast<uint32_t>(s.chip)];

    if (!(s.io.misc() & 1u)) s.io.misc(static_cast<uint8_t>(s.io.misc() | 1u));
    s3::unlock_ext(s.io);
    virge_wait_idle(&s.base);
    virge_linear_setup(&s, pinfo.bar[0].addr);

    uint32_t off_kb;
    const uint32_t kb = vram_kb(&s, off_kb);
    if (!kb) {
        usr::KlogLine(ring).s("[virge] unknown memory configuration, CR36 ").x(s.io.cr(0x36));
        return nullptr;
    }
    s.vram_installed = uint64_t{kb} << 10;
    // the engine reaches the first 4 MiB; the off-screen memory of the VX and the Trio3D/2X is left alone
    uint64_t vram = uint64_t{kb - off_kb} << 10;
    if (vram > kEngineLimit) vram = kEngineLimit;
    if (vram > pinfo.bar[0].map_size) vram = pinfo.bar[0].map_size;
    usr::KlogLine(ring).s("[virge] ").s(s.base.name).s(" ").x(pinfo.device).s(", video memory ").u(kb).s(" KiB");

    s.base.hw_present = true, s.base.hw_2d_accel = true, s.base.hw_3d_accel = true;
    s.base.pixels = reinterpret_cast<volatile uint32_t*>(bar0);
    // the last page for the fill after 3D work
    s.scratch = static_cast<uint32_t>(vram - kScratchBytes);
    s.base.vram_bytes = static_cast<size_t>(vram - kScratchBytes);
    s.base.scanout_align = 4096;
    s.base.depths = kDepth8 | kDepth15 | kDepth16 | kDepth24;
    s.base.hw_set_mode = virge_hw_set_mode, s.base.hw_set_scanout = virge_hw_set_scanout, s.base.hw_get_modes = virge_hw_get_modes;
    s.base.hw_wait_idle = virge_wait_idle, s.base.hw_flush = virge_flush, s.base.hw_stop = virge_stop;
    s.base.hw_fence = virge_hw_fence, s.base.hw_fence_passed = virge_hw_fence_passed;
    s.base.hw_status = virge_status;

    virge_init_2d(&s);
    virge_init_pipe(s.base);
    virge_read_edid(&s);

    uint32_t sizes[3][2] = {{800, 600}, {800, 600}, {640, 480}};
    modes::ModeTiming pref;
    if (s.edid.valid && modes::mode_preferred(s.edid, 0, pref)) sizes[0][0] = pref.hdisplay, sizes[0][1] = pref.vdisplay;
    // the deepest of the 3D depths whose front, back and Z16 buffer fit
    static constexpr uint32_t kDepths[] = {24, 15};
    for (const auto& wh : sizes)
        for (const uint32_t depth : kDepths) {
            const uint64_t pitch = fixed::align_to(wh[0] * (depth == 24 ? 3u : 2u), 8), bytes = (2 * pitch + fixed::align_to(wh[0] * 2u, 8)) * wh[1];
            if (bytes <= s.base.vram_bytes && virge_hw_set_mode(&s.base, wh[0], wh[1], depth)) return &s.base;
        }
    return nullptr;
}

} // namespace fb
