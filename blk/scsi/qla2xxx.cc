// QLogic QLA2100 / QLA2200 / QLA2300 / QLA2312 64-bit Fibre Channel HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

namespace blk::scsi {
namespace {

// QLogic ISP2100 / ISP2200 / ISP2300 MMIO registers (16-bit little-endian, BAR1).
constexpr uintptr_t kBiuIcr         = 0x0006u; // Interface Control Register
constexpr uintptr_t kBiuIsr         = 0x0008u; // Interface Status Register
constexpr uintptr_t kBiuSema        = 0x000Au; // Semaphore Register
constexpr uintptr_t kReqQIn23       = 0x0010u; // ISP23xx Request Queue In
constexpr uintptr_t kRspQIn23       = 0x0014u; // ISP23xx Response Queue In
constexpr uintptr_t kRspQOut23      = 0x0016u; // ISP23xx Response Queue Out
constexpr uintptr_t kMbox0_23       = 0x0040u; // ISP23xx Mailboxes 0..7
constexpr uintptr_t kMbox0_22       = 0x0070u; // ISP2100/2200 Mailboxes 0..7
constexpr uintptr_t kHccr           = 0x00C0u; // Host Command and Control Register

constexpr uint16_t kIcrEnableInts   = 0x0002u;
constexpr uint16_t kIcrEnableRisc   = 0x0004u;
constexpr uint16_t kIsrRiscInt      = 0x0004u;
constexpr uint16_t kSemaLock        = 0x0001u;

constexpr uint16_t kHccrSetHostInt  = 0x5000u;
constexpr uint16_t kHccrClrRiscInt  = 0x7000u;
constexpr uint16_t kHccrHostInt     = 0x0080u;

// ISP2xxx Mailbox Commands & Completion Codes
constexpr uint16_t kMbNoOp          = 0x0000u;
constexpr uint16_t kMbGetLoopId     = 0x0020u;
constexpr uint16_t kMbInitFirmware  = 0x0060u;
constexpr uint16_t kMbGetInitCb     = 0x0061u;
constexpr uint16_t kMbGetFwState    = 0x0069u;
constexpr uint16_t kMbStsComplete   = 0x4000u;

// Fibre Channel IOCB types (64 bytes each)
constexpr uint8_t  kIocbCmdType2    = 0x11u; // 32-bit FCP-SCSI Command IOCB
constexpr uint8_t  kIocbStatus      = 0x03u; // Status IOCB
constexpr uint16_t kCfSimpleTag     = 0x0008u;
constexpr uint16_t kCfRead          = 0x0020u;
constexpr uint16_t kCfWrite         = 0x0040u;

// Completion status codes (Status IOCB offset +10 on ISP2xxx FC!)
constexpr uint16_t kCsComplete      = 0x0000u;
constexpr uint16_t kCsDataUnderrun  = 0x0015u;

constexpr size_t   kQueueEntries    = 64u;
constexpr size_t   kIocbSize        = 64u;
constexpr size_t   kMaxDirectSges   = 3u; // 3 x 8-byte 32-bit data segments in Command Type 2 (bytes 40..63)
constexpr size_t   kBounceBytes     = 65536u;

struct Qla2DmaMem {
    uint8_t req[kQueueEntries][kIocbSize];  // 0x0000..0x0FFF (4 KiB)
    uint8_t resp[kQueueEntries][kIocbSize]; // 0x1000..0x1FFF (4 KiB)
    uint8_t icb[128];                       // 0x2000..0x207F (Init Control Block)
    uint8_t pad[0xF80];                     // 0x2080..0x2FFF
    uint8_t data[kBounceBytes];             // 0x3000..0x12FFF (64 KiB)
};
static_assert(offsetof(Qla2DmaMem, icb) == 0x2000u);
static_assert(offsetof(Qla2DmaMem, data) == 0x3000u);

struct Qla2Hba {
    ScsiHba     base;
    uintptr_t   mmio = 0;
    bool        is_23xx = false;
    DmaMem      mem;
    Qla2DmaMem* dma = nullptr;
    uint32_t    dma_pa = 0;
    uint16_t    req_in = 0;
    uint16_t    resp_out = 0;
    uint32_t    next_handle = 1u;
};

inline uint16_t r16(uintptr_t b, uintptr_t o) {
    return abi::le16_to_cpu(*reinterpret_cast<const volatile uint16_t*>(b + o));
}
inline void w16(uintptr_t b, uintptr_t o, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(b + o) = abi::cpu_to_le16(v);
    blk_mb();
}
inline uintptr_t mb_off(const Qla2Hba& d, uint32_t idx) {
    return (d.is_23xx ? kMbox0_23 : kMbox0_22) + static_cast<uintptr_t>(idx) * 2u;
}
inline uint16_t rmb(const Qla2Hba& d, uint32_t idx) { return r16(d.mmio, mb_off(d, idx)); }
inline void wmb(const Qla2Hba& d, uint32_t idx, uint16_t v) { w16(d.mmio, mb_off(d, idx), v); }

inline void write_req_in(const Qla2Hba& d, uint16_t v) {
    if (d.is_23xx) w16(d.mmio, kReqQIn23, v);
    else wmb(d, 4u, v);
}
inline uint16_t read_resp_in(const Qla2Hba& d) {
    return d.is_23xx ? r16(d.mmio, kRspQIn23) : rmb(d, 5u);
}
inline void write_resp_out(const Qla2Hba& d, uint16_t v) {
    if (d.is_23xx) w16(d.mmio, kRspQOut23, v);
    else wmb(d, 5u, v);
}

bool qla2_mailbox(Qla2Hba& d, abi::IoRing& ring, uint16_t* mb, uint32_t in_cnt, uint32_t out_cnt) {
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((r16(d.mmio, kHccr) & kHccrHostInt) == 0u) break;
    }
    w16(d.mmio, kBiuSema, 0u);
    for (uint32_t i = 0; i < in_cnt && i < 8u; ++i) wmb(d, i, mb[i]);
    w16(d.mmio, kHccr, kHccrSetHostInt);

