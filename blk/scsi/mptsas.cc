// LSI Logic SAS1064 / SAS1068 PCI-X & PCIe Fusion-MPT SAS (MPI v1.5) HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

namespace blk::scsi {
namespace {

// Fusion-MPT v1.5 System Interface MMIO registers (32-bit little-endian, BAR1).
constexpr uintptr_t kMpiDoorbell       = 0x00u;
constexpr uintptr_t kMpiWriteSeq       = 0x04u;
constexpr uintptr_t kMpiHostDiag       = 0x08u;
constexpr uintptr_t kMpiIntrStatus     = 0x30u;
constexpr uintptr_t kMpiIntrMask       = 0x34u;
constexpr uintptr_t kMpiRequestQueue   = 0x40u;
constexpr uintptr_t kMpiReplyQueue     = 0x44u;

constexpr uint32_t kIocStateMask       = 0xF0000000u;
constexpr uint32_t kIocStateReady      = 0x10000000u;
constexpr uint32_t kIocStateOper       = 0x20000000u;
constexpr uint32_t kDoorbellActive     = 0x08000000u;

constexpr uint32_t kDbFuncMsgUnitReset = 0x40000000u;
constexpr uint32_t kDbFuncHandshake    = 0x42000000u;

constexpr uint32_t kDiagWriteEnable    = 0x00000080u;
constexpr uint32_t kDiagResetAdapter   = 0x00000004u;

constexpr uint32_t kHisIopDbStatus     = 0x80000000u;
constexpr uint32_t kHisDoorbellInt     = 0x00000001u;

// MPI v1.5 Message Functions
constexpr uint8_t  kMpiFuncScsiIo      = 0x00u;
constexpr uint8_t  kMpiFuncIocInit     = 0x02u;
constexpr uint8_t  kMpiFuncIocFacts    = 0x03u;
constexpr uint8_t  kMpiFuncPortEnable  = 0x06u;

// SCSI_IO_REQUEST Control field flags
constexpr uint32_t kScsiCtrlWrite      = 0x01000000u;
constexpr uint32_t kScsiCtrlRead       = 0x02000000u;
constexpr uint32_t kScsiCtrlNoData     = 0x00000000u;

// MPI 32-bit Simple SGE flags
constexpr uint32_t kSgeSimple          = 0x10000000u;
constexpr uint32_t kSgeEndOfList       = 0x01000000u;
constexpr uint32_t kSgeHostToIoc       = 0x04000000u;
constexpr uint32_t kSgeEndOfBuf        = 0x40000000u;
constexpr uint32_t kSgeLastElem        = 0x80000000u;

// MPI IOCStatus values
constexpr uint16_t kIocStsMask         = 0x7FFFu;
constexpr uint16_t kIocStsSuccess      = 0x0000u;
constexpr uint16_t kIocStsDataUnderrun = 0x0045u;

constexpr size_t   kFrameBytes         = 128u;
constexpr size_t   kReplyFrames        = 16u;
constexpr size_t   kMaxDirectSges      = (kFrameBytes - 48u) / 8u; // 10 direct 32-bit SGEs
constexpr size_t   kBounceBytes        = 65536u;

struct MptDmaMem {
    uint8_t req[kFrameBytes];                     // 0x0000..0x007F
    uint8_t sense[64];                            // 0x0080..0x00BF
    uint8_t pad[64];                              // 0x00C0..0x00FF
    uint8_t replies[kReplyFrames][kFrameBytes];   // 0x0100..0x08FF
    uint8_t pad2[0x700];                          // 0x0900..0x0FFF
    uint8_t data[kBounceBytes];                   // 0x1000..0x10FFF (64 KiB)
};
static_assert(offsetof(MptDmaMem, data) == 0x1000u);

struct MptHba {
    ScsiHba    base;
    uintptr_t  mmio = 0;
    DmaMem     mem;
    MptDmaMem* dma = nullptr;
    uint32_t   dma_pa = 0;
    uint32_t   next_ctx = 1u;
    uint8_t    max_devices = 16u;
    uint8_t    max_buses = 1u;
};

inline uint32_t r32(uintptr_t b, uintptr_t o) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(b + o));
}
inline void w32(uintptr_t b, uintptr_t o, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(b + o) = abi::cpu_to_le32(v);
    blk_mb();
}

void sleep_1ms(abi::IoRing& ring) {
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 1u, 0));
}

