// PCIe NVMe block storage driver with MSI/MSI-X and DMA queues
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/blk_drv.h"

namespace blk {
namespace {

struct NvmeSqe {
    uint32_t cdw0;
    uint32_t nsid;
    uint32_t rsvd2;
    uint32_t rsvd3;
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
};
static_assert(sizeof(NvmeSqe) == 64, "NVMe SQE must be 64 bytes");

struct NvmeCqe {
    uint32_t dw0;
    uint32_t dw1;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status;
};
static_assert(sizeof(NvmeCqe) == 16, "NVMe CQE must be 16 bytes");

constexpr uint32_t kQDepth = 16;

struct NvmeDev {
    BlkDev base;
    uintptr_t mmio = 0;
    uint32_t  dstrd_bytes = 4;
    uintptr_t asq_va = 0, acq_va = 0, iosq_va = 0, iocq_va = 0, data_va = 0;
    uint64_t  asq_pa = 0, acq_pa = 0, iosq_pa = 0, iocq_pa = 0, data_pa = 0;
    uint16_t  asq_tail = 0, acq_head = 0, acq_phase = 1;
    uint16_t  iosq_tail = 0, iocq_head = 0, iocq_phase = 1;
    uint16_t  next_cid = 1;
};

NvmeDev g_nvme{};

inline uint32_t nv_r32(uintptr_t mmio, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(mmio + off));
}

inline void nv_w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(v);
}

inline uint64_t nv_r64(uintptr_t mmio, uintptr_t off) {
    const uint64_t lo = nv_r32(mmio, off);
    const uint64_t hi = nv_r32(mmio, off + 4);
    return lo | (hi << 32);
}

inline void nv_w64(uintptr_t mmio, uintptr_t off, uint64_t v) {
    nv_w32(mmio, off, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    nv_w32(mmio, off + 4, static_cast<uint32_t>(v >> 32));
}

bool nvme_alloc_dma(abi::IoRing& ring, uintptr_t va, uint64_t* pa_out) {
    uint64_t pa = 0;
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, 4096, 0, 120);
    sq.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    if (usr::ring_call(ring, sq) != 0 || pa == 0) return false;
    auto* p = reinterpret_cast<volatile uint8_t*>(va);
    for (size_t i = 0; i < 4096; ++i) p[i] = 0;
    *pa_out = pa;
    return true;
}

bool nvme_admin_cmd(NvmeDev* d, abi::IoRing& ring, const NvmeSqe& cmd) {
    auto* asq = reinterpret_cast<volatile NvmeSqe*>(d->asq_va);
    auto* acq = reinterpret_cast<volatile NvmeCqe*>(d->acq_va);
    const uint16_t slot = d->asq_tail;
    const auto* src = reinterpret_cast<const uint32_t*>(&cmd);
    auto* dst = reinterpret_cast<volatile uint32_t*>(&asq[slot]);
    for (size_t i = 0; i < 16; ++i) dst[i] = abi::cpu_to_le32(src[i]);
    d->asq_tail = static_cast<uint16_t>((d->asq_tail + 1u) % kQDepth);
    blk_mb();
    nv_w32(d->mmio, 0x1000u, d->asq_tail); // Admin SQ Tail Doorbell

    for (uint32_t spin = 0; spin < 2000000u; ++spin) {
        blk_mb();
        const uint16_t st = abi::le16_to_cpu(acq[d->acq_head].status);
        if ((st & 1u) == d->acq_phase) {
            d->acq_head = static_cast<uint16_t>((d->acq_head + 1u) % kQDepth);
            if (d->acq_head == 0) d->acq_phase ^= 1u;
            nv_w32(d->mmio, 0x1000u + d->dstrd_bytes, d->acq_head); // Admin CQ Head Doorbell
            return ((st >> 1) & 0x7FFu) == 0;
        }
        if ((spin & 0x3FFFu) == 0x3FFFu) {
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 121));
        }
    }
    return false;
}

