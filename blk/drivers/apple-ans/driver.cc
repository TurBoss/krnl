// Apple Silicon ANS2 NVMe block storage driver (RTKit + SART + NVMMU Linear SQ)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/apple_rtkit.h"
#include "common/apple_sart.h"
#include "common/cmdline.h"
#include "common/fdt_prop.h"
#include "common/klog.h"
#include "drivers/blk_drv.h"
#include "usr/usr.h"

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

// 128-byte Apple ANS2 NVMMU Transfer Control Block (TCB).
struct NvmmuTcb {
    uint8_t  opcode;
    uint8_t  dma_flags;
    uint16_t command_id;
    uint32_t reserved0;
    uint32_t length;
    uint32_t reserved1;
    uint64_t prp1;
    uint64_t prp2;
    uint64_t reserved2[2];
    uint8_t  aes_iv[16];
    uint8_t  meta[64];
};
static_assert(sizeof(NvmmuTcb) == 128, "Apple NVMMU TCB must be 128 bytes");

constexpr uint8_t kTcbDmaFromDevice = 0x40u; // NVMe -> RAM (Read / Identify)
constexpr uint8_t kTcbDmaToDevice   = 0x80u; // RAM -> NVMe (Write / DSM)

constexpr uint32_t kQDepth            = 64u;
constexpr uint32_t kMaxBatch          = kQDepth - 1u;
constexpr uint32_t kPrpEntriesPerSlot = 64u;
constexpr uint32_t kPrpSlotStride     = kPrpEntriesPerSlot * sizeof(uint64_t); // 512 B
constexpr uint32_t kPrpPoolBytes      = kQDepth * kPrpSlotStride;              // 32 KiB
constexpr uint32_t kBounceBytes       = 65536u;                                // 64 KiB SART-allowed bounce buffer
constexpr uint32_t kMaxDmaBytes       = 262144u;                               // 256 KiB per NVMe command

// Standard NVMe register offsets.
constexpr uintptr_t kRegCap   = 0x00u;
constexpr uintptr_t kRegIntmc = 0x10u;
constexpr uintptr_t kRegCc    = 0x14u;
constexpr uintptr_t kRegCsts  = 0x1Cu;
constexpr uintptr_t kRegAqa   = 0x24u;
constexpr uintptr_t kRegAsq   = 0x28u;
constexpr uintptr_t kRegAcq   = 0x30u;

constexpr uint32_t kCcEnable         = 1u;
constexpr uint32_t kCcShutdown       = 1u << 14;
constexpr uint32_t kCstsReady        = 1u;
constexpr uint32_t kCstsFatal        = 2u;
constexpr uint32_t kCstsShutdown     = 3u << 2;
constexpr uint32_t kCstsShutdownDone = 2u << 2;

// Apple ANS2 hardware register extensions.
constexpr uintptr_t kRegT8132IoqCmds     = 0x1200u; // M4/M5 I/O SQ DMA base address (64-bit)
constexpr uintptr_t kRegT8132IoqCqes     = 0x1208u; // M4/M5 I/O CQ DMA base address (64-bit)
constexpr uintptr_t kRegT8132IoqSize     = 0x1210u; // M4/M5 I/O queue size (0-based qsize)
constexpr uintptr_t kRegMaxPendCmdsCtrl  = 0x1210u; // M1-M3 max pending commands control
constexpr uintptr_t kRegBootStatus       = 0x1300u;
constexpr uint32_t  kBootStatusOk        = 0xDE71CE55u;
constexpr uintptr_t kRegLinearSqCtrl     = 0x24908u;
constexpr uint32_t  kLinearSqEn          = 1u;
constexpr uintptr_t kRegLinearAsqDb      = 0x2490Cu;
constexpr uintptr_t kRegLinearIosqDb     = 0x24910u;

// Apple ANS2 NVMMU register offsets (relative to nvme+0x28100 on M1-M3, or separate DT reg on M4/M5).
constexpr uintptr_t kNvmmuUnifiedOff     = 0x28100u;
constexpr uintptr_t kNvmmuNum            = 0x00u;
constexpr uintptr_t kNvmmuAsqTcbBase     = 0x08u;
constexpr uintptr_t kNvmmuIosqTcbBase    = 0x10u;
constexpr uintptr_t kNvmmuTcbInval       = 0x18u;
constexpr uintptr_t kNvmmuTcbStat        = 0x20u;
constexpr uintptr_t kNvmmuRegSpan        = 0x28u;

struct AnsHwProfile {
    const char* compat;
    bool        separate_nvmmu;
    bool        needs_ioq_register;
};

constexpr AnsHwProfile kAnsProfiles[] = {
    {"apple,t8142-nvme-ans2", true,  true},  // M5
    {"apple,t8132-nvme-ans2", true,  true},  // M4
    {"apple,t8122-nvme-ans2", false, false}, // M3
    {"apple,nvme-ans2",       false, false}, // M1/M2
};

inline bool ans_str_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        ++a, ++b;
    }
    return *a == *b;
}

inline AnsHwProfile select_ans_profile(const char* compat) {
    if (compat && compat[0] != '\0') {
        for (const AnsHwProfile& p : kAnsProfiles) {
            if (ans_str_eq(compat, p.compat)) return p;
        }
    }
    return kAnsProfiles[sizeof(kAnsProfiles) / sizeof(kAnsProfiles[0]) - 1u];
}

struct AnsQueue {
    uintptr_t sq_va = 0u, cq_va = 0u, tcb_va = 0u;
    uint64_t  sq_pa = 0u, cq_pa = 0u, tcb_pa = 0u;
    uint64_t  in_flight = 0u;
    uint16_t  head = 0u, phase = 1u, pending = 0u, next_slot = 0u;
    uint16_t  staged_count = 0u;
    uint8_t   staged_tags[kQDepth]{};
    bool      failed = false;
};

