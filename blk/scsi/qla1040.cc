// QLogic ISP1020 / ISP1040B / ISP1080 / ISP1240 / ISP1280 / ISP12160 PCI SCSI HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

namespace blk::scsi {
namespace {

// QLogic ISP1020/1040/1080/12xx MMIO registers (16-bit little-endian, BAR1).
constexpr uintptr_t kBiuConf1         = 0x0004u; // Bus Interface Configuration 1 (burst/FIFO)
constexpr uintptr_t kBiuIcr           = 0x0006u; // Interface Control Register
constexpr uintptr_t kBiuIsr           = 0x0008u; // Interface Status Register
constexpr uintptr_t kBiuSema          = 0x000Au; // Semaphore Register
constexpr uintptr_t kMbox0            = 0x0070u; // Incoming/Outgoing Mailboxes 0..7 (0x70..0x7E)
constexpr uintptr_t kHccr             = 0x00C0u; // Host Command and Control Register

constexpr uint16_t kConf1BurstEn      = 0x0004u; // Enable PCI burst transfers
constexpr uint16_t kConf1Fifo32       = 0x0020u; // 32-byte DMA FIFO threshold
constexpr uint16_t kIcrEnableInts     = 0x0002u;
constexpr uint16_t kIcrEnableRiscInt  = 0x0004u;
constexpr uint16_t kIsrRiscInt        = 0x0004u;
constexpr uint16_t kSemaLock          = 0x0001u;

constexpr uint16_t kHccrReleaseRisc   = 0x3000u;
constexpr uint16_t kHccrSetHostInt    = 0x5000u;
constexpr uint16_t kHccrClrRiscInt    = 0x7000u;
constexpr uint16_t kHccrHostInt       = 0x0080u;

// ISP1020/1040/12xx Mailbox commands and completion codes.
constexpr uint16_t kMbNoOp            = 0x0000u;
constexpr uint16_t kMbExecFirmware    = 0x0002u;
constexpr uint16_t kMbAboutFirmware   = 0x0008u;
constexpr uint16_t kMbInitReqQueue    = 0x0010u;
constexpr uint16_t kMbInitRespQueue   = 0x0011u;
constexpr uint16_t kMbBusReset        = 0x0018u;
constexpr uint16_t kMbGetInitId       = 0x0020u;
constexpr uint16_t kMbStsComplete     = 0x4000u;
constexpr uint16_t kMbAsyncMask       = 0x8000u;

// IOCB entry types (64 bytes each).
constexpr uint8_t  kIocbCmdType1      = 0x01u; // Command Type 1 (4 direct 32-bit SGEs)
constexpr uint8_t  kIocbContType0     = 0x02u; // Continuation Type 0 (7 additional 32-bit SGEs)
constexpr uint8_t  kIocbStatusType3   = 0x03u; // Status IOCB
constexpr uint16_t kIocbFlagSimpleTag = 0x0008u;
constexpr uint16_t kIocbFlagDataIn    = 0x0020u;
constexpr uint16_t kIocbFlagDataOut   = 0x0040u;

constexpr uint16_t kCompComplete      = 0x0000u;
constexpr uint16_t kCompDataUnderrun  = 0x0015u;

constexpr size_t   kQueueEntries      = 64u;
constexpr size_t   kIocbSize          = 64u;
constexpr size_t   kCmd1DirectSges    = 4u;
constexpr size_t   kCont0Sges         = 7u;
constexpr size_t   kMaxSgSegs         = kCmd1DirectSges + 4u * kCont0Sges; // up to 32 SGEs (128 KiB)
constexpr size_t   kBounceBytes       = 65536u;

struct QlaDmaMem {
    uint8_t req[kQueueEntries][kIocbSize];  // 0x0000..0x0FFF (4 KiB)
    uint8_t resp[kQueueEntries][kIocbSize]; // 0x1000..0x1FFF (4 KiB)
    uint8_t data[kBounceBytes];             // 0x2000..0x11FFF (64 KiB)
};
static_assert(offsetof(QlaDmaMem, resp) == 0x1000u);
static_assert(offsetof(QlaDmaMem, data) == 0x2000u);

struct QlaHba {
    ScsiHba    base;
    uintptr_t  mmio = 0;
    uint16_t   device_id = 0;
    bool       is_64bit_mb = false; // ISP1080/1240/1280/12160 use 64-bit queue init mailboxes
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

// Drain any pending RISC asynchronous event so the mailbox semaphore is clean.
void qla_drain_async(QlaHba& d) {
    for (uint32_t i = 0; i < 16u; ++i) {
        if ((r16(d.mmio, kBiuIsr) & kIsrRiscInt) == 0u && (r16(d.mmio, kBiuSema) & kSemaLock) == 0u) break;
        if ((r16(d.mmio, kBiuSema) & kSemaLock) != 0u) {
            (void)rmb(d.mmio, 0u);
            w16(d.mmio, kBiuSema, 0u);
        }
        w16(d.mmio, kHccr, kHccrClrRiscInt);
    }
}

bool qla_mailbox(QlaHba& d, abi::IoRing& ring, uint16_t* mb, uint32_t in_cnt, uint32_t out_cnt) {
    qla_drain_async(d);
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((r16(d.mmio, kHccr) & kHccrHostInt) == 0u) break;
    }
    for (uint32_t i = 0; i < in_cnt && i < 8u; ++i) wmb(d.mmio, i, mb[i]);
    w16(d.mmio, kHccr, kHccrSetHostInt);