bool wait_db_not_busy(uintptr_t mmio, abi::IoRing& ring) {
    for (uint32_t i = 0; i < 200000u; ++i) {
        if ((r32(mmio, kMpiIntrStatus) & kHisIopDbStatus) == 0u) return true;
        if ((i & 0x3FFFu) == 0x3FFFu) sleep_1ms(ring);
    }
    return false;
}

bool wait_db_intr(uintptr_t mmio, abi::IoRing& ring) {
    for (uint32_t i = 0; i < 200000u; ++i) {
        if ((r32(mmio, kMpiIntrStatus) & kHisDoorbellInt) != 0u) return true;
        if ((i & 0x3FFFu) == 0x3FFFu) sleep_1ms(ring);
    }
    return false;
}

bool mpt_diag_reset(uintptr_t mmio, abi::IoRing& ring) {
    static constexpr uint8_t kKey[5] = {0x04u, 0x0Bu, 0x02u, 0x07u, 0x0Du};
    w32(mmio, kMpiWriteSeq, 0xFFu);
    for (uint8_t k : kKey) w32(mmio, kMpiWriteSeq, k);
    uint32_t diag = r32(mmio, kMpiHostDiag);
    if ((diag & kDiagWriteEnable) == 0u) return false;
    w32(mmio, kMpiHostDiag, diag | kDiagResetAdapter);
    for (uint32_t ms = 0; ms < 500u; ++ms) {
        sleep_1ms(ring);
        if ((r32(mmio, kMpiHostDiag) & kDiagResetAdapter) == 0u) break;
    }
    w32(mmio, kMpiWriteSeq, 0xFFu);
    for (uint32_t ms = 0; ms < 2000u; ++ms) {
        if ((r32(mmio, kMpiDoorbell) & kIocStateMask) == kIocStateReady) return true;
        sleep_1ms(ring);
    }
    return false;
}

bool mpt_ensure_ready(uintptr_t mmio, abi::IoRing& ring) {
    const uint32_t st = r32(mmio, kMpiDoorbell) & kIocStateMask;
    if (st == kIocStateReady) return true;
    if (st == kIocStateOper) {
        w32(mmio, kMpiIntrStatus, 0u);
        w32(mmio, kMpiDoorbell, kDbFuncMsgUnitReset);
        for (uint32_t ms = 0; ms < 1000u; ++ms) {
            if ((r32(mmio, kMpiDoorbell) & kIocStateMask) == kIocStateReady) {
                w32(mmio, kMpiIntrStatus, 0u);
                return true;
            }
            sleep_1ms(ring);
        }
    }
    return mpt_diag_reset(mmio, ring);
}

bool mpt_handshake(uintptr_t mmio, abi::IoRing& ring,
                   const uint32_t* req_dw, uint32_t req_cnt,
                   uint8_t* rep_bytes, size_t rep_cap) {
    if ((r32(mmio, kMpiDoorbell) & kDoorbellActive) != 0u) return false;
    w32(mmio, kMpiIntrStatus, 0u);
    w32(mmio, kMpiDoorbell, kDbFuncHandshake | (req_cnt << 16));
    if (!wait_db_intr(mmio, ring)) return false;
    w32(mmio, kMpiIntrStatus, 0u);

    for (uint32_t i = 0; i < req_cnt; ++i) {
        w32(mmio, kMpiDoorbell, req_dw[i]);
        if (!wait_db_not_busy(mmio, ring)) return false;
    }

    // Read 16-bit reply words; MsgLength (in dwords) is byte 2 of the reply header.
    uint32_t words_needed = 2u;
    for (uint32_t w = 0; w < words_needed; ++w) {
        if (!wait_db_intr(mmio, ring)) return false;
        const uint16_t hw = static_cast<uint16_t>(r32(mmio, kMpiDoorbell) & 0xFFFFu);
        w32(mmio, kMpiIntrStatus, 0u);
        if (rep_bytes && (static_cast<size_t>(w) * 2u + 1u) < rep_cap) {
            rep_bytes[w * 2u]     = static_cast<uint8_t>(hw & 0xFFu);
            rep_bytes[w * 2u + 1u] = static_cast<uint8_t>(hw >> 8);
        }
        if (w == 1u) {
            const uint32_t msg_dwords = hw & 0xFFu;
            if (msg_dwords >= 2u && msg_dwords <= 64u) words_needed = msg_dwords * 2u;
        }
    }
    // Wait for Doorbell Active to clear.
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((r32(mmio, kMpiDoorbell) & kDoorbellActive) == 0u) break;
    }
    w32(mmio, kMpiIntrStatus, 0u);
    return true;
}

