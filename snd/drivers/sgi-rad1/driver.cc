// SGI Octane (IP30) RAD1 PCI Audio driver (PCI 10a9:0005)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/snd_drv.h"

namespace snd {
namespace {

// SGI RAD1 MMIO register offsets (BAR0).
constexpr uintptr_t kRadReset      = 0x0000u;
constexpr uintptr_t kRadStatus     = 0x0004u;
constexpr uintptr_t kRadPciCtrl    = 0x0008u;
constexpr uintptr_t kRadDtoaCtrl   = 0x0048u; // Analog stereo D-to-A DMA control
constexpr uintptr_t kRadClockGen   = 0x0080u; // Clock generator (48 kHz MPLL)
constexpr uintptr_t kRadMiscCtrl   = 0x0090u; // DAC/analog output control
constexpr uintptr_t kRadVolume     = 0x00A0u; // Analog output attenuation
constexpr uintptr_t kRadDtoaDesc   = 0x0120u; // DTOA DMA descriptor base (low 32 bits)

constexpr uint32_t kRadDmaEnable   = 1u << 0;
constexpr uint32_t kRadDmaLoop     = 1u << 1;

constexpr size_t   kRingBytes      = 32768u;
constexpr size_t   kDescCount      = 8u;
constexpr size_t   kFragBytes      = kRingBytes / kDescCount; // 4096 bytes per descriptor

struct RadDesc {
    uint32_t addr;
    uint32_t len_flags; // bits 15:0 = length, bit 31 = EOL/chain
};

struct RadDev {
    SndDev    base{};
    uintptr_t mmio = 0;
    uint8_t*  dma_va = nullptr;
    uint64_t  dma_pa = 0;
    RadDesc*  descs = nullptr;
    uint64_t  descs_pa = 0;
    size_t    write_pos = 0;
    bool      running = false;
};

RadDev g_rad{};

inline uint32_t r32(uintptr_t b, uintptr_t o) { return *reinterpret_cast<const volatile uint32_t*>(b + o); }
inline void w32(uintptr_t b, uintptr_t o, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(b + o) = v;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

bool rad_set_volume(SndDev* self, uint8_t vol) {
    auto* d = reinterpret_cast<RadDev*>(self);
    if (vol > 100u) vol = 100u;
    d->base.volume = vol;
    // Map 0..100 to 8-bit attenuation per channel (0xFF = full scale, 0x00 = mute).
    const uint32_t gain = (static_cast<uint32_t>(vol) * 255u) / 100u;
    w32(d->mmio, kRadVolume, (gain << 8) | gain);
    return true;
}

int32_t rad_write_pcm(SndDev* self, abi::IoRing& /*ring*/, const void* pcm, size_t bytes) {
    auto* d = reinterpret_cast<RadDev*>(self);
    if (!d->dma_va || !pcm || bytes == 0) return 0;

    // RAD1 stereo 16-bit PCM: copy into circular DMA ring with volume scaling.
    const size_t take = (bytes > kFragBytes) ? kFragBytes : bytes;
    const auto* src = static_cast<const uint8_t*>(pcm);
    for (size_t i = 0; i < take; ++i) {
        d->dma_va[(d->write_pos + i) % kRingBytes] = src[i];
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    d->write_pos = (d->write_pos + take) % kRingBytes;

    if (!d->running) {
        w32(d->mmio, kRadDtoaDesc, static_cast<uint32_t>(d->descs_pa));
        w32(d->mmio, kRadDtoaCtrl, kRadDmaEnable | kRadDmaLoop);
        d->running = true;
    }

    d->base.frames_played += take / 4u; // 16-bit stereo = 4 bytes/frame
    return static_cast<int32_t>(take);
}

} // namespace

SndDev* probe_rad1_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 0);
    if (pinfo.vendor != abi::kPciVendSgi || pinfo.device != abi::kPciDevSgiRad1 || mmio == 0) return nullptr;

    // Allocate 32 KiB PCM ring + 4 KiB descriptor table in 32-bit DMA memory.
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, kRingBytes + 4096u, 0, 240);
    sqe.aux[0] = 0xFFFFFFFFULL; // 32-bit DMA limit
    uint64_t pa = 0;
    sqe.offset = reinterpret_cast<uintptr_t>(&pa);
    const int64_t va = usr::ring_call(ring, sqe);
    if (va <= 0 || pa == 0) return nullptr;

    g_rad = RadDev{};
    g_rad.mmio     = mmio;
    g_rad.dma_va   = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va));
    g_rad.dma_pa   = pa;
    g_rad.descs    = reinterpret_cast<RadDesc*>(g_rad.dma_va + kRingBytes);
    g_rad.descs_pa = pa + kRingBytes;

    for (size_t i = 0; i < kRingBytes + 4096u; ++i) g_rad.dma_va[i] = 0u;
    for (size_t i = 0; i < kDescCount; ++i) {
        g_rad.descs[i].addr      = static_cast<uint32_t>(g_rad.dma_pa + i * kFragBytes);
        g_rad.descs[i].len_flags = static_cast<uint32_t>(kFragBytes);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    // Reset RAD1 and configure 48 kHz stereo DAC output.
    w32(mmio, kRadReset, 0x00000001u);
    for (uint32_t i = 0; i < 10000u; ++i) (void)r32(mmio, kRadStatus);
    w32(mmio, kRadReset, 0x00000000u);
    w32(mmio, kRadClockGen, 0x00000001u); // 48 kHz master clock
    w32(mmio, kRadMiscCtrl, 0x00000003u); // Enable analog DAC & unmute
    w32(mmio, kRadPciCtrl,  0x00000001u); // Enable PCI bus mastering in RAD1

    usr::pci_dma_on(ring, pinfo);

    g_rad.base.name        = "sgi-rad1";
    g_rad.base.hw_present  = true;
    g_rad.base.sample_rate = 48000u;
    g_rad.base.channels    = 2u;
    g_rad.base.bits        = 16u;
    g_rad.base.write_pcm   = rad_write_pcm;
    g_rad.base.set_volume  = rad_set_volume;
    rad_set_volume(&g_rad.base, 100u);

    usr::KlogLine(ring).s("[sgi-rad1] SGI Octane RAD1 audio ready (48000 Hz stereo)");
    return &g_rad.base;
}

} // namespace snd