    bool ok = false;
    for (uint32_t spin = 0; spin < 500000u; ++spin) {
        if ((r16(d.mmio, kBiuIsr) & kIsrRiscInt) != 0u) {
            if ((r16(d.mmio, kBiuSema) & kSemaLock) != 0u) {
                const uint16_t sts = rmb(d.mmio, 0u);
                if ((sts & kMbAsyncMask) != 0u) {
                    // Asynchronous event (e.g. SCSI reset 0x8001): acknowledge and keep waiting for mailbox reply.
                    w16(d.mmio, kBiuSema, 0u);
                    w16(d.mmio, kHccr, kHccrClrRiscInt);
                    continue;
                }
                mb[0] = sts;
                for (uint32_t i = 1u; i < out_cnt && i < 8u; ++i) mb[i] = rmb(d.mmio, i);
                w16(d.mmio, kBiuSema, 0u);
                w16(d.mmio, kHccr, kHccrClrRiscInt);
                ok = (mb[0] == kMbStsComplete);
                break;
            }
            w16(d.mmio, kHccr, kHccrClrRiscInt);
        }
        if ((spin & 0x7FFFu) == 0x7FFFu) {
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 1u, 0));
        }
    }
    return ok;
}

bool qla_submit(QlaHba& d, abi::IoRing& ring, uint8_t target, uint8_t lun,
                const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                const SgSeg* segs, size_t seg_count, uint8_t* out_status) {
    if (!d.dma || cdb_len == 0 || cdb_len > 12u || seg_count > kMaxSgSegs) return false;
    const bool is_write = (dir == ScsiDir::kOut);

    const size_t cont_cnt = (seg_count > kCmd1DirectSges)
        ? ((seg_count - kCmd1DirectSges + kCont0Sges - 1u) / kCont0Sges)
        : 0u;
    const uint8_t entry_count = static_cast<uint8_t>(1u + cont_cnt);

    // Populate primary Command Type 1 IOCB (holds up to 4 direct 32-bit SGEs).
    uint8_t* iocb = d.dma->req[d.req_in];
    for (size_t i = 0; i < kIocbSize; ++i) iocb[i] = 0u;

    const uint32_t handle = d.next_handle++;
    iocb[0] = kIocbCmdType1;
    iocb[1] = entry_count;
    abi::wr_le32(iocb + 4, handle);
    iocb[8] = lun;
    iocb[9] = target;
    abi::wr_le16(iocb + 10, static_cast<uint16_t>(cdb_len));
    uint16_t flags = kIocbFlagSimpleTag;
    if (seg_count > 0) flags |= is_write ? kIocbFlagDataOut : kIocbFlagDataIn;
    abi::wr_le16(iocb + 12, flags);
    abi::wr_le16(iocb + 16, 15u); // 15s timeout
    abi::wr_le16(iocb + 18, static_cast<uint16_t>(seg_count));
    for (size_t i = 0; i < cdb_len; ++i) iocb[20 + i] = cdb[i];

    size_t seg_idx = 0;
    for (size_t s = 0; s < kCmd1DirectSges && seg_idx < seg_count; ++s, ++seg_idx) {
        if (segs[seg_idx].phys_addr > 0xFFFFFFFFULL) return false;
        abi::wr_le32(iocb + 32 + s * 8u, static_cast<uint32_t>(segs[seg_idx].phys_addr));
        abi::wr_le32(iocb + 36 + s * 8u, segs[seg_idx].byte_len);
    }

    uint16_t next_in = static_cast<uint16_t>((d.req_in + 1u) % kQueueEntries);
    // Append Continuation Type 0 IOCBs (7 x 32-bit SGEs each) when seg_count > 4.
    for (size_t c = 0; c < cont_cnt; ++c) {
        uint8_t* cont = d.dma->req[next_in];
        for (size_t i = 0; i < kIocbSize; ++i) cont[i] = 0u;
        cont[0] = kIocbContType0;
        cont[1] = 1u;
        for (size_t s = 0; s < kCont0Sges && seg_idx < seg_count; ++s, ++seg_idx) {
            if (segs[seg_idx].phys_addr > 0xFFFFFFFFULL) return false;
            abi::wr_le32(cont + 8 + s * 8u, static_cast<uint32_t>(segs[seg_idx].phys_addr));
            abi::wr_le32(cont + 12 + s * 8u, segs[seg_idx].byte_len);
        }
        next_in = static_cast<uint16_t>((next_in + 1u) % kQueueEntries);
    }
    blk_mb();

    d.req_in = next_in;
    wmb(d.mmio, 4u, d.req_in);

    bool done = false;
    uint16_t comp_sts = 0xFFFFu;
    uint8_t scsi_sts = 0xFFu;
    for (uint32_t spin = 0; spin < 400000u; ++spin) {
        if ((r16(d.mmio, kBiuSema) & kSemaLock) != 0u) {
            // Acknowledge any async event so RISC keeps advancing queues.
            (void)rmb(d.mmio, 0u);
            w16(d.mmio, kBiuSema, 0u);
            w16(d.mmio, kHccr, kHccrClrRiscInt);
        }
        const uint16_t resp_in = rmb(d.mmio, 5u);
        if (resp_in != d.resp_out) {
            blk_mb();
            const uint8_t* rsp = d.dma->resp[d.resp_out];
            const uint8_t type = rsp[0];
            const uint32_t rhandle = abi::rd_le32(rsp + 4);
            d.resp_out = static_cast<uint16_t>((d.resp_out + 1u) % kQueueEntries);
            wmb(d.mmio, 5u, d.resp_out);
            if ((r16(d.mmio, kBiuIsr) & kIsrRiscInt) != 0u) w16(d.mmio, kHccr, kHccrClrRiscInt);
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
        usr::KlogLine(ring).s("qla1020: command timeout on target ").u(target);
        return false;
    }
    if (out_status) *out_status = scsi_sts;
    return (comp_sts == kCompComplete || comp_sts == kCompDataUnderrun) && (scsi_sts == kScsiStatusGood);
}

bool qla_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                  const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                  void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<QlaHba*>(hba);
    if (!d->dma || buf_len > kBounceBytes) return false;
    if (dir == ScsiDir::kOut && buf && buf_len > 0) {
        __builtin_memcpy(d->dma->data, buf, buf_len);
    }
    SgSeg seg{d->dma_pa + static_cast<uint32_t>(offsetof(QlaDmaMem, data)), buf_len};
    const bool ok = qla_submit(*d, ring, target, lun, cdb, cdb_len, dir,
                               buf_len ? &seg : nullptr, buf_len ? 1u : 0u, out_status);
    if (ok && dir == ScsiDir::kIn && buf && buf_len > 0) {
        __builtin_memcpy(buf, d->dma->data, buf_len);
    }
    return ok;
}

