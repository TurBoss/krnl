// NVIDIA RIVA TNT to GeForce4 (NV04-NV2x): probe, instance memory and objects, PFIFO push buffer in video memory, idle
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-riva/riva_internal.h"

#include "common/klog.h"
#include "common/pci_client.h"

namespace fb::riva {

RivaDev g_riva;

constexpr uint64_t kLockupUs = 2000000;
constexpr uint32_t kSpinPolls = 2000;
constexpr uint32_t kPushWords = kPushBytes / 4 - 1; // the last word stays free for the jump back

void sleep_ms(RivaDev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
}
uint64_t now_us(RivaDev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

uint32_t vram_usable(const RivaDev* d) { return d->cursor_off; }

// Bytes through the framebuffer aperture in little-endian words
void vram_bytes(RivaDev* d, uint32_t at, uint8_t* data, uint32_t n, bool write) {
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

static uint32_t get(RivaDev* d) { return rd(d, kUser + kUserGet) >> 2; }
static void put(RivaDev* d, uint32_t words) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST); // the push words leave the write-combining buffers first
    wr(d, kUser + kUserPut, words << 2);
    d->put = words, ++d->kicks;
}
static void word(RivaDev* d, uint32_t v) {
    d->base.pixels[(d->push_off >> 2) + d->cur++] = abi::cpu_to_le32(v);
    ++d->words;
}

bool engine_idle(RivaDev* d) { return get(d) == d->put && !rd(d, kGrStatus); }

static void lockup(RivaDev* d, const char* where) {
    ++d->lockups;
    d->dead = d->base.hw_lost = true;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[riva] engine lockup ").s(where).s(": GET ").x(get(d)).s(" PUT ").x(d->put).s(" PGRAPH status ")
            .x(rd(d, kGrStatus)).s(" intr ").x(rd(d, kGrIntr)).s(" PFIFO intr ").x(rd(d, kFifoIntr));
}

// Waits until cond(d) holds; false after a lockup
template <typename F> static bool wait_for(RivaDev* d, F cond, const char* where) {
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; !cond(d); ++polls) {
        if (d->dead) return false;
        if (polls < kSpinPolls) continue;
        if (!d->ring || now_us(d) - start > kLockupUs) return lockup(d, where), false;
        sleep_ms(d, 1);
    }
    return true;
}

// Room for words more; wraps to the start with a jump as the X driver does (NVDmaWait)
void push_wait(RivaDev* d, uint32_t words) {
    ++words;
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; d->free < words && !d->dead; ++polls) {
        uint32_t g = get(d);
        if (g <= d->cur) {
            d->free = kPushWords - d->cur;
            if (d->free < words) {
                word(d, kPushJump);
                if (g <= kPushSkips) {
                    if (d->put <= kPushSkips) put(d, kPushSkips + 1); // the engine would idle on the jump target
                    if (!wait_for(d, [](RivaDev* x) { return get(x) > kPushSkips; }, "wrap")) return;
                    g = get(d);
                }
                put(d, kPushSkips);
                d->cur = kPushSkips, d->free = g - (kPushSkips + 1);
            }
        } else {
            d->free = g - d->cur - 1;
        }
        if (d->free >= words || polls < kSpinPolls) continue;
        if (!d->ring || now_us(d) - start > kLockupUs) return lockup(d, "push buffer");
        sleep_ms(d, 1);
    }
}

void push(RivaDev* d, uint32_t subc, uint32_t mthd, const uint32_t* data, uint32_t n) {
    push_wait(d, n + 1);
    if (d->dead) return;
    word(d, push_hdr(subc, mthd, n));
    for (uint32_t i = 0; i < n; ++i) word(d, data[i]);
    d->free -= n + 1;
}

void push_kick(RivaDev* d) {
    if (d->cur != d->put && !d->dead) put(d, d->cur);
}

void riva_flush(FbDev* self) { push_kick(dev_of(self)); }

void riva_wait_idle(FbDev* self) {
    RivaDev* d = dev_of(self);
    push_kick(d);
    (void)wait_for(d, engine_idle, "idle");
}

static void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const RivaDev* d = dev_of(self);
    auto num = [&](const char* key, uint64_t v) {
        char s[24];
        int n = 0;
        do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        out.append(" ", 1), out.append(key, __builtin_strlen(key)), out.append("=", 1);
        while (n) out.append(&s[--n], 1);
    };
    num("kicks", d->kicks), num("words", d->words), num("triangles", d->triangles), num("fills", d->fills);
    num("blits", d->blits), num("clears_3d", d->clears_3d), num("lockups", d->lockups);
}

