// Legacy x86 ISA Floppy Disk Controller (82077AA / uPD765) block driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "common/read_all.h"
#include "drivers/blk_drv.h"
#include "usr/usr.h"

// Supports standard PC primary FDC at 0x3F0 (IRQ 6, ISA DMA channel 2) with
// CMOS drive type detection (360K, 720K, 1.2M, 1.44M, 2.88M).

namespace blk {

#if defined(__x86_64__) || defined(__i386__)
namespace {

// Primary FDC I/O ports
constexpr uint16_t kFdcDor  = 0x3F2u; // Digital Output Register
constexpr uint16_t kFdcMsr  = 0x3F4u; // Main Status Register (R)
constexpr uint16_t kFdcFifo = 0x3F5u; // Data FIFO (R/W)
constexpr uint16_t kFdcCcr  = 0x3F7u; // Configuration Control Register (W)

// MSR bits
constexpr uint8_t kMsrRqm   = 0x80u; // Data register ready
constexpr uint8_t kMsrDio   = 0x40u; // 1 = FDC->CPU, 0 = CPU->FDC
constexpr uint8_t kMsrExm   = 0x20u; // Non-DMA execution phase
constexpr uint8_t kMsrBusy  = 0x10u; // Command in progress

// DOR bits
constexpr uint8_t kDorReset  = 0x04u; // 1 = normal, 0 = reset
constexpr uint8_t kDorIrqDma = 0x08u; // Enable IRQ + DMA
constexpr uint8_t kDorMotor0 = 0x10u; // Drive 0 motor on

// FDC commands
constexpr uint8_t kCmdSpecify     = 0x03u;
constexpr uint8_t kCmdWriteData   = 0xC5u; // MT | MFM | Write
constexpr uint8_t kCmdReadData    = 0xE6u; // MT | MFM | SK | Read
constexpr uint8_t kCmdRecalibrate = 0x07u;
constexpr uint8_t kCmdSenseInt    = 0x08u;
constexpr uint8_t kCmdSeek        = 0x0Fu;
constexpr uint8_t kCmdVersion     = 0x10u;
constexpr uint8_t kCmdConfigure   = 0x13u;

// ISA 8-bit DMA controller ports (Channel 2 = Floppy)
constexpr uint16_t kDmaCh2Addr  = 0x04u;
constexpr uint16_t kDmaCh2Count = 0x05u;
constexpr uint16_t kDmaMask     = 0x0Au;
constexpr uint16_t kDmaMode     = 0x0Bu;
constexpr uint16_t kDmaClearFf  = 0x0Cu;
constexpr uint16_t kDmaCh2Page  = 0x81u;

constexpr uint64_t kIsaDmaLimit = 0x01000000ULL; // 16 MiB (24-bit ISA DMA)

inline uint8_t inb(uint16_t port) {
    uint8_t v = 0;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline void outb(uint16_t port, uint8_t v) {
    asm volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}

struct FloppyGeom {
    uint16_t cyls;
    uint8_t  heads;
    uint8_t  spt;
    uint8_t  gap3;
    uint8_t  rate; // CCR value: 0=500kbps, 1=300kbps, 2=250kbps, 3=1Mbps
};

bool geometry_for_cmos(uint8_t cmos_type, FloppyGeom* out) {
    switch (cmos_type) {
        case 1: *out = {40, 2, 9,  0x2Au, 2u}; return true; // 360 KB 5.25"
        case 2: *out = {80, 2, 15, 0x1Bu, 0u}; return true; // 1.2 MB 5.25"
        case 3: *out = {80, 2, 9,  0x2Au, 2u}; return true; // 720 KB 3.5"
        case 4: *out = {80, 2, 18, 0x1Bu, 0u}; return true; // 1.44 MB 3.5"
        case 5: *out = {80, 2, 36, 0x1Bu, 3u}; return true; // 2.88 MB 3.5"
        default: return false;
    }
}

struct FloppyDev {
    BlkDev     base{};
    FloppyGeom geom{};
    uint32_t   total_sectors = 0;
    uint8_t    drive = 0;
    uint8_t    cur_cyl = 0xFFu;
    bool       motor_on = false;
    bool       use_dma = false;
    DmaMem     dma{};
};

bool fdc_write_byte(abi::IoRing& ring, uint8_t val) {
    const bool ready = wait_done(ring, nullptr, 250u, [&] {
        return (inb(kFdcMsr) & (kMsrRqm | kMsrDio)) == kMsrRqm;
    });
    if (!ready) return false;
    outb(kFdcFifo, val);
    return true;
}

bool fdc_read_byte(abi::IoRing& ring, uint8_t* out) {
    const bool ready = wait_done(ring, nullptr, 250u, [&] {
        return (inb(kFdcMsr) & (kMsrRqm | kMsrDio)) == (kMsrRqm | kMsrDio);
    });
    if (!ready) return false;
    *out = inb(kFdcFifo);
    return true;
}

bool fdc_wait_irq(FloppyDev* f, abi::IoRing& ring, uint32_t ms) {
    if (f->base.irq.usable()) {
        const abi::Sqe wait = usr::make_sqe(abi::OpCode::kIrqWait, f->base.irq.id, 0, 0, ms, 0);
        int32_t r;
        while ((r = usr::ring_call(ring, wait)) == abi::kErrAgain) {}
        if (r > 0) {
            ++f->base.irq.wakeups;
            f->base.irq.missed = 0;
            return true;
        }
        if (r == 0) ++f->base.irq.missed;
        if (r < 0) f->base.irq.missed = ~0u;
    }
    // Polling fallback: wait for FDC to report RQM=1 (result ready) or not busy
    return wait_done(ring, nullptr, ms, [&] {
        const uint8_t msr = inb(kFdcMsr);
        return (msr & kMsrRqm) != 0u && ((msr & kMsrDio) != 0u || (msr & kMsrBusy) == 0u);
    });
}

bool fdc_sense_int(abi::IoRing& ring, uint8_t* st0, uint8_t* pcn) {
    if (!fdc_write_byte(ring, kCmdSenseInt)) return false;
    return fdc_read_byte(ring, st0) && fdc_read_byte(ring, pcn);
}

void fdc_motor(FloppyDev* f, abi::IoRing& ring, bool on) {
    if (f->motor_on == on) return;
    const uint8_t dor = static_cast<uint8_t>(kDorReset | (f->use_dma ? kDorIrqDma : 0u) | (f->drive & 3u) |
                                             (on ? static_cast<uint8_t>(kDorMotor0 << (f->drive & 3u)) : 0u));
    outb(kFdcDor, dor);
    f->motor_on = on;
    if (on) usr::sleep_ms(ring, 50u); // allow spindle spin-up
}

bool fdc_recalibrate(FloppyDev* f, abi::IoRing& ring) {
    fdc_motor(f, ring, true);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!fdc_write_byte(ring, kCmdRecalibrate) || !fdc_write_byte(ring, f->drive)) return false;
        (void)fdc_wait_irq(f, ring, 1500u);
        uint8_t st0 = 0, pcn = 0;
        if (!fdc_sense_int(ring, &st0, &pcn)) return false;
        if ((st0 & 0x20u) != 0u && pcn == 0u) {
            f->cur_cyl = 0u;
            return true;
        }
    }
    return false;
}

bool fdc_seek(FloppyDev* f, abi::IoRing& ring, uint8_t cyl, uint8_t head) {
    if (f->cur_cyl == cyl) return true;
    fdc_motor(f, ring, true);
    if (!fdc_write_byte(ring, kCmdSeek) ||
        !fdc_write_byte(ring, static_cast<uint8_t>((head << 2) | (f->drive & 3u))) ||
        !fdc_write_byte(ring, cyl)) {
        return false;
    }
    (void)fdc_wait_irq(f, ring, 1500u);
    uint8_t st0 = 0, pcn = 0;
    if (!fdc_sense_int(ring, &st0, &pcn)) return false;
    if ((st0 & 0x20u) == 0u || pcn != cyl) return false;
    f->cur_cyl = cyl;
    return true;
}

bool fdc_reset(FloppyDev* f, abi::IoRing& ring) {
    outb(kFdcDor, 0x00u);
    f->motor_on = false;
    f->cur_cyl = 0xFFu;
    usr::sleep_ms(ring, 5u);
    outb(kFdcDor, static_cast<uint8_t>(kDorReset | (f->use_dma ? kDorIrqDma : 0u) | (f->drive & 3u)));
    (void)fdc_wait_irq(f, ring, 1000u);
    for (int i = 0; i < 4; ++i) {
        uint8_t st0 = 0, pcn = 0;
        (void)fdc_sense_int(ring, &st0, &pcn);
    }
    outb(kFdcCcr, f->geom.rate);

    // Check 82077AA version; enable implied seek + FIFO if supported
    uint8_t ver = 0;
    if (fdc_write_byte(ring, kCmdVersion) && fdc_read_byte(ring, &ver) && ver == 0x90u) {
        (void)fdc_write_byte(ring, kCmdConfigure);
        (void)fdc_write_byte(ring, 0x00u);
        (void)fdc_write_byte(ring, 0x57u); // implied seek=1, FIFO enabled, poll disabled, threshold=8
        (void)fdc_write_byte(ring, 0x00u);
    }

    // SPECIFY: SRT=8ms (0x8), HUT=240ms (0xF), HLT=10ms (0x05), ND=0 (DMA) or ND=1 (PIO)
    const uint8_t hlt_nd = static_cast<uint8_t>(0x0Au | (f->use_dma ? 0u : 1u));
    if (!fdc_write_byte(ring, kCmdSpecify) || !fdc_write_byte(ring, 0x8Fu) || !fdc_write_byte(ring, hlt_nd)) {
        return false;
    }
    return fdc_recalibrate(f, ring);
}

void fdc_program_dma(uint32_t pa, uint16_t bytes, bool is_write) {
    const uint16_t count = static_cast<uint16_t>(bytes - 1u);
    outb(kDmaMask, 0x06u); // Mask channel 2 (0x04 | 2)
    outb(kDmaClearFf, 0xFFu);
    // Single transfer, address increment, non-auto-init: 0x46 = write-to-RAM (floppy read), 0x4A = read-from-RAM (floppy write)
    outb(kDmaMode, is_write ? 0x4Au : 0x46u);
    outb(kDmaCh2Page, static_cast<uint8_t>((pa >> 16) & 0xFFu));
    outb(kDmaCh2Addr, static_cast<uint8_t>(pa & 0xFFu));
    outb(kDmaCh2Addr, static_cast<uint8_t>((pa >> 8) & 0xFFu));
    outb(kDmaClearFf, 0xFFu);
    outb(kDmaCh2Count, static_cast<uint8_t>(count & 0xFFu));
    outb(kDmaCh2Count, static_cast<uint8_t>((count >> 8) & 0xFFu));
    outb(kDmaMask, 0x02u); // Unmask channel 2
}

bool fdc_rw_one(FloppyDev* f, abi::IoRing& ring, uint64_t lba, bool is_write, uint8_t* buf) {
    if (lba >= f->total_sectors) return false;
    const uint32_t spt = f->geom.spt;
    const uint32_t heads = f->geom.heads;
    const uint8_t cyl  = static_cast<uint8_t>(lba / (heads * spt));
    const uint8_t head = static_cast<uint8_t>((lba / spt) % heads);
    const uint8_t sec  = static_cast<uint8_t>((lba % spt) + 1u);

    for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt > 0) (void)fdc_recalibrate(f, ring);
        fdc_motor(f, ring, true);
        if (!fdc_seek(f, ring, cyl, head)) continue;