bool qla_exec_cdb_sg(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                     const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                     const SgSeg* segs, size_t seg_count, uint8_t* out_status) {
    auto* d = reinterpret_cast<QlaHba*>(hba);
    if (!segs || seg_count == 0 || seg_count > kMaxSgSegs) return false;
    return qla_submit(*d, ring, target, lun, cdb, cdb_len, dir, segs, seg_count, out_status);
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
    d.device_id = pinfo.device;
    d.is_64bit_mb = (pinfo.device != abi::kPciDevQla1020);

    if (!d.mem.alloc(ring, sizeof(QlaDmaMem), kDma32)) {
        usr::destroy(hba);
        return nullptr;
    }
    d.dma    = reinterpret_cast<QlaDmaMem*>(d.mem.va);
    d.dma_pa = static_cast<uint32_t>(d.mem.pa);
    usr::pci_dma_on(ring, pinfo);

    // Enable PCI burst DMA & 32-byte FIFO threshold (ISP1020/1040 BIU_CONF1).
    const uint16_t conf1 = r16(d.mmio, kBiuConf1);
    w16(d.mmio, kBiuConf1, static_cast<uint16_t>(conf1 | kConf1BurstEn | kConf1Fifo32));
    // Enable RISC interrupt status in BIU_ISR for polling (host PCI INTx remains masked).
    w16(d.mmio, kBiuIcr, kIcrEnableInts | kIcrEnableRiscInt);

    // Verify RISC firmware is alive (loaded by SGI ARCS/PROM, OpenBoot, or PCI BIOS).
    uint16_t mb[8]{};
    mb[0] = kMbNoOp;
    if (!qla_mailbox(d, ring, mb, 1u, 1u)) {
        // Attempt to release RISC and start firmware at standard 0x1000 entry point if paused.
        w16(d.mmio, kHccr, kHccrReleaseRisc);
        mb[0] = kMbExecFirmware;
        mb[1] = 0x1000u;
        (void)qla_mailbox(d, ring, mb, 2u, 1u);
        mb[0] = kMbNoOp;
        if (!qla_mailbox(d, ring, mb, 1u, 1u)) {
            usr::KlogLine(ring).s("qla1020: RISC firmware not responding (dev=0x").x(pinfo.device, 4)
                .s(" sts=0x").x(mb[0], 4).s(")");
            qla_release(&d.base, ring);
            return nullptr;
        }
    }

    mb[0] = kMbAboutFirmware;
    if (qla_mailbox(d, ring, mb, 1u, 4u)) {
        usr::KlogLine(ring).s("qla1020: dev=0x").x(pinfo.device, 4)
            .s(" fw ").u(mb[1]).s(".").u(mb[2]).s(".").u(mb[3]);
    }

    // Query host initiator SCSI ID from NVRAM/firmware (default 7).
    uint8_t host_id = 7u;
    mb[0] = kMbGetInitId;
    if (qla_mailbox(d, ring, mb, 1u, 2u)) host_id = static_cast<uint8_t>(mb[1] & 0x0Fu);

    // Initialize Request Queue (64 entries).
    const uint32_t req_pa = d.dma_pa + static_cast<uint32_t>(offsetof(QlaDmaMem, req));
    mb[0] = kMbInitReqQueue;
    mb[1] = static_cast<uint16_t>(kQueueEntries);
    mb[2] = static_cast<uint16_t>(req_pa >> 16);
    mb[3] = static_cast<uint16_t>(req_pa & 0xFFFFu);
    mb[4] = 0u;
    mb[5] = 0u;
    mb[6] = 0u;
    mb[7] = 0u;
    if (!qla_mailbox(d, ring, mb, d.is_64bit_mb ? 8u : 5u, 1u)) {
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
    mb[6] = 0u;
    mb[7] = 0u;
    if (!qla_mailbox(d, ring, mb, d.is_64bit_mb ? 8u : 6u, 1u)) {
        qla_release(&d.base, ring);
        return nullptr;
    }

    // Brief SCSI bus reset to settle attached targets, then wait and drain reset async event.
    mb[0] = kMbBusReset;
    mb[1] = 2u;
    (void)qla_mailbox(d, ring, mb, 2u, 1u);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 250u, 0));
    qla_drain_async(d);

    d.base.name          = (pinfo.device == abi::kPciDevQla1020) ? "qla1020" : "qla1040";
    d.base.max_targets   = 16u; // Wide SCSI (targets 0..15)
    d.base.host_id       = host_id;
    d.base.max_dma_bytes = kBounceBytes;
    d.base.exec_cdb      = qla_exec_cdb;
    d.base.exec_cdb_sg   = qla_exec_cdb_sg;
    d.base.dma32         = true;
    d.base.release       = qla_release;
    return attach_scsi_adapter(&d.base, ring);
}

} // namespace blk::scsi
