// QLogic ISP1020 / ISP1040B / ISP1080 / ISP1240 / ISP1280 PCI SCSI HBA driver (SGI Octane BaseIO)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

namespace blk::scsi {
namespace {

// QLogic ISP1040B MMIO registers (16-bit little-endian at BAR1 MMIO).
constexpr uintptr_t kBiuIcr  = 0x0006u; // Interface Control Register
constexpr uintptr_t kBiuIsr  = 0x0008u; // Interface Status Register
constexpr uintptr_t kBiuSema = 0x000Au; // Semaphore Register
constexpr uintptr_t kMbox0   = 0x0070u; // Incoming/Outgoing Mailbox 0..7 (0x70..0x7E)
constexpr uintptr_t kHccr    = 0x00C0u; // Host Command and Control Register

constexpr uint16_t kIcrEnableInts    = 0x0002u;
constexpr uint16_t kIcrEnableRiscInt = 0x0004u;
constexpr uint16_t kIsrRiscInt       = 0x0004u;
constexpr uint16_t kSemaLock         = 0x0001u;

constexpr uint16_t kHccrSetHostInt   = 0x5000u;
constexpr uint16_t kHccrClrRiscInt   = 0x7000u;
constexpr uint16_t kHccrHostInt      = 0x0080u;

// ISP1040B Mailbox commands and completion codes.
constexpr uint16_t kMbNoOp           = 0x0000u;
constexpr uint16_t kMbInitReqQueue   = 0x0010u;
constexpr uint16_t kMbInitRespQueue  = 0x0011u;
constexpr uint16_t kMbBusReset       = 0x0018u;
constexpr uint16_t kMbStsComplete    = 0x4000u;

// IOCB entry types (64 bytes each).
constexpr uint8_t  kIocbCmdType1     = 0x01u;
constexpr uint8_t  kIocbStatusType3  = 0x03u;
constexpr uint16_t kIocbFlagDataIn   = 0x0020u;
constexpr uint16_t kIocbFlagDataOut  = 0x0040u;

constexpr size_t   kQueueEntries     = 64u;
constexpr size_t   kIocbSize         = 64u;
constexpr size_t   kBounceBytes      = 8192u;

struct QlaDmaMem {
    uint8_t req[kQueueEntries][kIocbSize];  // 0x0000..0x0FFF (4 KiB)
    uint8_t resp[kQueueEntries][kIocbSize]; // 0x1000..0x1FFF (4 KiB)
    uint8_t data[kBounceBytes];             // 0x2000..0x3FFF (8 KiB)
};
static_assert(sizeof(QlaDmaMem) == 16384u);

struct QlaHba {
    ScsiHba    base;
    uintptr_t  mmio = 0;
    DmaMem     mem;
    QlaDmaMem* dma = nullptr;
    uint32_t   dma_pa = 0;
    uint16_t   req_in = 0;
    uint16_t   resp_out = 0;
    uint32_t   next_handle = 1u;
};

inline uint16_t r16(uintptr_t b, uintptr_t o) {
    return abi::le16_to_cpu(*reinterpret_cast<const volatile uint16_t*>(b + o));
}
inline void w16(uintptr_t b, uintptr_t o, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(b + o) = abi::cpu_to_le16(v);
    blk_mb();
}
inline uint16_t rmb(uintptr_t b, uint32_t idx) { return r16(b, kMbox0 + static_cast<uintptr_t>(idx) * 2u); }
inline void wmb(uintptr_t b, uint32_t idx, uint16_t v) { w16(b, kMbox0 + static_cast<uintptr_t>(idx) * 2u, v); }

bool qla_mailbox(QlaHba& d, uint16_t* mb, uint32_t in_cnt, uint32_t out_cnt) {
    // Wait for any previous host interrupt to clear.
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((r16(d.mmio, kHccr) & kHccrHostInt) == 0u) break;
    }
    w16(d.mmio, kBiuSema, 0u);
    for (uint32_t i = 0; i < in_cnt && i < 8u; ++i) wmb(d.mmio, i, mb[i]);
    w16(d.mmio, kHccr, kHccrSetHostInt);