        if (f->use_dma) {
            if (is_write && buf) __builtin_memcpy(reinterpret_cast<void*>(f->dma.va), buf, 512u);
            fdc_program_dma(static_cast<uint32_t>(f->dma.pa), 512u, is_write);
            blk_mb();
        }

        const uint8_t cmd = is_write ? kCmdWriteData : kCmdReadData;
        const bool sent =
            fdc_write_byte(ring, cmd) &&
            fdc_write_byte(ring, static_cast<uint8_t>((head << 2) | (f->drive & 3u))) &&
            fdc_write_byte(ring, cyl) &&
            fdc_write_byte(ring, head) &&
            fdc_write_byte(ring, sec) &&
            fdc_write_byte(ring, 2u) && // 512 bytes/sector
            fdc_write_byte(ring, f->geom.spt) &&
            fdc_write_byte(ring, f->geom.gap3) &&
            fdc_write_byte(ring, 0xFFu);
        if (!sent) continue;

        if (f->use_dma) {
            (void)fdc_wait_irq(f, ring, 2000u);
        } else {
            // Non-DMA PIO transfer: transfer 512 bytes while MSR.EXM is set
            bool pio_ok = true;
            for (size_t b = 0; b < 512u; ++b) {
                uint8_t msr = 0;
                const bool ready = wait_done(ring, nullptr, 500u, [&] {
                    msr = inb(kFdcMsr);
                    return (msr & kMsrRqm) != 0u;
                });
                if (!ready || (msr & kMsrExm) == 0u) {
                    pio_ok = false;
                    break;
                }
                if (is_write) {
                    outb(kFdcFifo, buf ? buf[b] : 0u);
                } else {
                    const uint8_t v = inb(kFdcFifo);
                    if (buf) buf[b] = v;
                }
            }
            if (!pio_ok) continue;
        }