struct AnsDev {
    BlkDev        base;
    uintptr_t     mmio = 0u;
    uintptr_t     nvmmu_mmio = 0u;
    AnsHwProfile  hw = kAnsProfiles[sizeof(kAnsProfiles) / sizeof(kAnsProfiles[0]) - 1u];
    uint32_t      dstrd_bytes = 4u;
    uint32_t      page_shift = 12u;
    uint32_t      page_size = 4096u;
    uint32_t      ready_ms = 5000u;
    uint32_t      lba_shift = 12u; // Apple NVMe defaults to 4 KiB sectors
    uint32_t      io_timeouts = 0u;
    bool          running = false;
    bool          has_sart = false;
    apple::Sart   sart;
    apple::Rtkit  rtkit;
    AnsQueue      admin, io;
    DmaMem        mem;
    uintptr_t     data_va = 0u, prp_va = 0u;
    uint64_t      data_pa = 0u, prp_pa = 0u;
    abi::IoRing*  alloc_ring = nullptr;
    usr::Vec<DmaMem> rtkit_bufs;
};

inline uint32_t ans_r32(uintptr_t mmio, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(mmio + off));
}

inline void ans_w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(v);
}

inline uint64_t ans_r64(uintptr_t mmio, uintptr_t off) {
    const uint64_t lo = ans_r32(mmio, off);
    const uint64_t hi = ans_r32(mmio, off + 4u);
    return lo | (hi << 32);
}

inline void ans_w64(uintptr_t mmio, uintptr_t off, uint64_t v) {
    ans_w32(mmio, off, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    ans_w32(mmio, off + 4u, static_cast<uint32_t>(v >> 32));
}

inline uint32_t align_up(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

bool map_platform_index(abi::IoRing& ring, uint32_t idx, uint32_t expected_kind, abi::PlatformDevInfo& out) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&out),
                               sizeof(out), abi::kDevMapPlatform, 102);
    q.aux[0] = idx;
    q.aux[1] = expected_kind;
    return usr::ring_call(ring, q) == 0 && out.mmio_va != 0u;
}

bool find_phandle_dev(abi::IoRing& ring, uint32_t dev_idx, const char* prop, const char* cells_name,
                      uint32_t expected_kind, abi::PlatformDevInfo& out) {
    abi::DtPhandleTarget target{};
    usr::Vec<uint32_t> cells;
    if (usr::dt_phandle(ring, dev_idx, prop, cells_name, 0u, target, cells) < 0) return false;
    if (target.dev_index == abi::kDtNotPlatform) return false;
    if (expected_kind != 0u && target.kind != expected_kind) return false;
    return map_platform_index(ring, target.dev_index, expected_kind, out);
}

bool find_reg_name_index(const uint8_t* data, size_t len, const char* target, uint32_t& out_idx) {
    uint32_t idx = 0u;
    size_t pos = 0u;
    while (pos < len) {
        const size_t start = pos;
        while (pos < len && data[pos] != 0u) ++pos;
        const size_t slen = pos - start;
        const size_t tlen = usr::cstr_len(target);
        if (slen == tlen && __builtin_memcmp(data + start, target, tlen) == 0) {
            out_idx = idx;
            return true;
        }
        ++pos;
        ++idx;
    }
    return false;
}

bool read_dt_reg_entry(const uint8_t* data, size_t len, uint32_t idx, uint64_t& out_addr, uint64_t& out_size) {
    // Apple Silicon DT nodes use 64-bit address/size cells (16 bytes per entry); fall back to 32-bit cells if compact.
    if (static_cast<size_t>(idx + 1u) * 16u <= len) {
        const size_t off = static_cast<size_t>(idx) * 16u;
        out_addr = abi::rd_be64(data + off);
        out_size = abi::rd_be64(data + off + 8u);
        return out_addr != 0u;
    }
    if (static_cast<size_t>(idx + 1u) * 8u <= len) {
        const size_t off = static_cast<size_t>(idx) * 8u;
        out_addr = abi::rd_be32(data + off);
        out_size = abi::rd_be32(data + off + 4u);
        return out_addr != 0u;
    }
    return false;
}