namespace {

void inst_w(RivaDev* d, uint32_t at, uint32_t v) { wr(d, kPramin + at, v); }
constexpr uint32_t obj_at(uint32_t i) { return kObjBase + 16 * i; }

// nvkm_ramht_hash with linear probing over the 512 entries
void ramht_insert(RivaDev* d, uint32_t handle, uint32_t ctx) {
    uint32_t h = 0;
    for (uint32_t v = handle; v; v >>= kRamhtBits) h ^= v & ((1u << kRamhtBits) - 1);
    for (uint32_t i = 0; i < 1u << kRamhtBits; ++i) {
        const uint32_t at = kRamht + ((h + i) & ((1u << kRamhtBits) - 1)) * 8;
        if (rd(d, kPramin + at + 4)) continue;
        inst_w(d, at, handle), inst_w(d, at + 4, ctx);
        return;
    }
}

// Objects with the context words the X driver precomputes, so that no method needs a software handler
void init_objects(RivaDev* d, uint32_t tnt1_bus) {
    for (uint32_t at = kRamht; at < kObjBase + 16 * kObjCount; at += 4) inst_w(d, at, 0);
    const uint32_t dma2d = (obj_at(kObjVram) >> 4) * 0x10001u;
    const uint32_t words[kObjCount][4] = {
        {kDmaDw0, d->vram - 1, kDmaRw, kDmaRw},
        {kObjFlags2d | cls_surf2d(d), 0, dma2d, 0},
        {kObjFlags2d | kClsRop, 0, 0, 0},
        {kObjFlags2d | kClsPattern, 2, 0, 0},
        {kObjFlags2d | kClsClip, 0, 0, 0},
        {kObjFlags2d | (d->chipset >= 0x11 ? kClsBlit10 : kClsBlit04), 0, dma2d, 0}, // GeForce 256 has the old one only
        {kObjFlags2d | kClsGdi, 2, 0, 0},
        {is_nv10(d) ? kClsSurf3d10 : kClsSurf3d04, 0, dma2d, 0},
        {is_nv10(d) ? kClsTri10 : kClsTri04, 0, dma2d, 0},
        // TNT1 reads its push buffer through PCI at the aperture's bus address
        {kDmaDw0 | 0x2u | (tnt1_bus ? 0x00020000u : 0u), kPushBytes - 1, (d->push_off + tnt1_bus) | kDmaRw, kDmaRw},
    };
    for (uint32_t i = 0; i < kObjCount; ++i) {
        for (uint32_t k = 0; k < 4; ++k) inst_w(d, obj_at(i) + 4 * k, words[i][k]);
        if (i == kObjPush || ((i == kObjSurf3d || i == kObjTri) && !d->has_3d)) continue;
        ramht_insert(d, kHandle + i, kCtxValid | (i == kObjVram ? 0u : kCtxGraph) | obj_at(i) >> 4);
    }
}

void init_pgraph(RivaDev* d) {
    if (!is_nv10(d)) {
        wr(d, kGrDebug0, 0x000001ff), wr(d, kGrDebug0, 0x1230c000);
        wr(d, kGrDebug1, 0x72111101), wr(d, kGrDebug2, 0x11d5f071);
        wr(d, kGrDebug3, 0x0004ff31), wr(d, kGrDebug3, 0x4004ff31);
        wr(d, kGrIntrEn, 0), wr(d, kGrIntr, ~0u);
        wr(d, kGrCtxCtl04, 0x10010100);
        wr(d, 0x400710, ~0u), wr(d, kGrFifo, 1);
        wr(d, 0x400810, 0), wr(d, 0x400608, ~0u);
    } else {
        wr(d, kGrDebug0, ~0u), wr(d, kGrDebug0, 0);
        wr(d, kGrIntrEn, 0), wr(d, kGrIntr, ~0u);
        wr(d, kGrCtxCtl10, 0x10010100);
        wr(d, 0x400714, ~0u), wr(d, kGrFifo, 1);
        wr(d, 0x400710, (rd(d, 0x400710) & 0x0007ff00u) | 0x00020100u);
        if (d->chipset < 0x20) {
            wr(d, kGrDebug1, 0x00118700), wr(d, kGrDebug2, 0x24e00810), wr(d, kGrDebug3, 0x55de0030);
            for (uint32_t i = 0; i < 32; ++i) wr(d, 0x400b00 + 4 * i, rd(d, kPfbTile + 4 * i));
            wr(d, 0x400640, 0), wr(d, 0x400644, 0), wr(d, 0x400684, d->vram - 1), wr(d, 0x400688, d->vram - 1);
            wr(d, 0x400810, 0), wr(d, 0x400608, ~0u);
        } else {
            wr(d, kGrDebug1, 0x00118700), wr(d, kGrDebug3, 0xf20e0431), wr(d, 0x400090, 0), wr(d, 0x40009c, 0x40);
            if (d->chipset >= 0x25) {
                wr(d, 0x400890, 0x00080000), wr(d, 0x400610, 0x304b1fb6), wr(d, 0x400b80, 0x18b82880);
                wr(d, 0x400b84, 0x44000000), wr(d, 0x400098, 0x40000080), wr(d, 0x400b88, 0xff);
            } else {
                wr(d, 0x400880, 0x00080000), wr(d, 0x400094, 5), wr(d, 0x400b80, 0x45caa208), wr(d, 0x400b84, 0x24000000);
                wr(d, 0x400098, 0x40), wr(d, 0x400750, 0x00e00038), wr(d, 0x400754, 0x30), wr(d, 0x400750, 0x00e10038), wr(d, 0x400754, 0x30);
            }
            for (uint32_t i = 0; i < 32; ++i) wr(d, 0x400900 + 4 * i, rd(d, kPfbTile + 4 * i)), wr(d, 0x406900 + 4 * i, rd(d, kPfbTile + 4 * i));
            wr(d, 0x4009a4, rd(d, kPfbCfg0)), wr(d, 0x4009a8, rd(d, kPfbCfg1));
            wr(d, 0x400750, 0x00ea0000), wr(d, 0x400754, rd(d, kPfbCfg0));
            wr(d, 0x400750, 0x00ea0004), wr(d, 0x400754, rd(d, kPfbCfg1));
            wr(d, 0x400820, 0), wr(d, 0x400824, 0), wr(d, 0x400864, d->vram - 1), wr(d, 0x400868, d->vram - 1);
            wr(d, 0x400b20, 0), wr(d, 0x400b04, ~0u);
        }
    }
    wr(d, kGrClipMinX, 0), wr(d, kGrClipMinY, 0), wr(d, kGrClipMaxX, 0x7fff), wr(d, kGrClipMaxY, 0x7fff);
}

// Channel 0 in DMA mode, fetching from the push buffer object
void init_pfifo(RivaDev* d) {
    wr(d, kFifoCaches, 0), wr(d, kFifoMode, 1);
    wr(d, kCache1Push0, 0), wr(d, kCache1Pull0, 0);
    wr(d, kCache1Push1, kPush1Dma);
    wr(d, kCache1DmaPut, 0), wr(d, kCache1DmaGet, 0);
    wr(d, kCache1DmaInstance, obj_at(kObjPush) >> 4);
    wr(d, kCache0Push0, 0), wr(d, kCache0Pull0, 0);
    wr(d, kFifoRamht, kRamhtReg), wr(d, kFifoRamfc, kRamfcReg), wr(d, kFifoRamro, kRamroReg);
    wr(d, kFifoSize, 0xffff), wr(d, kCache1Hash, 0xffff);
    wr(d, kFifoIntrEn, 0), wr(d, kFifoIntr, ~0u);
    wr(d, kCache0Pull1, 1), wr(d, kCache1DmaCtl, 0), wr(d, kCache1Engine, 0);
    wr(d, kCache1DmaFetch, kFetch32);
    wr(d, kCache1DmaPush, 1), wr(d, kCache1Push0, 1), wr(d, kCache1Pull0, 1), wr(d, kCache1Pull0 + 4, 1);
    wr(d, kFifoCaches, 1);
}

} // namespace