bool mpt_wait_reply(MptHba& d, abi::IoRing& ring, uint32_t want_ctx,
                    uint16_t* out_ioc_sts, uint8_t* out_scsi_sts) {
    for (uint32_t spin = 0; spin < 400000u; ++spin) {
        const uint32_t r = r32(d.mmio, kMpiReplyQueue);
        if (r == 0xFFFFFFFFu) {
            if ((spin & 0x3FFFu) == 0x3FFFu) sleep_1ms(ring);
            continue;
        }
        if ((r & 0x80000000u) == 0u) {
            // Turbo Context Reply: IOCStatus = SUCCESS, SCSIStatus = GOOD.
            if (r == want_ctx) {
                if (out_ioc_sts) *out_ioc_sts = kIocStsSuccess;
                if (out_scsi_sts) *out_scsi_sts = kScsiStatusGood;
                return true;
            }
            continue;
        }
        // Address Reply: physical address = (r & 0x7FFFFFFF) << 1.
        const uint32_t rep_pa = (r & 0x7FFFFFFFu) << 1;
        const uint32_t base_pa = d.dma_pa + static_cast<uint32_t>(offsetof(MptDmaMem, replies));
        bool matched = false;
        uint16_t ioc_sts = 0xFFFFu;
        uint8_t scsi_sts = 0xFFu;
        if (rep_pa >= base_pa && rep_pa < base_pa + kReplyFrames * kFrameBytes) {
            blk_mb();
            const uint8_t* rep = d.dma->replies[(rep_pa - base_pa) / kFrameBytes];
            const uint32_t ctx = abi::rd_le32(rep + 8);
            if (ctx == want_ctx) {
                scsi_sts = rep[12];
                ioc_sts  = abi::rd_le16(rep + 14) & kIocStsMask;
                matched  = true;
            }
        }
        // Return reply buffer to IOC immediately.
        w32(d.mmio, kMpiReplyQueue, rep_pa);
        if (matched) {
            if (out_ioc_sts) *out_ioc_sts = ioc_sts;
            if (out_scsi_sts) *out_scsi_sts = scsi_sts;
            return true;
        }
    }
    return false;
}

bool mpt_submit_scsi(MptHba& d, abi::IoRing& ring, uint8_t target, uint8_t lun,
                     const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                     const SgSeg* segs, size_t seg_count, uint32_t total_len,
                     uint8_t* out_status) {
    if (!d.dma || cdb_len == 0 || cdb_len > 16u || seg_count > kMaxDirectSges) return false;
    uint8_t* req = d.dma->req;
    for (size_t i = 0; i < kFrameBytes; ++i) req[i] = 0u;

    const uint32_t ctx = (d.next_ctx++ & 0x7FFFFFFFu) | 1u;
    req[0] = target;
    req[1] = 0u; // Bus 0
    req[2] = 0u; // ChainOffset
    req[3] = kMpiFuncScsiIo;
    req[4] = cdb_len;
    req[5] = sizeof(d.dma->sense);
    d.dma->sense[0] = 0u;
    abi::wr_le32(req + 8, ctx);
    req[13] = lun; // SAM-2 8-byte LUN (byte 1 = single-level LUN)

    const uint32_t ctrl = (dir == ScsiDir::kOut) ? kScsiCtrlWrite
                        : (dir == ScsiDir::kIn)  ? kScsiCtrlRead
                        : kScsiCtrlNoData;
    abi::wr_le32(req + 20, ctrl);
    for (uint8_t i = 0; i < cdb_len; ++i) req[24 + i] = cdb[i];
    abi::wr_le32(req + 40, total_len);
    abi::wr_le32(req + 44, d.dma_pa + static_cast<uint32_t>(offsetof(MptDmaMem, sense)));

    const uint32_t dir_flag = (dir == ScsiDir::kOut) ? kSgeHostToIoc : 0u;
    if (total_len == 0 || seg_count == 0) {
        abi::wr_le32(req + 48, kSgeSimple | kSgeLastElem | kSgeEndOfBuf | kSgeEndOfList);
        abi::wr_le32(req + 52, 0u);
    } else {
        for (size_t i = 0; i < seg_count; ++i) {
            if (segs[i].phys_addr > 0xFFFFFFFFULL || segs[i].byte_len > 0x00FFFFFFu) return false;
            uint32_t fl = kSgeSimple | dir_flag | (segs[i].byte_len & 0x00FFFFFFu);
            if (i + 1u == seg_count) fl |= kSgeLastElem | kSgeEndOfBuf | kSgeEndOfList;
            abi::wr_le32(req + 48 + i * 8u, fl);
            abi::wr_le32(req + 52 + i * 8u, static_cast<uint32_t>(segs[i].phys_addr));
        }
    }
    blk_mb();

    w32(d.mmio, kMpiRequestQueue, d.dma_pa + static_cast<uint32_t>(offsetof(MptDmaMem, req)));

    uint16_t ioc_sts = 0xFFFFu;
    uint8_t scsi_sts = 0xFFu;
    if (!mpt_wait_reply(d, ring, ctx, &ioc_sts, &scsi_sts)) {
        usr::KlogLine(ring).s("mptsas: command timeout on target ").u(target);
        return false;
    }
    if (out_status) *out_status = scsi_sts;
    if (scsi_sts == kScsiStatusCheckCondition && d.dma->sense[0]) d.base.take_sense(d.dma->sense, sizeof(d.dma->sense));
    return (ioc_sts == kIocStsSuccess || ioc_sts == kIocStsDataUnderrun) &&
           (scsi_sts == kScsiStatusGood);
}