uintptr_t resolve_nvmmu_mmio(abi::IoRing& ring, const abi::PlatformDevInfo& info, uint32_t dev_idx,
                             const AnsHwProfile& hw) {
    const uintptr_t unified = static_cast<uintptr_t>(info.mmio_va) + kNvmmuUnifiedOff;
    if (!hw.separate_nvmmu) return unified;

    // 1. Check DT "reg" / "reg-names" for a separate "nvmmu" MMIO region.
    usr::Vec<uint8_t> reg_prop, names_prop;
    if (usr::dt_prop(ring, dev_idx, "reg", reg_prop) >= 16) {
        uint32_t nvmmu_idx = 0u;
        bool have_idx = false;
        if (usr::dt_prop(ring, dev_idx, "reg-names", names_prop) > 0) {
            have_idx = find_reg_name_index(names_prop.data(), names_prop.size(), "nvmmu", nvmmu_idx);
        }
        if (!have_idx) {
            // Standard M4/M5 ANS2 reg ordering: (nvme, ans, nvmmu) or (nvme, nvmmu).
            nvmmu_idx = (reg_prop.size() >= 48u) ? 2u : 1u;
            have_idx = (reg_prop.size() >= 32u);
        }
        uint64_t nvmmu_phys = 0u, nvmmu_size = 0u;
        if (have_idx && read_dt_reg_entry(reg_prop.data(), reg_prop.size(), nvmmu_idx, nvmmu_phys, nvmmu_size)) {
            if (nvmmu_size < kNvmmuRegSpan) nvmmu_size = kNvmmuRegSpan;
            // Sub-window inside the already-mapped primary MMIO range.
            if (info.mmio_phys != 0u && nvmmu_phys >= info.mmio_phys &&
                nvmmu_phys - info.mmio_phys + kNvmmuRegSpan <= info.mmio_size) {
                return static_cast<uintptr_t>(info.mmio_va) + static_cast<uintptr_t>(nvmmu_phys - info.mmio_phys);
            }
            // Separate boot-discovered platform mapping covering nvmmu_phys.
            uintptr_t found_va = 0u;
            usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& p) {
                if (p.mmio_va != 0u && p.mmio_phys != 0u && nvmmu_phys >= p.mmio_phys &&
                    nvmmu_phys - p.mmio_phys + kNvmmuRegSpan <= p.mmio_size) {
                    found_va = static_cast<uintptr_t>(p.mmio_va) + static_cast<uintptr_t>(nvmmu_phys - p.mmio_phys);
                    return false;
                }
                return true;
            });
            if (found_va != 0u) return found_va;
        }
    }

    // 2. Optional phandle reference ("apple,nvmmu").
    abi::PlatformDevInfo nvmmu_dev{};
    if (find_phandle_dev(ring, dev_idx, "apple,nvmmu", nullptr, 0u, nvmmu_dev)) {
        return static_cast<uintptr_t>(nvmmu_dev.mmio_va);
    }

    usr::KlogLine(ring).s("apple-ans: separate NVMMU region not mapped, falling back to unified +0x28100");
    return unified;
}

// RTKit buffer allocation callback backed by kernel DMA pages registered in SART.
bool rtkit_alloc_buf(void* ctx, uint8_t /*ep*/, size_t size, uint64_t* out_dva, uintptr_t* out_va) {
    auto* d = static_cast<AnsDev*>(ctx);
    if (!d || !d->alloc_ring) return false;
    const uint32_t bytes = align_up(static_cast<uint32_t>(size ? size : 4096u), 4096u);
    DmaMem buf{};
    if (!buf.alloc(*d->alloc_ring, bytes)) return false;
    if (d->has_sart && !d->sart.add_allowed_region(buf.pa, buf.bytes)) {
        buf.free(*d->alloc_ring);
        return false;
    }
    if (!d->rtkit_bufs.push(buf)) {
        if (d->has_sart) (void)d->sart.remove_allowed_region(buf.pa, buf.bytes);
        buf.free(*d->alloc_ring);
        return false;
    }
    if (out_dva) *out_dva = buf.pa;
    if (out_va) *out_va = buf.va;
    return true;
}

void clear_tcb(uintptr_t tcb_va, uint16_t slot) {
    auto* dst = reinterpret_cast<volatile uint32_t*>(tcb_va + static_cast<size_t>(slot) * sizeof(NvmmuTcb));
    for (size_t i = 0; i < sizeof(NvmmuTcb) / sizeof(uint32_t); ++i) dst[i] = 0u;
}

void write_tcb(uintptr_t tcb_va, uint16_t slot, uint8_t opcode, uint8_t dma_flags,
               uint32_t length, uint64_t prp1, uint64_t prp2) {
    clear_tcb(tcb_va, slot);
    auto* tcb = reinterpret_cast<volatile NvmmuTcb*>(tcb_va) + slot;
    tcb->opcode     = opcode;
    tcb->dma_flags  = dma_flags;
    tcb->command_id = abi::cpu_to_le16(slot);
    tcb->length     = abi::cpu_to_le32(length);
    tcb->prp1       = abi::cpu_to_le64(prp1);
    tcb->prp2       = abi::cpu_to_le64(prp2);
}

// Allocates a free tag, writes both the 64-byte NVMe SQE and 128-byte NVMMU TCB, and stages the tag.
bool ans_post(AnsQueue& q, NvmeSqe cmd, uint8_t dma_flags, uint32_t xfer_bytes) {
    if (q.pending >= kMaxBatch || q.staged_count >= kQDepth) return false;
    uint16_t slot = kQDepth;
    for (uint32_t i = 0; i < kQDepth; ++i) {
        const uint16_t cand = static_cast<uint16_t>((q.next_slot + i) % kQDepth);
        if ((q.in_flight & (uint64_t{1} << cand)) == 0u) {
            slot = cand;
            q.next_slot = static_cast<uint16_t>((cand + 1u) % kQDepth);
            break;
        }
    }
    if (slot >= kQDepth) return false;

    const uint8_t opcode = static_cast<uint8_t>(cmd.cdw0 & 0xFFu);
    cmd.cdw0 = (cmd.cdw0 & 0xFFFFu) | (static_cast<uint32_t>(slot) << 16);

    auto* sq = reinterpret_cast<volatile NvmeSqe*>(q.sq_va) + slot;
    sq->cdw0  = abi::cpu_to_le32(cmd.cdw0);
    sq->nsid  = abi::cpu_to_le32(cmd.nsid);
    sq->rsvd2 = 0u;
    sq->rsvd3 = 0u;
    sq->mptr  = 0u;
    sq->prp1  = abi::cpu_to_le64(cmd.prp1);
    sq->prp2  = abi::cpu_to_le64(cmd.prp2);
    sq->cdw10 = abi::cpu_to_le32(cmd.cdw10);
    sq->cdw11 = abi::cpu_to_le32(cmd.cdw11);
    sq->cdw12 = abi::cpu_to_le32(cmd.cdw12);
    sq->cdw13 = 0u;
    sq->cdw14 = 0u;
    sq->cdw15 = 0u;

    write_tcb(q.tcb_va, slot, opcode, dma_flags, xfer_bytes, cmd.prp1, cmd.prp2);

    q.in_flight |= uint64_t{1} << slot;
    ++q.pending;
    q.staged_tags[q.staged_count++] = static_cast<uint8_t>(slot);
    return true;
}