bool nvme_io_one(NvmeDev* d, abi::IoRing& ring, bool is_write, uint64_t sector, uint64_t phys_buf, uint32_t byte_len) {
    if (byte_len == 0 || byte_len > 4096) return false;
    const uint32_t nsecs = (byte_len + 511u) / 512u;
    NvmeSqe sqe{};
    const uint16_t cid = d->next_cid++;
    sqe.cdw0  = (is_write ? 0x01u : 0x02u) | (static_cast<uint32_t>(cid) << 16);
    sqe.nsid  = 1u;
    sqe.prp1  = phys_buf;
    sqe.cdw10 = static_cast<uint32_t>(sector & 0xFFFFFFFFu);
    sqe.cdw11 = static_cast<uint32_t>(sector >> 32);
    sqe.cdw12 = nsecs - 1u;

    auto* iosq = reinterpret_cast<volatile NvmeSqe*>(d->iosq_va);
    auto* iocq = reinterpret_cast<volatile NvmeCqe*>(d->iocq_va);
    const uint16_t slot = d->iosq_tail;
    // Write SQE in little-endian dwords (prp1 is 64-bit at dwords 6..7).
    auto* dst = reinterpret_cast<volatile uint32_t*>(&iosq[slot]);
    dst[0]  = abi::cpu_to_le32(sqe.cdw0);
    dst[1]  = abi::cpu_to_le32(sqe.nsid);
    dst[2]  = 0; dst[3] = 0; dst[4] = 0; dst[5] = 0;
    dst[6]  = abi::cpu_to_le32(static_cast<uint32_t>(sqe.prp1 & 0xFFFFFFFFu));
    dst[7]  = abi::cpu_to_le32(static_cast<uint32_t>(sqe.prp1 >> 32));
    dst[8]  = 0; dst[9] = 0;
    dst[10] = abi::cpu_to_le32(sqe.cdw10);
    dst[11] = abi::cpu_to_le32(sqe.cdw11);
    dst[12] = abi::cpu_to_le32(sqe.cdw12);
    dst[13] = 0; dst[14] = 0; dst[15] = 0;

    d->iosq_tail = static_cast<uint16_t>((d->iosq_tail + 1u) % kQDepth);
    blk_mb();
    nv_w32(d->mmio, 0x1000u + 2u * d->dstrd_bytes, d->iosq_tail); // I/O SQ #1 Tail Doorbell

    for (uint32_t spin = 0; spin < 2000000u; ++spin) {
        blk_mb();
        const uint16_t st = abi::le16_to_cpu(iocq[d->iocq_head].status);
        if ((st & 1u) == d->iocq_phase) {
            d->iocq_head = static_cast<uint16_t>((d->iocq_head + 1u) % kQDepth);
            if (d->iocq_head == 0) d->iocq_phase ^= 1u;
            nv_w32(d->mmio, 0x1000u + 3u * d->dstrd_bytes, d->iocq_head); // I/O CQ #1 Head Doorbell
            if (d->base.irq_id != 0) {
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, d->base.irq_id, 0, 0, 0, 123));
            }
            return ((st >> 1) & 0x7FFu) == 0;
        }
        if ((spin & 0xFFu) == 0xFFu) {
            if (d->base.irq_id != 0 &&
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, d->base.irq_id, 0, 0, 0, 124)) > 0) {
                ++d->base.irq_wakeups;
            }
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 122));
        }
    }
    return false;
}

bool nvme_io_direct_batch(BlkDev* self, abi::IoRing& ring, const DirectReq* reqs, size_t count) {
    auto* d = reinterpret_cast<NvmeDev*>(self);
    for (size_t i = 0; i < count; ++i) {
        if (!nvme_io_one(d, ring, reqs[i].is_write, reqs[i].sector, reqs[i].phys_buf, reqs[i].byte_len)) {
            return false;
        }
    }
    return true;
}

bool nvme_read_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) {
    auto* d = reinterpret_cast<NvmeDev*>(self);
    if (!nvme_io_one(d, ring, false, sector, d->data_pa, static_cast<uint32_t>(len))) return false;
    const auto* src = reinterpret_cast<const volatile uint8_t*>(d->data_va);
    for (size_t i = 0; i < len; ++i) out_buf[i] = static_cast<char>(src[i]);
    return true;
}

bool nvme_write_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) {
    auto* d = reinterpret_cast<NvmeDev*>(self);
    auto* dst = reinterpret_cast<volatile uint8_t*>(d->data_va);
    for (size_t i = 0; i < len; ++i) dst[i] = static_cast<uint8_t>(in_buf[i]);
    return nvme_io_one(d, ring, true, sector, d->data_pa, static_cast<uint32_t>(len));
}

} // namespace