// Objects bound to their subchannels and the 2D state that stays: plane mask pattern, raster operation
void init_channel(RivaDev* d) {
    for (uint32_t i = 0; i < kPushSkips; ++i) d->base.pixels[(d->push_off >> 2) + i] = 0;
    d->put = d->cur = kPushSkips, d->free = kPushWords - d->cur;
    d->clip = ~0u, d->surf2d_valid = false, d->pat_fmt = d->gdi_fmt = d->pat_color1 = 0;
    static constexpr uint32_t kBind[] = {kObjSurf2d, kObjRop, kObjPattern, kObjClip, kObjSurf3d, kObjBlit, kObjGdi, kObjTri};
    for (uint32_t s = 0; s < 8; ++s)
        if ((kBind[s] != kObjSurf3d && kBind[s] != kObjTri) || d->has_3d) push1(d, s, kMthdObject, kHandle + kBind[s]);
    push1(d, kScRop, kRopRop, kRopMasked);
    const uint32_t pat[] = {2, 0, 1, 0, ~0u, ~0u, ~0u}; // LE mono, 8x8, mono, colour 0, colour 1, all ones
    push(d, kScPattern, kPatMonoFmt, pat, 7);
    push1(d, kScGdi, kGdiMonoFmt, 2);
    if (d->has_3d) { // video memory for both buffers and textures, the 3D surfaces of the triangle
        const uint32_t dma[3] = {kHandle + kObjVram, kHandle + kObjVram, kHandle + kObjSurf3d};
        push(d, kScSurf3d, kS3DmaColor, dma, 2);
        push(d, kScTri, kTriDmaA, dma, 3);
    }
    push_kick(d);
}