inline uintptr_t ans_cq_doorbell(const AnsDev* d, const AnsQueue& q) {
    const uint32_t qid = (&q == &d->io) ? 1u : 0u;
    return 0x1000u + (2u * qid + 1u) * d->dstrd_bytes;
}

bool ans_reap(AnsDev* d, abi::IoRing& ring, AnsQueue& q) {
    // Keep RTKit system messages (e.g. syslog) drained while waiting.
    (void)d->rtkit.poll_once();
    bool moved = false;
    for (;;) {
        auto* cqe = reinterpret_cast<volatile NvmeCqe*>(q.cq_va) + q.head;
        const uint16_t st = abi::le16_to_cpu(cqe->status);
        if ((st & 1u) != q.phase) break;
        blk_mb();
        const uint16_t cid = abi::le16_to_cpu(cqe->cid);
        if (cid < kQDepth && (q.in_flight & (uint64_t{1} << cid)) != 0u) {
            q.in_flight &= ~(uint64_t{1} << cid);
            --q.pending;
            if (((st >> 1) & 0x7FFu) != 0u) q.failed = true;
            // Invalidate the NVMMU TCB slot and read TCB status to synchronize.
            ans_w32(d->nvmmu_mmio, kNvmmuTcbInval, cid);
            blk_mb();
            (void)ans_r32(d->nvmmu_mmio, kNvmmuTcbStat);
            clear_tcb(q.tcb_va, cid);
        } else {
            usr::KlogLine(ring).s("apple-ans: unexpected completion cid ").u(cid);
        }
        q.head = static_cast<uint16_t>((q.head + 1u) % kQDepth);
        if (q.head == 0u) q.phase ^= 1u;
        moved = true;
    }
    if (moved) ans_w32(d->mmio, ans_cq_doorbell(d, q), q.head);
    return q.pending == 0u;
}

bool ans_execute(AnsDev* d, abi::IoRing& ring, AnsQueue& q, uint32_t ms) {
    q.failed = false;
    blk_mb();
    const uintptr_t db = (&q == &d->io) ? kRegLinearIosqDb : kRegLinearAsqDb;
    for (uint16_t i = 0; i < q.staged_count; ++i) {
        ans_w32(d->mmio, db, q.staged_tags[i]);
    }
    q.staged_count = 0u;
    return wait_done(ring, &q == &d->io ? &d->base.irq : nullptr, ms,
                     [&] { return ans_reap(d, ring, q); }) && !q.failed;
}

bool ans_wait_ready(AnsDev* d, abi::IoRing& ring, bool ready) {
    uint32_t csts = 0u;
    wait_done(ring, nullptr, d->ready_ms, [&] {
        (void)d->rtkit.poll_once();
        csts = ans_r32(d->mmio, kRegCsts);
        return ((csts & kCstsReady) != 0u) == ready || (ready && (csts & kCstsFatal) != 0u);
    });
    return csts != ~0u && ((csts & kCstsReady) != 0u) == ready;
}

void ans_clear_queue(AnsQueue& q, uint32_t page_size) {
    const uint32_t q_bytes = align_up(kQDepth * sizeof(NvmeSqe), page_size);
    const uint32_t tcb_bytes = align_up(kQDepth * sizeof(NvmmuTcb), page_size);
    for (uint32_t i = 0; i < q_bytes; i += 4u) {
        *reinterpret_cast<volatile uint32_t*>(q.sq_va + i) = 0u;
        *reinterpret_cast<volatile uint32_t*>(q.cq_va + i) = 0u;
    }
    for (uint32_t i = 0; i < tcb_bytes; i += 4u) {
        *reinterpret_cast<volatile uint32_t*>(q.tcb_va + i) = 0u;
    }
    q.in_flight = 0u;
    q.head = q.pending = q.next_slot = q.staged_count = 0u;
    q.phase = 1u;
    q.failed = false;
}

bool ans_stop(AnsDev* d, abi::IoRing& ring) {
    d->running = false;
    const uint32_t cc = ans_r32(d->mmio, kRegCc);
    if ((cc & kCcEnable) != 0u) {
        (void)ans_wait_ready(d, ring, true);
        ans_w32(d->mmio, kRegCc, cc & ~(kCcEnable | kCcShutdown));
    }
    return ans_wait_ready(d, ring, false);
}

