// DEC 21030 TGA (ZLXp-E1/E2/E3) and 21130 TGA2 (PowerStorm 3D30/4D20): probe, board decode, engine idle
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/dec-tga/tga_internal.h"

#include "common/klog.h"
#include "common/pci_client.h"

namespace fb::tga {

TgaDev g_tga;

constexpr uint64_t kLockupUs = 1000000; // the longest command, a 2048 pixel span or fill row, takes microseconds
constexpr uint32_t kSpinPolls = 4000;

void sleep_ms(TgaDev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
}
uint64_t now_us(TgaDev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

// The engine as everything else expects it: in fill, copy and span modes a CPU store into video memory is a command
void simple_mode(TgaDev* d) {
    reg_w(d, kMode, kModeSimple | bpp_bits(d));
    reg_w(d, kRasterop, kRopCopy | (d->cpp == 4 ? kRopBpp24 : 0u));
    reg_w(d, kPlanemask, ~0u);
}

// The vendor polls command status until it reads 0
bool wait_idle(TgaDev* d) {
    if (d->dead) return false;
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; reg(d, kCmdStat); ++polls) {
        if (polls < kSpinPolls) continue;
        if (d->ring && now_us(d) - start < kLockupUs) {
            sleep_ms(d, 1);
            continue;
        }
        ++d->lockups;
        d->dead = d->base.hw_lost = true;
        if (d->ring) usr::KlogLine(*d->ring).s("[tga] engine lockup: command status ").x(reg(d, kCmdStat)).s(", drawing disabled");
        return false;
    }
    return true;
}

void tga_wait_idle(FbDev* self) { (void)wait_idle(dev_of(self)); }

namespace {

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const TgaDev* d = dev_of(self);
    auto num = [&](const char* key, uint64_t v) {
        char s[24];
        int n = 0;
        do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        out.append(" ", 1), out.append(key, __builtin_strlen(key)), out.append("=", 1);
        while (n) out.append(&s[--n], 1);
    };
    num("triangles", d->triangles), num("spans", d->spans), num("masked_spans", d->masked), num("fills", d->fills);
    num("copies", d->copies), num("flips", d->flips), num("lockups", d->lockups);
}

void tga_vram_free(FbDev* self, uint64_t off, uint64_t bytes) { zstore_free(dev_of(self), off, bytes); }

const char* board_name(const TgaDev* d) {
    if (d->tga2) return d->board == Board::k8Plane ? "PowerStorm 3D30" : "PowerStorm 4D20";
    return d->board == Board::k8Plane ? "ZLXp-E1" : d->board == Board::k24Plane ? "ZLXp-E2" : "ZLXp-E3";
}

} // namespace

// Board, video memory and RAMDAC as the vendor miniport decodes them
bool tga_detect(TgaDev* d, bool tga2, uint32_t pci_rev) {
    d->tga2 = tga2;
    if (tga2) {
        // without an SRM console DEEP reads 0 and video memory keeps nothing until the vendor's init
        const uint32_t rev = reg(d, kRevision);
        uint32_t deep = reg(d, kDeep);
        if (!deep) {
            reg_w(d, kDeep, kTga2DeepInit), reg_w(d, kPlanemask, ~0u), reg_w(d, kMode, 0);
            deep = reg(d, kDeep);
        }
        d->revision = rev & 0xffu;
        d->vram = 0x1000000u >> (rev >> 21 & 3u);
        d->board = !(deep & kDeep32) ? Board::k8Plane : d->vram == 0x1000000u ? Board::k24PlusZ : Board::k24Plane;
        d->dac = d->board == Board::k8Plane ? Dac::kBt485 : Dac::kIbm561;
        d->max_clock = 170000;
    } else {
        const uint32_t type = r32(d->card, kRomOff) >> 12 & 0xfu;
        d->board = type == 1 ? Board::k24Plane : type == 3 ? Board::k24PlusZ : Board::k8Plane;
        d->revision = pci_rev;
        d->vram = d->board == Board::k8Plane ? 2u << 20 : d->board == Board::k24Plane ? 8u << 20 : 16u << 20;
        d->dac = d->board == Board::k8Plane ? Dac::kBt485 : Dac::kBt463;
        d->max_clock = 135000;
    }
    d->cpp = d->board == Board::k8Plane ? 1 : 4;
    return true;
}

// The hooks of the device, its first mode not set
void tga_hooks(TgaDev* d) {
    FbDev& b = d->base;
    b.name = "dec-tga";
    b.pixels = reinterpret_cast<volatile uint32_t*>(fb_base(d));
    b.vram_bytes = d->vram;
    b.hw_present = b.hw_2d_accel = b.hw_3d_accel = true;
    b.hw_stencil = hw_z(d);
    b.hw_status = hw_status;
    b.hw_wait_idle = tga_wait_idle, b.hw_flush = tga_wait_idle;
    b.hw_vram_free = tga_vram_free;
    b.hw_set_mode = tga_hw_set_mode, b.hw_set_scanout = tga_hw_set_scanout;
    b.depths = d->cpp == 1 ? kDepth8 : kDepth32;
    init_2d(b);
    init_pipe(b);
}

void tga_reset(TgaDev* d) {
    for (const ZStore& z : d->zs) usr::free(z.words);
    d->zs.clear();
    d->base = FbDev{};
    d->ring = nullptr, d->card = d->regs = 0, d->tga2 = d->dead = false;
    d->revision = d->vram = d->scan_off = 0, d->cpp = 1;
    d->triangles = d->spans = d->masked = d->fills = d->copies = d->lockups = d->flips = 0;
}

} // namespace fb::tga

namespace fb {
using namespace tga;

FbDev* probe_dec_tga_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    const uintptr_t card = abi::pci_bar_va(p, 0);
    if (!card || p.bar[0].map_size < kRegsOff + kRegsSize) return nullptr;
    TgaDev& d = g_tga;
    tga_reset(&d);
    d.ring = &ring, d.card = card, d.regs = card + kRegsOff;
    tga_detect(&d, p.device == abi::kPciDevDecTga2, p.rev);
    if (p.bar[0].map_size < uint64_t{d.vram} * 2) {
        usr::KlogLine(ring).s("[tga] BAR0 maps ").u(static_cast<uint32_t>(p.bar[0].map_size >> 10)).s(" KiB, video memory needs ").u(d.vram >> 9);
        return nullptr;
    }
    usr::KlogLine(ring).s("[tga] ").s(board_name(&d)).s(d.tga2 ? " (21130 rev " : " (21030 rev ").x(d.revision, 2).s("), ").u(d.vram >> 20)
        .s(" MiB, ").s(d.cpp == 1 ? "8 planes" : hw_z(&d) ? "24 planes and Z" : "24 planes");
    tga_hooks(&d);
    if (!wait_idle(&d)) return nullptr;
    simple_mode(&d);
    if (!tga_display_init(&d)) return nullptr;
    return &d.base;
}

} // namespace fb
