// Samsung MAGIC Station II: 82077 floppy disk controller on the 82380 DMA channel 0
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "common/mem.h"
#include "drivers/floppy/fdc.h"
#include "drivers/magicst2_dma.h"
#include "usr/usr.h"

// Register n is at 8 * n. The data phase always runs by DMA through the buffer SRAM, as in the firmware
// and the Linux port (asm/floppy.h); the firmware knows drive 0 only.

namespace blk {
namespace {

constexpr uint32_t kRegShift = 3u, kRegBytes = 8u << kRegShift;
constexpr uint8_t  kStepMs = 4u, kFifoThreshold = 3u; // SPECIFY and CONFIGURE of the firmware

struct Magicst2Fdc {
    FdcBus            bus{};
    volatile uint8_t* mmio = nullptr;
    magicst2::Dma     dma{};
};

inline Magicst2Fdc& of(FdcBus* bus) { return *reinterpret_cast<Magicst2Fdc*>(bus); }

uint8_t reg_rd(FdcBus* bus, uint8_t reg) { return of(bus).mmio[static_cast<uint32_t>(reg) << kRegShift]; }
void reg_wr(FdcBus* bus, uint8_t reg, uint8_t v) { of(bus).mmio[static_cast<uint32_t>(reg) << kRegShift] = v; }

void dma_start(FdcBus* bus, bool to_device, const uint8_t* data, uint32_t bytes) {
    magicst2::Dma& dma = of(bus).dma;
    if (to_device) dma.to_sram(magicst2::kSramFloppy, data, bytes);
    blk_mb();
    dma.start(magicst2::kSramFloppy, bytes, to_device);
}

uint32_t dma_end(FdcBus* bus, bool to_device, uint8_t* data, uint32_t bytes) {
    magicst2::Dma& dma = of(bus).dma;
    dma.stop();
    const uint32_t left = dma.residue();
    const uint32_t moved = left < bytes ? bytes - left : 0u;
    blk_mb();
    if (!to_device && data) dma.from_sram(data, magicst2::kSramFloppy, moved);
    return moved;
}

void release(FdcBus* bus, abi::IoRing&) { usr::destroy(&of(bus)); }

} // namespace

BlkDev* probe_floppy_magicst2(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va || dev.mmio_size < kRegBytes) return nullptr;
    usr::init_heap(&ring);
    Magicst2Fdc* fdc = usr::make<Magicst2Fdc>();
    if (!fdc) return nullptr;
    if (!fdc->dma.attach(ring, magicst2::kDmaFloppy) || fdc->dma.sram_bytes() <= magicst2::kSramFloppy) {
        usr::KlogLine(ring).s("floppy: no 82380 DMA");
        usr::destroy(fdc);
        return nullptr;
    }
    const uint32_t room = fdc->dma.sram_bytes() - magicst2::kSramFloppy;
    fdc->mmio = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(dev.mmio_va));
    fdc->bus.rd = reg_rd;
    fdc->bus.wr = reg_wr;
    fdc->bus.dma_start = dma_start;
    fdc->bus.dma_end = dma_end;
    fdc->bus.release = release;
    fdc->bus.dma_bytes = room < magicst2::kSramFloppyBytes ? room : magicst2::kSramFloppyBytes;
    fdc->bus.irq = dev.irq;
    fdc->bus.step_ms = kStepMs;
    fdc->bus.fifo_threshold = kFifoThreshold;
    return attach_floppy(ring, &fdc->bus, 0);
}

} // namespace blk