bool ans_start(AnsDev* d, abi::IoRing& ring) {
    if (!ans_stop(d, ring)) return false;

    ans_clear_queue(d->admin, d->page_size);
    ans_clear_queue(d->io, d->page_size);
    blk_mb();

    // Program Admin queue + Apple ANS2 NVMMU TCB tables and Linear SQ mode.
    ans_w32(d->mmio, kRegAqa, ((kQDepth - 1u) << 16) | (kQDepth - 1u));
    ans_w64(d->mmio, kRegAsq, d->admin.sq_pa);
    ans_w64(d->mmio, kRegAcq, d->admin.cq_pa);
    ans_w32(d->nvmmu_mmio, kNvmmuNum, kQDepth - 1u);
    ans_w64(d->nvmmu_mmio, kNvmmuAsqTcbBase, d->admin.tcb_pa);
    ans_w64(d->nvmmu_mmio, kNvmmuIosqTcbBase, d->io.tcb_pa);
    if (d->hw.needs_ioq_register) {
        // M4/M5 (t8132/t8142) register I/O queue bases and 0-based depth explicitly via MMIO
        // instead of the legacy M1-M3 MAX_PEND_CMDS_CTRL register.
        ans_w64(d->mmio, kRegT8132IoqCmds, d->io.sq_pa);
        ans_w64(d->mmio, kRegT8132IoqCqes, d->io.cq_pa);
        ans_w32(d->mmio, kRegT8132IoqSize, kQDepth - 1u);
    } else {
        ans_w32(d->mmio, kRegMaxPendCmdsCtrl, (kQDepth << 16) | kQDepth);
    }
    ans_w32(d->mmio, kRegLinearSqCtrl, kLinearSqEn);

    const uint32_t mps = d->page_shift - 12u;
    ans_w32(d->mmio, kRegCc, (4u << 20) | (6u << 16) | (mps << 7) | kCcEnable);
    if (!ans_wait_ready(d, ring, true)) return false;

    // Request 1 I/O SQ + 1 I/O CQ via Set Features (FID=0x07).
    NvmeSqe feat{};
    feat.cdw0  = 0x09u;
    feat.cdw10 = 0x07u;
    feat.cdw11 = 0u;
    (void)ans_post(d->admin, feat, 0u, 0u);
    (void)ans_execute(d, ring, d->admin, kIoTimeoutMs);

    // Create I/O CQ 1.
    NvmeSqe cq{};
    cq.cdw0  = 0x05u;
    cq.prp1  = d->io.cq_pa;
    cq.cdw10 = ((kQDepth - 1u) << 16) | 1u;
    cq.cdw11 = 3u;
    (void)ans_post(d->admin, cq, 0u, 0u);
    if (!ans_execute(d, ring, d->admin, kIoTimeoutMs)) return false;

    // Create I/O SQ 1 paired with CQ 1.
    NvmeSqe sq{};
    sq.cdw0  = 0x01u;
    sq.prp1  = d->io.sq_pa;
    sq.cdw10 = ((kQDepth - 1u) << 16) | 1u;
    sq.cdw11 = (1u << 16) | 1u;
    (void)ans_post(d->admin, sq, 0u, 0u);
    if (!ans_execute(d, ring, d->admin, kIoTimeoutMs)) return false;

    ans_w32(d->mmio, kRegIntmc, 1u);
    d->running = true;
    return true;
}

void ans_release(BlkDev* self, abi::IoRing& ring) {
    auto* d = reinterpret_cast<AnsDev*>(self);
    if (d->running) {
        ans_w32(d->mmio, kRegCc, ans_r32(d->mmio, kRegCc) | kCcShutdown);
        (void)wait_done(ring, nullptr, 5000u, [&] {
            return (ans_r32(d->mmio, kRegCsts) & kCstsShutdown) == kCstsShutdownDone;
        });
    }
    const bool stopped = ans_stop(d, ring);
    (void)d->rtkit.shutdown();
    if (stopped) {
        if (d->has_sart && d->mem.bytes) (void)d->sart.remove_allowed_region(d->mem.pa, d->mem.bytes);
        d->mem.free(ring);
        for (DmaMem& b : d->rtkit_bufs) {
            if (d->has_sart && b.bytes) (void)d->sart.remove_allowed_region(b.pa, b.bytes);
            b.free(ring);
        }
    }
    usr::destroy(d);
}

bool ans_execute_io(AnsDev* d, abi::IoRing& ring) {
    if (ans_execute(d, ring, d->io, kIoTimeoutMs)) {
        d->io_timeouts = 0u;
        return true;
    }
    if (d->io.pending == 0u) return false;
    ++d->io_timeouts;
    if (d->io_timeouts >= 2u) {
        usr::KlogLine(ring).s("apple-ans: repeated timeouts, taking controller offline");
        (void)ans_stop(d, ring);
        return false;
    }
    usr::KlogLine(ring).s("apple-ans: timeout on ").u(d->io.pending).s(" commands, resetting");
    if (!ans_start(d, ring)) usr::KlogLine(ring).s("apple-ans: controller reset failed");
    return false;
}

constexpr size_t kMaxPages = kPrpEntriesPerSlot + 1u;

size_t ans_add_pages(const AnsDev* d, uint64_t* pa, size_t n, uint64_t addr, uint32_t len) {
    const uint64_t pmask = static_cast<uint64_t>(d->page_size - 1u);
    for (uint64_t at = addr; at < addr + len; at = (at & ~pmask) + d->page_size) {
        if (n == kMaxPages || (n != 0u && (at & pmask) != 0u)) return 0u;
        pa[n++] = at;
    }
    return n;
}

bool ans_post_io(AnsDev* d, bool is_write, uint64_t sector, const uint64_t* pa, size_t pages, uint32_t bytes) {
    NvmeSqe sqe{};
    sqe.cdw0 = is_write ? 0x01u : 0x02u;
    sqe.nsid = 1u;
    sqe.prp1 = pa[0];
    // Pick the slot index that ans_post will use (or find first free slot for PRP list binding).
    uint16_t slot = kQDepth;
    for (uint32_t i = 0; i < kQDepth; ++i) {
        const uint16_t cand = static_cast<uint16_t>((d->io.next_slot + i) % kQDepth);
        if ((d->io.in_flight & (uint64_t{1} << cand)) == 0u) {
            slot = cand;
            break;
        }
    }
    if (slot >= kQDepth) return false;

    if (pages == 2u) {
        sqe.prp2 = pa[1];
    } else if (pages > 2u) {
        const uint32_t list = slot * kPrpSlotStride;
        auto* prp = reinterpret_cast<volatile uint64_t*>(d->prp_va + list);
        for (size_t p = 1u; p < pages; ++p) prp[p - 1u] = abi::cpu_to_le64(pa[p]);
        sqe.prp2 = d->prp_pa + list;
    }
    sqe.cdw10 = static_cast<uint32_t>(sector);
    sqe.cdw11 = static_cast<uint32_t>(sector >> 32);
    sqe.cdw12 = (bytes >> d->lba_shift) - 1u;
    return ans_post(d->io, sqe, is_write ? kTcbDmaToDevice : kTcbDmaFromDevice, bytes);
}