bool mpt_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                  const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                  void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<MptHba*>(hba);
    if (!d->dma || buf_len > kBounceBytes) return false;
    if (dir == ScsiDir::kOut && buf && buf_len > 0) {
        __builtin_memcpy(d->dma->data, buf, buf_len);
    }
    SgSeg seg{d->dma_pa + static_cast<uint32_t>(offsetof(MptDmaMem, data)), buf_len};
    const bool ok = mpt_submit_scsi(*d, ring, target, lun, cdb, cdb_len, dir,
                                    buf_len ? &seg : nullptr, buf_len ? 1u : 0u, buf_len, out_status);
    if (ok && dir == ScsiDir::kIn && buf && buf_len > 0) {
        __builtin_memcpy(buf, d->dma->data, buf_len);
    }
    return ok;
}

bool mpt_exec_cdb_sg(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                     const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                     const SgSeg* segs, size_t seg_count, uint8_t* out_status) {
    auto* d = reinterpret_cast<MptHba*>(hba);
    if (!segs || seg_count == 0 || seg_count > kMaxDirectSges) return false;
    uint32_t total = 0;
    for (size_t i = 0; i < seg_count; ++i) total += segs[i].byte_len;
    return mpt_submit_scsi(*d, ring, target, lun, cdb, cdb_len, dir, segs, seg_count, total, out_status);
}

void mpt_release(ScsiHba* hba, abi::IoRing& ring) {
    auto* d = reinterpret_cast<MptHba*>(hba);
    w32(d->mmio, kMpiIntrMask, 0xFFFFFFFFu);
    w32(d->mmio, kMpiDoorbell, kDbFuncMsgUnitReset);
    d->mem.free(ring);
    usr::destroy(d);
}

bool is_mptsas_dev(uint16_t dev) {
    return dev == abi::kPciDevLsiSas1064  || dev == abi::kPciDevLsiSas1064a ||
           dev == abi::kPciDevLsiSas1064e || dev == abi::kPciDevLsiSas1066  ||
           dev == abi::kPciDevLsiSas1066e || dev == abi::kPciDevLsiSas1068  ||
           dev == abi::kPciDevLsiSas1068e;
}

} // namespace

