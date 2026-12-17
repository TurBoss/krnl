// Block device driver interface and probe declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "abi/pci.h"
#include "common/pci_client.h"
#include "common/ring_client.h"
#include "common/vec.h"

namespace blk {

struct DirectReq {
    bool     is_write;
    uint64_t sector;
    uint64_t phys_buf;
    uint32_t byte_len;
    uint32_t req_id;
};

struct SgSeg {
    uint64_t phys_addr;
    uint32_t byte_len;
};

// Interrupt of a controller; one that is not delivered is found out, and the waits go on without it.
struct IrqLine {
    uint32_t id = 0;
    uint32_t wakeups = 0;
    uint32_t missed = 0; // requests in a row that ended without their interrupt

    void claim(abi::IoRing& ring, uint32_t irq) {
        if (irq && usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, irq, 0, 0, 0, 0)) == 0) id = irq;
    }
    bool usable() const { return id != 0 && missed < 4u; }
};

struct BlkDev {
    const char* name = nullptr;
    IrqLine irq;
    uint32_t pci_bdf = 0; // set when bound in /dev/pci
    uint32_t usb_id = 0;  // device of the USB service, which can be unplugged
    uint32_t max_dma_bytes = 4096u;
    uint32_t max_copy_bytes = 512u; // largest read_sector/write_sector, a multiple of 512

    bool (*read_sector)(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) = nullptr;
    bool (*write_sector)(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) = nullptr;
    bool (*io_direct_batch)(BlkDev* self, abi::IoRing& ring, const DirectReq* reqs, size_t count) = nullptr;
    bool (*io_direct_sg)(BlkDev* self, abi::IoRing& ring, bool is_write, uint64_t sector, const SgSeg* segs, size_t seg_count) = nullptr;
    // Quiesces the controller and frees the instance when the device is handed back unused.
    void (*release)(BlkDev* self, abi::IoRing& ring) = nullptr;
};

inline uint32_t g_blk_dma_slot = 0;

inline uintptr_t blk_dma_va_base(uint32_t slot) {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return 0x0000001000110000ULL + static_cast<uintptr_t>(slot) * 0x20000ULL;
#else
    return 0x10110000U + static_cast<uintptr_t>(slot) * 0x20000U;
#endif
}

inline uintptr_t blk_dma_va_base() {
    return blk_dma_va_base(g_blk_dma_slot++);
}

inline void blk_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

// Limit of one request: a drive may take 10 to 15 s to spin up, and the clients of a server wait 30 s in all.
constexpr uint32_t kIoTimeoutMs = 20000;

// Time limit that starts with the first look; counts a millisecond per look should the clock not answer.
class Deadline {
public:
    Deadline(abi::IoRing& ring, uint32_t ms) : ring_(ring), limit_(ms * 1000ULL) {}
    bool passed() {
        const uint64_t at = usr::clock_us(ring_);
        now_ = at ? at : now_ + 1000u;
        if (!start_) start_ = now_;
        return used_us() >= limit_;
    }
    uint64_t used_us() const { return now_ - start_; }

private:
    abi::IoRing& ring_;
    uint64_t limit_, start_ = 0, now_ = 0;
};

// Waits until done() is true, at most ms by the clock. ack() clears the interrupt at the device: before a look, so that
// what completes later raises a new one, and once at the end.
template <class Done, class Ack>
bool wait_done(abi::IoRing& ring, IrqLine* irq, uint32_t ms, Done done, Ack ack) {
    for (uint32_t i = 0; i < 64u; ++i) {
        if (!done()) continue;
        ack();
        return true;
    }
    const abi::Sqe yield = usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0);
    Deadline limit(ring, ms);
    for (;;) {
        usr::still_working(ring);
        int32_t r = 1;
        if (irq && irq->usable()) {
            const abi::Sqe wait = usr::make_sqe(abi::OpCode::kIrqWait, irq->id, 0, 0, 20u, 0);
            while ((r = usr::ring_call(ring, wait)) == abi::kErrAgain) {} // the repeated call tells what ended the wait
            if (r > 0) ++irq->wakeups, irq->missed = 0;
            if (r < 0) irq->missed = ~0u;
        } else if (limit.used_us() < 2000u) {
            usr::ring_call(ring, yield);
        } else {
            usr::sleep_ms(ring, 1u);
        }
        ack();
        if (done()) {
            if (r == 0) ++irq->missed;
            return true;
        }
        if (limit.passed()) return done();
    }
}
template <class Done>
bool wait_done(abi::IoRing& ring, IrqLine* irq, uint32_t ms, Done done) {
    return wait_done(ring, irq, ms, done, [] {});
}

// Per-driver probe entry points (implemented in blk/drivers/<name>/driver.cc).
BlkDev* probe_blk_ipc(abi::IoRing& ring);
BlkDev* probe_virtio_blk_mmio(abi::IoRing& ring, uintptr_t mmio_va, const abi::PciDevInfo& pinfo);
BlkDev* probe_virtio_blk_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_ahci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_nvme_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_pata_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);

// Disks of the USB service (USB Attached SCSI or Bulk-Only). Waits up to `wait_ms` for the service, false without it.
bool usb_disks_attach(abi::IoRing& ring, uint32_t wait_ms);
bool usb_disks_changed(); // devices came or went since the last usb_disks_find()
void usb_disks_find(usr::Vec<BlkDev*>* out); // appends the disks that are new since the last call
bool usb_disk_present(const BlkDev* dev);
// Sleeping until then: the word differs from the value of usb_disks_arm() after a change; null without the service.
const uint32_t* usb_disks_event();
uint32_t usb_disks_arm();

namespace sbp2 {
BlkDev* probe_sbp2_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
} // namespace sbp2

// Bus-agnostic block device discovery (BootInfo MMIO + /dev/pci driver table): USB disks, and others until there are `max`
void probe_blk_all(abi::IoRing& ring, usr::Vec<BlkDev*>* out, size_t max, uint32_t pid = 0);

} // namespace blk