        uint8_t res[7]{};
        bool got_res = true;
        for (int i = 0; i < 7; ++i) {
            if (!fdc_read_byte(ring, &res[i])) {
                got_res = false;
                break;
            }
        }
        blk_mb();
        if (got_res && (res[0] & 0xC0u) == 0u) {
            if (f->use_dma && !is_write && buf) {
                __builtin_memcpy(buf, reinterpret_cast<const void*>(f->dma.va), 512u);
            }
            return true;
        }
    }
    return false;
}

bool floppy_read(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) {
    auto* f = reinterpret_cast<FloppyDev*>(self);
    if (!out_buf || len == 0 || (len & 511u) != 0) return false;
    const size_t nsec = len / 512u;
    for (size_t i = 0; i < nsec; ++i) {
        if (!fdc_rw_one(f, ring, sector + i, false, reinterpret_cast<uint8_t*>(out_buf + i * 512u))) return false;
    }
    return true;
}

bool floppy_write(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) {
    auto* f = reinterpret_cast<FloppyDev*>(self);
    if (!in_buf || len == 0 || (len & 511u) != 0) return false;
    const size_t nsec = len / 512u;
    for (size_t i = 0; i < nsec; ++i) {
        if (!fdc_rw_one(f, ring, sector + i, true, const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(in_buf + i * 512u)))) return false;
    }
    return true;
}