// Engine, channel and hooks of a card whose chipset, memory and apertures are known
void init_card(RivaDev* d, uint32_t tnt1_bus) {
    wr(d, kPmcIntrEn, 0);
    wr(d, kPmcEnable, 0xffff00ffu), wr(d, kPmcEnable, 0xffffffffu);
    wr(d, kPtimerNum, 8), wr(d, kPtimerDen, 3), wr(d, kPtimerIntrEn, 0), wr(d, kPtimerIntr, ~0u);
    if (d->chipset >= 0x10)
        for (uint32_t i = 0; i < 8; ++i) wr(d, kPfbTile + 16 * i, 0), wr(d, kPfbTile + 4 + 16 * i, d->vram - 1);
    init_objects(d, tnt1_bus);
    init_pgraph(d);
    init_pfifo(d);
    init_channel(d);

    d->base.vram_bytes = vram_usable(d);
    d->base.hw_present = d->base.hw_2d_accel = true;
    d->base.hw_3d_accel = d->has_3d;
    d->base.hw_status = hw_status;
    d->base.hw_flush = riva_flush, d->base.hw_wait_idle = riva_wait_idle;
    d->base.hw_set_mode = riva_hw_set_mode, d->base.hw_set_scanout = riva_hw_set_scanout;
    d->base.scanout_align = 4096;
    d->base.depths = kDepth8 | kDepth15 | kDepth16 | kDepth32; // the CRTC scans no packed 24 bit pixels
    init_2d(d->base);
    if (d->has_3d) init_pipe(d->base);
    riva_wait_idle(&d->base); // the channel runs
    init_tiles(d);
}

} // namespace fb::riva

namespace fb {
using namespace riva;

// TNT (NV04), TNT2 (NV05), GeForce 256/2/4 MX (NV1x) and GeForce 3/4 Ti (NV2x, 2D only); others return nullptr
FbDev* probe_nv_riva_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    const uintptr_t regs = abi::pci_bar_va(p, 0), fb_va = abi::pci_bar_va(p, 1);
    if (!regs || !fb_va || p.bar[0].map_size < (16u << 20)) return nullptr;
    const uint32_t boot0 = r32(regs, kPmcBoot0);
    uint32_t chipset = 0;
    if (boot0 & 0x1f000000u) chipset = (boot0 & 0x1ff00000u) >> 20;
    else if ((boot0 & 0xff00fff0u) == 0x20004000u) chipset = boot0 & 0x00f00000u ? 0x05 : 0x04;
    if (chipset < 0x04 || chipset > 0x2f || chipset == 0x1a || chipset == 0x1f) return nullptr; // nForce: memory from the host bridge
    RivaDev& d = g_riva;
    d = RivaDev{};
    d.ring = &ring, d.regs = regs, d.chipset = chipset, d.base.name = "nv-riva";
    d.has_3d = chipset < 0x20;
    const uint32_t pfb = r32(regs, kPfbBoot0), strap = r32(regs, kPextdevBoot0);
    if (chipset < 0x10) {
        static constexpr uint32_t kMb[4] = {32, 4, 8, 16};
        d.vram = (pfb & 0x100u ? ((pfb >> 12 & 15u) * 2 + 2) : kMb[pfb & 3u]) << 20;
    } else {
        d.vram = r32(regs, kPfbSize) & 0xfff00000u;
    }
    d.crystal = strap & 0x40u ? 14318 : 13500;
    const uint32_t impl = p.device & 0x0ff0u;
    if ((impl == 0x0170 || impl == 0x0180 || impl >= 0x0250) && (strap & (1u << 22))) d.crystal = 27000;
    if (p.bar[1].map_size < d.vram) d.vram = static_cast<uint32_t>(p.bar[1].map_size);
    if (d.vram < (4u << 20)) return nullptr;
    d.push_off = d.vram - kRaminReserve - kPushBytes;
    d.scratch_off = d.push_off - kScratchBytes, d.cursor_off = d.scratch_off - kCursorBytes;
    usr::KlogLine(ring).s("[riva] NV").x(chipset, 2).s(" (").x(p.device, 4).s("), ").u(d.vram >> 20).s(" MB, crystal ").u(d.crystal).s(" kHz")
        .s(d.has_3d ? "" : ", 2D only");

    d.base.pixels = reinterpret_cast<volatile uint32_t*>(fb_va);
    init_card(&d, (p.device & 0x0fffu) == 0x0020 ? static_cast<uint32_t>(p.bar[1].addr) : 0u);
    if (!riva_display_init(&d)) return nullptr;
    return &d.base;
}

} // namespace fb