BlkDev* probe_nvme_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (!pinfo.present || pinfo.mmio_va == 0) return nullptr;
    auto& d = g_nvme;
    d = NvmeDev{};
    d.mmio = static_cast<uintptr_t>(pinfo.mmio_va);

    const uint64_t cap = nv_r64(d.mmio, 0x00);
    const uint32_t dstrd = static_cast<uint32_t>((cap >> 32) & 0xFu);
    d.dstrd_bytes = 4u << dstrd;

    // 1. Disable controller and wait for CSTS.RDY == 0.
    nv_w32(d.mmio, 0x14, nv_r32(d.mmio, 0x14) & ~1u);
    for (uint32_t i = 0; i < 500000u && (nv_r32(d.mmio, 0x1C) & 1u) != 0; ++i) {}
    if ((nv_r32(d.mmio, 0x1C) & 1u) != 0) return nullptr;

    // 2. Allocate Admin SQ/CQ, I/O SQ/CQ, and bounce page.
    const uintptr_t base = blk_dma_va_base();
    d.asq_va  = base + 0x0000;
    d.acq_va  = base + 0x1000;
    d.iosq_va = base + 0x2000;
    d.iocq_va = base + 0x3000;
    d.data_va = base + 0x4000;
    if (!nvme_alloc_dma(ring, d.asq_va,  &d.asq_pa) ||
        !nvme_alloc_dma(ring, d.acq_va,  &d.acq_pa) ||
        !nvme_alloc_dma(ring, d.iosq_va, &d.iosq_pa) ||
        !nvme_alloc_dma(ring, d.iocq_va, &d.iocq_pa) ||
        !nvme_alloc_dma(ring, d.data_va, &d.data_pa)) {
        return nullptr;
    }

    // 3. Configure AQA, ASQ, ACQ and enable controller (IOSQES=6 -> 64B, IOCQES=4 -> 16B, EN=1).
    nv_w32(d.mmio, 0x24, ((kQDepth - 1u) << 16) | (kQDepth - 1u));
    nv_w64(d.mmio, 0x28, d.asq_pa);
    nv_w64(d.mmio, 0x30, d.acq_pa);
    nv_w32(d.mmio, 0x14, (4u << 20) | (6u << 16) | 1u);

    for (uint32_t i = 0; i < 500000u && (nv_r32(d.mmio, 0x1C) & 1u) == 0; ++i) {}
    if ((nv_r32(d.mmio, 0x1C) & 1u) == 0) return nullptr;

    // 4. Create I/O Completion Queue #1 (opcode 0x05, PC=1 | IEN=1).
    NvmeSqe ccq{};
    ccq.cdw0  = 0x05u | (static_cast<uint32_t>(d.next_cid++) << 16);
    ccq.prp1  = d.iocq_pa;
    ccq.cdw10 = ((kQDepth - 1u) << 16) | 1u;
    ccq.cdw11 = 3u; // Physically Contiguous (PC=1) | Interrupts Enabled (IEN=1)
    if (!nvme_admin_cmd(&d, ring, ccq)) return nullptr;

    // 5. Create I/O Submission Queue #1 (opcode 0x01, CQID=1, PC=1).
    NvmeSqe csq{};
    csq.cdw0  = 0x01u | (static_cast<uint32_t>(d.next_cid++) << 16);
    csq.prp1  = d.iosq_pa;
    csq.cdw10 = ((kQDepth - 1u) << 16) | 1u;
    csq.cdw11 = (1u << 16) | 1u; // CQID=1 | PC=1
    if (!nvme_admin_cmd(&d, ring, csq)) return nullptr;

    nv_w32(d.mmio, 0x10u, 1u); // INTMC: unmask interrupt vector 0
    d.base.name = "nvme-pci";
    if (pinfo.irq > 0 && pinfo.irq < 32u) {
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 125)) == 0) {
            d.base.irq_id = pinfo.irq;
        }
    }
    d.base.read_sector = nvme_read_sector;
    d.base.write_sector = nvme_write_sector;
    d.base.io_direct_batch = nvme_io_direct_batch;
    return &d.base;
}

} // namespace blk