    bool ok = false;
    for (uint32_t spin = 0; spin < 500000u; ++spin) {
        if ((r16(d.mmio, kBiuIsr) & kIsrRiscInt) != 0u) {
            if ((r16(d.mmio, kBiuSema) & kSemaLock) != 0u) {
                for (uint32_t i = 0; i < out_cnt && i < 8u; ++i) mb[i] = rmb(d.mmio, i);
                w16(d.mmio, kBiuSema, 0u);
                w16(d.mmio, kHccr, kHccrClrRiscInt);
                ok = (mb[0] == kMbStsComplete);
                break;
            }
            w16(d.mmio, kHccr, kHccrClrRiscInt);
        }
    }
    return ok;
}

bool qla_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                  const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                  void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<QlaHba*>(hba);
    if (!d->dma || cdb_len == 0 || cdb_len > 12u || buf_len > kBounceBytes) return false;
    const bool is_write = (dir == ScsiDir::kOut);

    if (is_write && buf && buf_len > 0) {
        const auto* src = static_cast<const uint8_t*>(buf);
        for (size_t i = 0; i < buf_len; ++i) d->dma->data[i] = src[i];
    }

    uint8_t* iocb = d->dma->req[d->req_in];
    for (size_t i = 0; i < kIocbSize; ++i) iocb[i] = 0u;

    const uint32_t handle = d->next_handle++;
    iocb[0] = kIocbCmdType1;
    iocb[1] = 1u; // entry_count
    abi::wr_le32(iocb + 4, handle);
    iocb[8] = lun;
    iocb[9] = target;
    abi::wr_le16(iocb + 10, static_cast<uint16_t>(cdb_len));
    uint16_t flags = 0u;
    if (buf_len > 0) flags |= is_write ? kIocbFlagDataOut : kIocbFlagDataIn;
    abi::wr_le16(iocb + 12, flags);
    abi::wr_le16(iocb + 16, 15u); // 15s timeout
    abi::wr_le16(iocb + 18, buf_len > 0 ? 1u : 0u); // dseg_count
    for (size_t i = 0; i < cdb_len; ++i) iocb[20 + i] = cdb[i];
    if (buf_len > 0) {
        abi::wr_le32(iocb + 32, d->dma_pa + static_cast<uint32_t>(offsetof(QlaDmaMem, data)));
        abi::wr_le32(iocb + 36, static_cast<uint32_t>(buf_len));
    }
    blk_mb();

    d->req_in = static_cast<uint16_t>((d->req_in + 1u) % kQueueEntries);
    wmb(d->mmio, 4u, d->req_in);

    bool done = false;
    uint16_t comp_sts = 0xFFFFu;
    uint8_t scsi_sts = 0xFFu;
    for (uint32_t spin = 0; spin < 400000u; ++spin) {
        const uint16_t resp_in = rmb(d->mmio, 5u);
        if (resp_in != d->resp_out) {
            blk_mb();
            const uint8_t* rsp = d->dma->resp[d->resp_out];
            const uint8_t type = rsp[0];
            const uint32_t rhandle = abi::rd_le32(rsp + 4);
            d->resp_out = static_cast<uint16_t>((d->resp_out + 1u) % kQueueEntries);
            wmb(d->mmio, 5u, d->resp_out);
            if ((r16(d->mmio, kBiuIsr) & kIsrRiscInt) != 0u) w16(d->mmio, kHccr, kHccrClrRiscInt);
            if (type == kIocbStatusType3 && rhandle == handle) {
                comp_sts = abi::rd_le16(rsp + 8);
                scsi_sts = static_cast<uint8_t>(abi::rd_le16(rsp + 10) & 0xFFu);
                done = true;
                break;
            }
        }
        if ((spin & 0x3FFFu) == 0x3FFFu) {
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 1u, 0));
        }
    }

    if (!done) {
        usr::KlogLine(ring).s("qla1040: command timeout on target ").u(target);
        return false;
    }
    if (!is_write && buf && buf_len > 0) {
        auto* dst = static_cast<uint8_t*>(buf);
        for (size_t i = 0; i < buf_len; ++i) dst[i] = d->dma->data[i];
    }
    if (out_status) *out_status = scsi_sts;
    // Completion 0x0000 = complete, 0x0015 = data underrun (normal for INQUIRY/MODE SENSE).
    return (comp_sts == 0x0000u || comp_sts == 0x0015u) && (scsi_sts == kScsiStatusGood);
}