    bool ok = false;
    for (uint32_t spin = 0; spin < 500000u; ++spin) {
        if ((r16(d.mmio, kBiuIsr) & kIsrRiscInt) != 0u) {
            if ((r16(d.mmio, kBiuSema) & kSemaLock) != 0u) {
                for (uint32_t i = 0; i < out_cnt && i < 8u; ++i) mb[i] = rmb(d, i);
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

bool qla2_submit(Qla2Hba& d, abi::IoRing& ring, uint8_t target, uint8_t lun,
                 const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                 const SgSeg* segs, size_t seg_count, uint32_t total_len,
                 uint8_t* out_status) {
    if (!d.dma || cdb_len == 0 || cdb_len > 16u || seg_count > kMaxDirectSges) return false;

    uint8_t* iocb = d.dma->req[d.req_in];
    for (size_t i = 0; i < kIocbSize; ++i) iocb[i] = 0u;

    const uint32_t handle = d.next_handle++;
    iocb[0] = kIocbCmdType2;
    iocb[1] = 1u; // entry_count
    abi::wr_le32(iocb + 4, handle);
    iocb[8] = lun;
    iocb[9] = target; // Fibre Channel Loop ID
    abi::wr_le16(iocb + 10, static_cast<uint16_t>(lun)); // SCC LUN
    uint16_t cf = kCfSimpleTag;
    if (total_len > 0) cf |= (dir == ScsiDir::kOut) ? kCfWrite : kCfRead;
    abi::wr_le16(iocb + 12, cf);
    abi::wr_le16(iocb + 16, 15u); // 15s timeout
    abi::wr_le16(iocb + 18, static_cast<uint16_t>(seg_count));
    for (uint8_t i = 0; i < cdb_len; ++i) iocb[20 + i] = cdb[i];
    abi::wr_le32(iocb + 36, total_len);
    for (size_t i = 0; i < seg_count; ++i) {
        if (segs[i].phys_addr > 0xFFFFFFFFULL) return false;
        abi::wr_le32(iocb + 40 + i * 8u, static_cast<uint32_t>(segs[i].phys_addr));
        abi::wr_le32(iocb + 44 + i * 8u, segs[i].byte_len);
    }
    blk_mb();

    d.req_in = static_cast<uint16_t>((d.req_in + 1u) % kQueueEntries);
    write_req_in(d, d.req_in);

    bool done = false;
    uint16_t comp_sts = 0xFFFFu;
    uint8_t scsi_sts = 0xFFu;
    for (uint32_t spin = 0; spin < 400000u; ++spin) {
        const uint16_t resp_in = read_resp_in(d);
        if (resp_in != d.resp_out) {
            blk_mb();
            const uint8_t* rsp = d.dma->resp[d.resp_out];
            const uint8_t type = rsp[0];
            const uint32_t rhandle = abi::rd_le32(rsp + 4);
            d.resp_out = static_cast<uint16_t>((d.resp_out + 1u) % kQueueEntries);
            write_resp_out(d, d.resp_out);
            if ((r16(d.mmio, kBiuIsr) & kIsrRiscInt) != 0u) w16(d.mmio, kHccr, kHccrClrRiscInt);
            if (type == kIocbStatus && rhandle == handle) {
                // On ISP2xxx Fibre Channel Status IOCB: offset +8 = scsi_status, +10 = comp_status.
                scsi_sts = static_cast<uint8_t>(abi::rd_le16(rsp + 8) & 0xFFu);
                comp_sts = abi::rd_le16(rsp + 10);
                done = true;
                break;
            }
        }
        if ((spin & 0x3FFFu) == 0x3FFFu) {
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 1u, 0));
        }
    }

    if (!done) {
        usr::KlogLine(ring).s("qla2xxx: command timeout on loop id ").u(target);
        return false;
    }
    if (out_status) *out_status = scsi_sts;
    return (comp_sts == kCsComplete || comp_sts == kCsDataUnderrun) && (scsi_sts == kScsiStatusGood);
}

bool qla2_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                   const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                   void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<Qla2Hba*>(hba);
    if (!d->dma || buf_len > kBounceBytes) return false;
    if (dir == ScsiDir::kOut && buf && buf_len > 0) {
        __builtin_memcpy(d->dma->data, buf, buf_len);
    }
    SgSeg seg{d->dma_pa + static_cast<uint32_t>(offsetof(Qla2DmaMem, data)), buf_len};
    const bool ok = qla2_submit(*d, ring, target, lun, cdb, cdb_len, dir,
                                buf_len ? &seg : nullptr, buf_len ? 1u : 0u, buf_len, out_status);
    if (ok && dir == ScsiDir::kIn && buf && buf_len > 0) {
        __builtin_memcpy(buf, d->dma->data, buf_len);
    }
    return ok;
}

bool qla2_exec_cdb_sg(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                      const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                      const SgSeg* segs, size_t seg_count, uint8_t* out_status) {
    auto* d = reinterpret_cast<Qla2Hba*>(hba);
    if (!segs || seg_count == 0 || seg_count > kMaxDirectSges) return false;
    uint32_t total = 0;
    for (size_t i = 0; i < seg_count; ++i) total += segs[i].byte_len;
    return qla2_submit(*d, ring, target, lun, cdb, cdb_len, dir, segs, seg_count, total, out_status);
}

void qla2_release(ScsiHba* hba, abi::IoRing& ring) {
    auto* d = reinterpret_cast<Qla2Hba*>(hba);
    w16(d->mmio, kBiuIcr, 0u);
    d->mem.free(ring);
    usr::destroy(d);
}

bool is_qla2_dev(uint16_t dev) {
    return dev == abi::kPciDevQla2100 || dev == abi::kPciDevQla2200 ||
           dev == abi::kPciDevQla2300 || dev == abi::kPciDevQla2312;
}

} // namespace

BlkDev* probe_qla2xxx_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 1) ? abi::pci_bar_va(pinfo, 1) : abi::pci_bar_va(pinfo, 0);
    if (pinfo.vendor != abi::kPciVendQlogic || !is_qla2_dev(pinfo.device) || mmio == 0) return nullptr;
    const bool ok_cls = (pinfo.cls == abi::kPciClassSerial && pinfo.sub == 0x04u) ||
                        (pinfo.cls == abi::kPciClassStorage && pinfo.sub == 0x00u);
    if (!ok_cls) return nullptr;

    usr::init_heap(&ring);
    auto* hba = usr::make<Qla2Hba>();
    if (!hba) return nullptr;
    Qla2Hba& d = *hba;
    d.mmio = mmio;
    d.is_23xx = (pinfo.device == abi::kPciDevQla2300 || pinfo.device == abi::kPciDevQla2312);

    if (!d.mem.alloc(ring, sizeof(Qla2DmaMem), kDma32)) {
        usr::destroy(hba);
        return nullptr;
    }
    d.dma    = reinterpret_cast<Qla2DmaMem*>(d.mem.va);
    d.dma_pa = static_cast<uint32_t>(d.mem.pa);
    usr::pci_dma_on(ring, pinfo);

    w16(d.mmio, kBiuIcr, kIcrEnableInts | kIcrEnableRisc);

    // 1. Verify RISC firmware is running (loaded by OpenBoot / FC BIOS).
    uint16_t mb[8]{};
    mb[0] = kMbNoOp;
    if (!qla2_mailbox(d, ring, mb, 1u, 1u)) {
        usr::KlogLine(ring).s("qla2xxx: RISC firmware not responding (status=0x").x(mb[0], 4).s(")");
        qla2_release(&d.base, ring);
        return nullptr;
    }

    // 2. Fetch existing Firmware ICB to preserve factory WWPN/WWNN, then point queues to our DMA rings.
    const uint32_t icb_pa = d.dma_pa + static_cast<uint32_t>(offsetof(Qla2DmaMem, icb));
    for (size_t i = 0; i < sizeof(d.dma->icb); ++i) d.dma->icb[i] = 0u;
    mb[0] = kMbGetInitCb;
    mb[2] = static_cast<uint16_t>(icb_pa >> 16);
    mb[3] = static_cast<uint16_t>(icb_pa & 0xFFFFu);
    mb[6] = 0u;
    mb[7] = 0u;
    const bool got_icb = qla2_mailbox(d, ring, mb, 8u, 1u);

    uint8_t* icb = d.dma->icb;
    if (!got_icb || icb[0] == 0u) {
        icb[0] = 1u;                             // ICB version 1
        abi::wr_le16(icb + 0x02, 0x2006u);       // Fairness | Full Duplex | Full Login on LIP
        abi::wr_le16(icb + 0x04, 2048u);         // Max FC frame payload
        abi::wr_le16(icb + 0x06, 16u);           // Max IOCB allocation
        abi::wr_le16(icb + 0x08, 16u);           // Execution throttle
        icb[0x0A] = 3u;                          // Retry count
        icb[0x0B] = 5u;                          // Retry delay
        icb[0x17] = 30u;                         // Login timeout (s)
        abi::wr_le16(icb + 0x40, 0x0020u);       // Loop preferred, otherwise point-to-point
        icb[0x42] = 4u;                          // R_A_TOV / account timer
    }
    const uint64_t req_pa  = d.dma_pa + static_cast<uint32_t>(offsetof(Qla2DmaMem, req));
    const uint64_t resp_pa = d.dma_pa + static_cast<uint32_t>(offsetof(Qla2DmaMem, resp));
    abi::wr_le16(icb + 0x20, 0u);                              // req out
    abi::wr_le16(icb + 0x22, 0u);                              // resp in
    abi::wr_le16(icb + 0x24, static_cast<uint16_t>(kQueueEntries));
    abi::wr_le16(icb + 0x26, static_cast<uint16_t>(kQueueEntries));
    abi::wr_le64(icb + 0x28, req_pa);
    abi::wr_le64(icb + 0x30, resp_pa);
    blk_mb();

    mb[0] = kMbInitFirmware;
    mb[2] = static_cast<uint16_t>(icb_pa >> 16);
    mb[3] = static_cast<uint16_t>(icb_pa & 0xFFFFu);
    mb[6] = 0u;
    mb[7] = 0u;
    if (!qla2_mailbox(d, ring, mb, 8u, 1u)) {
        usr::KlogLine(ring).s("qla2xxx: INIT_FIRMWARE failed (status=0x").x(mb[0], 4).s(")");
        qla2_release(&d.base, ring);
        return nullptr;
    }

    // 3. Wait briefly for Fibre Channel loop/fabric ready (state == 3).
    for (uint32_t ms = 0; ms < 1000u; ms += 20u) {
        mb[0] = kMbGetFwState;
        if (qla2_mailbox(d, ring, mb, 1u, 2u) && mb[1] == 3u) break;
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 20u, 0));
    }

    uint8_t my_loop_id = 0xFFu;
    mb[0] = kMbGetLoopId;
    if (qla2_mailbox(d, ring, mb, 1u, 2u)) {
        my_loop_id = static_cast<uint8_t>(mb[1] & 0xFFu);
    }

    d.base.name          = "qla2xxx";
    d.base.max_targets   = 16u; // Scan FC Loop IDs 0..15 (standard AL_PA/fabric target range)
    d.base.host_id       = my_loop_id;
    d.base.max_dma_bytes = kBounceBytes;
    d.base.cdb16         = true;
    d.base.dma32         = true;
    d.base.exec_cdb      = qla2_exec_cdb;
    d.base.exec_cdb_sg   = qla2_exec_cdb_sg;
    d.base.release       = qla2_release;
    return attach_scsi_adapter(&d.base, ring);
}

} // namespace blk::scsi