// Temporarily grants SART DMA access to caller-provided physical page ranges and revokes on exit.
struct SartGuard {
    AnsDev*  d = nullptr;
    uint64_t pas[apple::kSartMaxEntries]{};
    uint64_t sizes[apple::kSartMaxEntries]{};
    uint32_t count = 0u;

    explicit SartGuard(AnsDev* dev) : d(dev) {}
    ~SartGuard() {
        if (!d || !d->has_sart) return;
        for (uint32_t i = count; i > 0u; --i) {
            (void)d->sart.remove_allowed_region(pas[i - 1u], sizes[i - 1u]);
        }
    }
    SartGuard(const SartGuard&) = delete;
    SartGuard& operator=(const SartGuard&) = delete;

    bool allow(uint64_t addr, uint32_t len) {
        if (!d || !d->has_sart) return true;
        const uint64_t base = addr & ~apple::kSartPageMask;
        const uint64_t end = (addr + len + apple::kSartPageMask) & ~apple::kSartPageMask;
        const uint64_t sz = end - base;
        // Already covered by our permanent driver DMA pool?
        if (base >= d->mem.pa && end <= d->mem.pa + d->mem.bytes) return true;
        if (count >= apple::kSartMaxEntries) return false;
        if (!d->sart.add_allowed_region(base, sz)) return false;
        pas[count] = base;
        sizes[count] = sz;
        ++count;
        return true;
    }
};

bool ans_sync(BlkDev* self, abi::IoRing& ring) {
    auto* d = reinterpret_cast<AnsDev*>(self);
    if (!d->running) return false;
    NvmeSqe flush{};
    flush.nsid = 1u;
    if (!ans_post(d->io, flush, 0u, 0u)) return false;
    return ans_execute_io(d, ring);
}

bool ans_discard(BlkDev* self, abi::IoRing& ring, uint64_t sector, uint64_t count) {
    auto* d = reinterpret_cast<AnsDev*>(self);
    if (!d->running) return false;
    while (count > 0u) {
        const uint32_t chunk = (count > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : static_cast<uint32_t>(count);
        auto* range = reinterpret_cast<volatile uint32_t*>(d->data_va);
        range[0] = 0u;
        range[1] = abi::cpu_to_le32(chunk);
        range[2] = abi::cpu_to_le32(static_cast<uint32_t>(sector & 0xFFFFFFFFu));
        range[3] = abi::cpu_to_le32(static_cast<uint32_t>(sector >> 32));
        blk_mb();
        NvmeSqe dsm{};
        dsm.cdw0  = 0x09u;
        dsm.nsid  = 1u;
        dsm.prp1  = d->data_pa;
        dsm.cdw10 = 0u;
        dsm.cdw11 = 0x04u;
        if (!ans_post(d->io, dsm, kTcbDmaToDevice, 16u)) return false;
        if (!ans_execute_io(d, ring)) return false;
        sector += chunk;
        count -= chunk;
    }
    return true;
}

bool ans_io_direct_sg(BlkDev* self, abi::IoRing& ring, bool is_write, uint64_t sector,
                      const SgSeg* segs, size_t seg_count) {
    auto* d = reinterpret_cast<AnsDev*>(self);
    if (!d->running || !segs || seg_count == 0u) return false;
    const uint64_t pmask = static_cast<uint64_t>(d->page_size - 1u);
    uint64_t pa[kMaxPages];
    size_t pages = 0u;
    uint32_t total = 0u;
    SartGuard guard(d);
    for (size_t i = 0; i < seg_count; ++i) {
        if (segs[i].phys_addr == 0u || segs[i].byte_len == 0u || segs[i].byte_len > kMaxDmaBytes - total) return false;
        if (i + 1u < seg_count && ((segs[i].phys_addr + segs[i].byte_len) & pmask) != 0u) return false;
        pages = ans_add_pages(d, pa, pages, segs[i].phys_addr, segs[i].byte_len);
        if (!pages || !guard.allow(segs[i].phys_addr, segs[i].byte_len)) return false;
        total += segs[i].byte_len;
    }
    if (total == 0u || (total & (d->base.sector_size - 1u)) != 0u) return false;
    if (!ans_post_io(d, is_write, sector, pa, pages, total)) return false;
    return ans_execute_io(d, ring);
}

bool ans_io_direct_batch(BlkDev* self, abi::IoRing& ring, const DirectReq* reqs, size_t count) {
    auto* d = reinterpret_cast<AnsDev*>(self);
    const uint32_t ss_mask = d->base.sector_size - 1u;
    uint64_t pa[kMaxPages];
    for (size_t i = 0; i < count; ++i) {
        const DirectReq& r = reqs[i];
        if (r.phys_buf == 0u || r.byte_len == 0u || r.byte_len > kMaxDmaBytes || (r.byte_len & ss_mask) != 0u) return false;
        if (!ans_add_pages(d, pa, 0u, r.phys_buf, r.byte_len)) return false;
    }
    for (size_t at = 0; at < count;) {
        if (!d->running) return false;
        SartGuard guard(d);
        uint32_t posted = 0u;
        for (; posted < kMaxBatch && at < count; ++posted, ++at) {
            const DirectReq& r = reqs[at];
            if (!guard.allow(r.phys_buf, r.byte_len)) {
                if (posted == 0u) return false;
                break;
            }
            const size_t pages = ans_add_pages(d, pa, 0u, r.phys_buf, r.byte_len);
            if (!ans_post_io(d, r.is_write, r.sector, pa, pages, r.byte_len)) return false;
        }
        if (!ans_execute_io(d, ring)) return false;
    }
    return true;
}

bool ans_bounce_io(AnsDev* d, abi::IoRing& ring, bool is_write, uint64_t sector, uint32_t bytes) {
    uint64_t pa[kMaxPages];
    const size_t pages = ans_add_pages(d, pa, 0u, d->data_pa, bytes);
    if (!pages || !ans_post_io(d, is_write, sector, pa, pages, bytes)) return false;
    return ans_execute_io(d, ring);
}

bool ans_read_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) {
    auto* d = reinterpret_cast<AnsDev*>(self);
    if (!d->running) return false;
    if (len == 0u) return true;
    size_t done = 0u;
    while (done < len) {
        const size_t chunk = (len - done > kBounceBytes) ? kBounceBytes : (len - done);
        if (!ans_bounce_io(d, ring, false, sector + (done >> d->lba_shift), static_cast<uint32_t>(chunk))) return false;
        const auto* src = reinterpret_cast<const volatile uint8_t*>(d->data_va);
        for (size_t i = 0; i < chunk; ++i) out_buf[done + i] = static_cast<char>(src[i]);
        done += chunk;
    }
    return true;
}