void qla_release(ScsiHba* hba, abi::IoRing& ring) {
    auto* d = reinterpret_cast<QlaHba*>(hba);
    w16(d->mmio, kBiuIcr, 0u);
    d->mem.free(ring);
    usr::destroy(d);
}

bool is_qla_dev(uint16_t dev) {
    return dev == abi::kPciDevQla1020 || dev == abi::kPciDevQla1080 ||
           dev == abi::kPciDevQla1240 || dev == abi::kPciDevQla1280 ||
           dev == abi::kPciDevQla1216 || dev == abi::kPciDevQla1016;
}

} // namespace

BlkDev* probe_qla1040_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 1) ? abi::pci_bar_va(pinfo, 1) : abi::pci_bar_va(pinfo, 0);
    if (pinfo.vendor != abi::kPciVendQlogic || !is_qla_dev(pinfo.device) || mmio == 0) return nullptr;
    if (pinfo.cls != abi::kPciClassStorage || pinfo.sub != 0x00u) return nullptr;

    usr::init_heap(&ring);
    auto* hba = usr::make<QlaHba>();
    if (!hba) return nullptr;
    QlaHba& d = *hba;
    d.mmio = mmio;

    if (!d.mem.alloc(ring, sizeof(QlaDmaMem), kDma32)) {
        usr::destroy(hba);
        return nullptr;
    }
    d.dma    = reinterpret_cast<QlaDmaMem*>(d.mem.va);
    d.dma_pa = static_cast<uint32_t>(d.mem.pa);
    usr::pci_dma_on(ring, pinfo);

    // Enable RISC interrupts for polling via BIU_ISR (we keep host PCI IRQ disabled).
    w16(d.mmio, kBiuIcr, kIcrEnableInts | kIcrEnableRiscInt);

    // Verify RISC firmware is alive (loaded by SGI ARCS/PROM or PCI BIOS).
    uint16_t mb[8]{};
    mb[0] = kMbNoOp;
    if (!qla_mailbox(d, mb, 1u, 1u)) {
        usr::KlogLine(ring).s("qla1040: RISC firmware not responding (status=0x").x(mb[0], 4).s(")");
        qla_release(&d.base, ring);
        return nullptr;
    }

    // Initialize Request Queue (64 entries).
    const uint32_t req_pa = d.dma_pa + static_cast<uint32_t>(offsetof(QlaDmaMem, req));
    mb[0] = kMbInitReqQueue;
    mb[1] = static_cast<uint16_t>(kQueueEntries);
    mb[2] = static_cast<uint16_t>(req_pa >> 16);
    mb[3] = static_cast<uint16_t>(req_pa & 0xFFFFu);
    mb[4] = 0u;
    if (!qla_mailbox(d, mb, 5u, 1u)) {
        qla_release(&d.base, ring);
        return nullptr;
    }

    // Initialize Response Queue (64 entries).
    const uint32_t resp_pa = d.dma_pa + static_cast<uint32_t>(offsetof(QlaDmaMem, resp));
    mb[0] = kMbInitRespQueue;
    mb[1] = static_cast<uint16_t>(kQueueEntries);
    mb[2] = static_cast<uint16_t>(resp_pa >> 16);
    mb[3] = static_cast<uint16_t>(resp_pa & 0xFFFFu);
    mb[4] = 0u;
    mb[5] = 0u;
    if (!qla_mailbox(d, mb, 6u, 1u)) {
        qla_release(&d.base, ring);
        return nullptr;
    }

    // Brief SCSI bus reset to settle attached targets.
    mb[0] = kMbBusReset;
    mb[1] = 2u;
    (void)qla_mailbox(d, mb, 2u, 1u);

    d.base.name          = "qla1040";
    d.base.max_targets   = 16u; // Wide SCSI
    d.base.host_id       = 7u;
    d.base.max_dma_bytes = kBounceBytes;
    d.base.exec_cdb      = qla_exec_cdb;
    d.base.dma32         = true;
    d.base.release       = qla_release;
    return attach_scsi_adapter(&d.base, ring);
}

} // namespace blk::scsi