BlkDev* probe_mptsas_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 1) ? abi::pci_bar_va(pinfo, 1) : abi::pci_bar_va(pinfo, 0);
    if (pinfo.vendor != abi::kPciVendLsi || !is_mptsas_dev(pinfo.device) || mmio == 0) return nullptr;
    if (pinfo.cls != abi::kPciClassStorage || (pinfo.sub != 0x00u && pinfo.sub != 0x07u)) return nullptr;

    usr::init_heap(&ring);
    auto* hba = usr::make<MptHba>();
    if (!hba) return nullptr;
    MptHba& d = *hba;
    d.mmio = mmio;

    if (!d.mem.alloc(ring, sizeof(MptDmaMem), kDma32)) {
        usr::destroy(hba);
        return nullptr;
    }
    d.dma    = reinterpret_cast<MptDmaMem*>(d.mem.va);
    d.dma_pa = static_cast<uint32_t>(d.mem.pa);
    usr::pci_dma_on(ring, pinfo);

    // Mask host interrupts; we poll MPI_REPLY_QUEUE directly.
    w32(d.mmio, kMpiIntrMask, 0xFFFFFFFFu);
    if (!mpt_ensure_ready(d.mmio, ring)) {
        usr::KlogLine(ring).s("mptsas: IOC failed to reach READY state");
        mpt_release(&d.base, ring);
        return nullptr;
    }

    // 1. IOC_FACTS handshake (3 dwords).
    uint32_t facts_req[3]{};
    facts_req[0] = static_cast<uint32_t>(kMpiFuncIocFacts) << 24;
    uint8_t facts_rep[128]{};
    if (!mpt_handshake(d.mmio, ring, facts_req, 3u, facts_rep, sizeof(facts_rep))) {
        usr::KlogLine(ring).s("mptsas: IOC_FACTS handshake failed");
        mpt_release(&d.base, ring);
        return nullptr;
    }
    const uint8_t dev_cap = facts_rep[0x2Eu];
    const uint8_t bus_cap = facts_rep[0x2Fu];
    d.max_devices = (dev_cap > 0 && dev_cap <= 32u) ? dev_cap : 16u;
    d.max_buses   = bus_cap ? bus_cap : 1u;

    // 2. IOC_INIT handshake (11 dwords = 44 bytes, MPI v1.5 MSG_IOC_INIT).
    uint8_t init_buf[44]{};
    init_buf[0x00] = 0x02u; // WhoInit = Host Driver
    init_buf[0x03] = kMpiFuncIocInit;
    init_buf[0x05] = d.max_devices;
    init_buf[0x06] = d.max_buses;
    abi::wr_le16(init_buf + 0x0C, static_cast<uint16_t>(kFrameBytes)); // ReplyFrameSize in bytes
    abi::wr_le16(init_buf + 0x28, 0x0105u); // MsgVersion 1.5
    abi::wr_le16(init_buf + 0x2A, 0x0100u); // HeaderVersion 1.0
    uint32_t init_dw[11]{};
    for (size_t i = 0; i < 11u; ++i) init_dw[i] = abi::rd_le32(init_buf + i * 4u);

    uint8_t init_rep[64]{};
    if (!mpt_handshake(d.mmio, ring, init_dw, 11u, init_rep, sizeof(init_rep)) ||
        (r32(d.mmio, kMpiDoorbell) & kIocStateMask) != kIocStateOper) {
        usr::KlogLine(ring).s("mptsas: IOC_INIT failed (doorbell=0x").x(r32(d.mmio, kMpiDoorbell), 8).s(")");
        mpt_release(&d.base, ring);
        return nullptr;
    }

    // 3. Post free Reply Frames to MPI_REPLY_QUEUE.
    for (size_t i = 0; i < kReplyFrames; ++i) {
        const uint32_t rpa = d.dma_pa + static_cast<uint32_t>(offsetof(MptDmaMem, replies) + i * kFrameBytes);
        w32(d.mmio, kMpiReplyQueue, rpa);
    }

    // 4. Send PORT_ENABLE (Port 0) via Request Queue so SAS phys discover targets.
    uint8_t* req = d.dma->req;
    for (size_t i = 0; i < kFrameBytes; ++i) req[i] = 0u;
    const uint32_t pe_ctx = d.next_ctx++;
    req[3] = kMpiFuncPortEnable;
    abi::wr_le32(req + 8, pe_ctx);
    blk_mb();
    w32(d.mmio, kMpiRequestQueue, d.dma_pa + static_cast<uint32_t>(offsetof(MptDmaMem, req)));
    uint16_t pe_sts = 0;
    if (!mpt_wait_reply(d, ring, pe_ctx, &pe_sts, nullptr)) {
        usr::KlogLine(ring).s("mptsas: PORT_ENABLE timed out");
    }

    d.base.name          = "mptsas";
    d.base.max_targets   = d.max_devices;
    d.base.host_id       = 0xFFu; // SAS targets start at TargetID 0
    d.base.max_dma_bytes = kBounceBytes;
    d.base.cdb16         = true;
    d.base.dma32         = true;
    d.base.exec_cdb      = mpt_exec_cdb;
    d.base.exec_cdb_sg   = mpt_exec_cdb_sg;
    d.base.release       = mpt_release;
    return attach_scsi_adapter(&d.base, ring);
}

} // namespace blk::scsi