void floppy_release(BlkDev* self, abi::IoRing& ring) {
    auto* f = reinterpret_cast<FloppyDev*>(self);
    fdc_motor(f, ring, false);
    f->dma.free(ring);
    usr::free(f);
}

bool isa_has_fdc(abi::IoRing& ring) {
    usr::Vec<char> isa;
    if (!usr::read_all(ring, "/dev/isa", isa) || isa.size() < 9u) return false;
    const char* p = isa.data();
    const size_t n = isa.size();
    for (size_t i = 0; i + 7u <= n; ++i) {
        if (__builtin_memcmp(p + i, "PNP0700", 7) == 0) return true;
        if (i + 9u <= n && __builtin_memcmp(p + i, "fdc-82077", 9) == 0) return true;
    }
    return false;
}

} // namespace

BlkDev* probe_floppy_isa(abi::IoRing& ring) {
    if (!isa_has_fdc(ring)) return nullptr;

    // Request x86 I/O port privilege via TSS I/O bitmap
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, 5, 242)) != 0) return nullptr;

    // Quick bus presence check before claiming IRQ or resetting controller
    if (inb(kFdcMsr) == 0xFFu) return nullptr;

    FloppyGeom geom{};
    (void)geometry_for_cmos(4u, &geom); // Default 1.44 MB 3.5" (80x2x18)

    usr::init_heap(&ring);
    auto* f = static_cast<FloppyDev*>(usr::malloc(sizeof(FloppyDev)));
    if (!f) return nullptr;
    new (f) FloppyDev{};
    f->geom = geom;
    f->drive = 0u;
    f->total_sectors = static_cast<uint32_t>(geom.cyls) * geom.heads * geom.spt;

    // Try to allocate a 24-bit (<16 MiB) ISA DMA buffer; fall back to FDC Non-DMA PIO if low RAM is full
    uint64_t dma_va64 = 0, dma_pa64 = 0;
    abi::Sqe dsq = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, 4096u, abi::kDmaIsa, 101);
    dsq.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa64);
    dsq.aux[1] = reinterpret_cast<uintptr_t>(&dma_va64);
    if (usr::ring_call(ring, dsq) == 0 && dma_pa64 != 0 && dma_va64 != 0 &&
        dma_pa64 + 4096u <= kIsaDmaLimit &&
        ((dma_pa64 ^ (dma_pa64 + 511u)) & ~0xFFFFULL) == 0ULL) {
        f->dma.va = static_cast<uintptr_t>(dma_va64);
        f->dma.pa = dma_pa64;
        f->dma.bytes = 4096u;
        f->use_dma = true;
    } else if (dma_va64) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kUnmap, 0, static_cast<uintptr_t>(dma_va64), 4096u, 0, 101));
    }

    f->base.name = "floppy-fdc";
    f->base.max_dma_bytes = 512u;
    f->base.max_copy_bytes = 512u;
    f->base.dma32 = true;
    f->base.read_sector = floppy_read;
    f->base.write_sector = floppy_write;
    f->base.release = floppy_release;
    if (f->use_dma) f->base.irq.claim(ring, 6u);

    if (!fdc_reset(f, ring)) {
        floppy_release(&f->base, ring);
        return nullptr;
    }
    // Verify media is actually present by reading sector 0 (avoids attaching an empty drive)
    uint8_t sec0[512]{};
    if (!fdc_rw_one(f, ring, 0u, false, sec0)) {
        floppy_release(&f->base, ring);
        return nullptr;
    }
    // Keep motor off while idle after successful probe
    fdc_motor(f, ring, false);
    return &f->base;
}

#else

BlkDev* probe_floppy_isa(abi::IoRing&) { return nullptr; }

#endif

} // namespace blk