bool ans_write_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) {
    auto* d = reinterpret_cast<AnsDev*>(self);
    if (!d->running) return false;
    if (len == 0u) return true;
    size_t done = 0u;
    while (done < len) {
        const size_t chunk = (len - done > kBounceBytes) ? kBounceBytes : (len - done);
        auto* dst = reinterpret_cast<volatile uint8_t*>(d->data_va);
        for (size_t i = 0; i < chunk; ++i) dst[i] = static_cast<uint8_t>(in_buf[done + i]);
        if (!ans_bounce_io(d, ring, true, sector + (done >> d->lba_shift), static_cast<uint32_t>(chunk))) return false;
        done += chunk;
    }
    return true;
}

} // namespace

BlkDev* probe_apple_ans(abi::IoRing& ring, const abi::PlatformDevInfo& info, uint32_t dev_idx) {
    if (info.mmio_va == 0u) return nullptr;
    if (usr::cmdline_has(ring, "nonvme") || usr::cmdline_has(ring, "noans")) return nullptr;

    usr::init_heap(&ring);
    auto* dev = usr::make<AnsDev>();
    if (!dev) return nullptr;
    AnsDev& d = *dev;
    d.mmio = static_cast<uintptr_t>(info.mmio_va);
    d.hw = select_ans_profile(info.compat);
    d.nvmmu_mmio = resolve_nvmmu_mmio(ring, info, dev_idx, d.hw);
    d.alloc_ring = &ring;

    // 1. Discover and initialize SART (DT phandle "apple,sart", fallback to platform lookup).
    abi::PlatformDevInfo sart_info{};
    if (find_phandle_dev(ring, dev_idx, "apple,sart", nullptr, abi::kPlatformAppleSart, sart_info) ||
        usr::find_platform_dev(ring, abi::kPlatformAppleSart, sart_info)) {
        const apple::SartVersion ver = apple::sart_version_from_compat(sart_info.compat);
        d.has_sart = d.sart.init(static_cast<uintptr_t>(sart_info.mmio_va), ver);
    }

    // 2. Discover mailbox (DT phandle "mboxes", fallback to platform lookup) and boot ANS2 via RTKit.
    abi::PlatformDevInfo mbox_info{};
    const bool has_mbox =
        find_phandle_dev(ring, dev_idx, "mboxes", "#mbox-cells", abi::kPlatformAppleMbox, mbox_info) ||
        find_phandle_dev(ring, dev_idx, "mboxes", nullptr, abi::kPlatformAppleMbox, mbox_info) ||
        usr::find_platform_dev(ring, abi::kPlatformAppleMbox, mbox_info);
    if (!has_mbox) {
        usr::KlogLine(ring).s("apple-ans: no RTKit mailbox found");
        usr::destroy(dev);
        return nullptr;
    }

    d.rtkit.init(static_cast<uintptr_t>(mbox_info.mmio_va), apple::mbox_kind_from_compat(mbox_info.compat));
    d.rtkit.set_buf_alloc(rtkit_alloc_buf, &d);
    if (!d.rtkit.boot()) {
        usr::KlogLine(ring).s("apple-ans: RTKit boot failed");
        ans_release(&d.base, ring);
        return nullptr;
    }

    // 3. Wait for ANS2 boot status register (0x1300 == 0xDE71CE55).
    const bool boot_ok = wait_done(ring, nullptr, 5000u, [&] {
        (void)d.rtkit.poll_once();
        return ans_r32(d.mmio, kRegBootStatus) == kBootStatusOk;
    });
    if (!boot_ok) {
        usr::KlogLine(ring).s("apple-ans: boot status timeout (0x").x(ans_r32(d.mmio, kRegBootStatus)).s(")");
        ans_release(&d.base, ring);
        return nullptr;
    }

    // 4. Inspect NVMe CAP for doorbell stride, page size (MPSMIN), and ready timeout.
    const uint64_t cap = ans_r64(d.mmio, kRegCap);
    if (cap == ~0ULL) {
        ans_release(&d.base, ring);
        return nullptr;
    }
    d.dstrd_bytes = 4u << (static_cast<uint32_t>(cap >> 32) & 0xFu);
    const uint32_t mpsmin = static_cast<uint32_t>(cap >> 48) & 0xFu;
    d.page_shift = (mpsmin <= 4u) ? (12u + mpsmin) : 12u;
    d.page_size  = 1u << d.page_shift;
    const uint32_t to = static_cast<uint32_t>(cap >> 24) & 0xFFu;
    d.ready_ms = (to ? to : 1u) * 500u;

    // 5. Allocate one contiguous SART-allowed DMA pool with page_size-aligned queues, TCBs, PRPs, and bounce buffer.
    const uint32_t q_bytes   = align_up(kQDepth * sizeof(NvmeSqe), d.page_size);
    const uint32_t tcb_bytes = align_up(kQDepth * sizeof(NvmmuTcb), d.page_size);
    const uint32_t prp_bytes = align_up(kPrpPoolBytes, d.page_size);
    const uint32_t dat_bytes = align_up(kBounceBytes, d.page_size);
    // Reserve one extra page_size for sub-allocation alignment if kernel page_size < NVMe page_size.
    const uint32_t total_bytes = d.page_size + 4u * q_bytes + 2u * tcb_bytes + prp_bytes + dat_bytes;
    if (!d.mem.alloc(ring, total_bytes)) {
        ans_release(&d.base, ring);
        return nullptr;
    }
    if (d.has_sart && !d.sart.add_allowed_region(d.mem.pa, d.mem.bytes)) {
        usr::KlogLine(ring).s("apple-ans: SART rejected DMA pool");
        ans_release(&d.base, ring);
        return nullptr;
    }

    const uint64_t pad = (d.page_size - (d.mem.pa & (d.page_size - 1u))) & (d.page_size - 1u);
    uint64_t off = pad;
    auto carve = [&](uintptr_t& va, uint64_t& pa, uint32_t bytes) {
        va = d.mem.va + static_cast<uintptr_t>(off);
        pa = d.mem.pa + off;
        off += bytes;
    };
    carve(d.admin.sq_va,  d.admin.sq_pa,  q_bytes);
    carve(d.admin.cq_va,  d.admin.cq_pa,  q_bytes);
    carve(d.admin.tcb_va, d.admin.tcb_pa, tcb_bytes);
    carve(d.io.sq_va,     d.io.sq_pa,     q_bytes);
    carve(d.io.cq_va,     d.io.cq_pa,     q_bytes);
    carve(d.io.tcb_va,    d.io.tcb_pa,    tcb_bytes);
    carve(d.prp_va,       d.prp_pa,       prp_bytes);
    carve(d.data_va,      d.data_pa,      dat_bytes);

    if (!ans_start(&d, ring)) {
        usr::KlogLine(ring).s("apple-ans: NVMe controller start failed");
        ans_release(&d.base, ring);
        return nullptr;
    }

    // 6. Admin Identify Controller (CNS=1).
    bool has_dsm = false;
    {
        NvmeSqe idc{};
        idc.cdw0  = 0x06u;
        idc.nsid  = 0u;
        idc.prp1  = d.data_pa;
        idc.cdw10 = 0x01u;
        if (ans_post(d.admin, idc, kTcbDmaFromDevice, 4096u) && ans_execute(&d, ring, d.admin, kIoTimeoutMs)) {
            const uint16_t oncs = abi::le16_to_cpu(*reinterpret_cast<const volatile uint16_t*>(d.data_va + 520u));
            has_dsm = (oncs & 0x0004u) != 0u;
        }
    }

    // 7. Admin Identify Namespace (CNS=0, NSID=1) for capacity and logical block size.
    {
        NvmeSqe idn{};
        idn.cdw0  = 0x06u;
        idn.nsid  = 1u;
        idn.prp1  = d.data_pa;
        idn.cdw10 = 0x00u;
        if (ans_post(d.admin, idn, kTcbDmaFromDevice, 4096u) && ans_execute(&d, ring, d.admin, kIoTimeoutMs)) {
            const auto* ns = reinterpret_cast<const volatile uint8_t*>(d.data_va);
            const uint8_t flbas = ns[26] & 0x0Fu;
            const uint32_t lbaf = abi::le32_to_cpu(
                *reinterpret_cast<const volatile uint32_t*>(d.data_va + 128u + flbas * 4u));
            const uint32_t lbads = (lbaf >> 16) & 0xFFu;
            if (lbads == 9u || lbads == 11u || lbads == 12u) {
                d.lba_shift = lbads;
                d.base.sector_size = 1u << lbads;
                d.base.sectors = abi::le64_to_cpu(*reinterpret_cast<const volatile uint64_t*>(d.data_va));
            }
        }
    }

    d.base.name = "apple-ans2";
    d.base.max_dma_bytes = kMaxDmaBytes;
    d.base.max_copy_bytes = kBounceBytes;
    d.base.irq.claim(ring, info.irq);
    d.base.read_sector = ans_read_sector;
    d.base.write_sector = ans_write_sector;
    d.base.io_direct_batch = ans_io_direct_batch;
    d.base.io_direct_sg = ans_io_direct_sg;
    d.base.sync = ans_sync;
    if (has_dsm) d.base.discard = ans_discard;
    d.base.release = ans_release;

    usr::KlogLine(ring).s("apple-ans: online (").s(d.hw.compat).s("), sector=").u(d.base.sector_size)
        .s("B, page=").u(d.page_size).s("B");
    return &d.base;
}

} // namespace blk
