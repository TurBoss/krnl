// Synopsys DesignWare MMC (DW-MMC) IDMAC/PIO block driver (Rockchip RK3326 / R36S)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "common/mem.h"
#include "drivers/blk_drv.h"

namespace blk {
namespace {

// Synopsys DesignWare MSHC register offsets
constexpr uint32_t kCtrl     = 0x00u;
constexpr uint32_t kPwren    = 0x04u;
constexpr uint32_t kClkdiv   = 0x08u;
constexpr uint32_t kClksrc   = 0x0Cu;
constexpr uint32_t kClkena   = 0x10u;
constexpr uint32_t kTmout    = 0x14u;
constexpr uint32_t kCtype    = 0x18u;
constexpr uint32_t kBlksiz   = 0x1Cu;
constexpr uint32_t kBytcnt   = 0x20u;
constexpr uint32_t kIntmask  = 0x24u;
constexpr uint32_t kCmdarg   = 0x28u;
constexpr uint32_t kCmd      = 0x2Cu;
constexpr uint32_t kResp0    = 0x30u;
constexpr uint32_t kResp1    = 0x34u;
constexpr uint32_t kResp2    = 0x38u;
constexpr uint32_t kResp3    = 0x3Cu;
constexpr uint32_t kRintsts  = 0x44u;
constexpr uint32_t kStatus   = 0x48u;
constexpr uint32_t kFifoth   = 0x4Cu;
constexpr uint32_t kCdetect  = 0x50u;
constexpr uint32_t kVerid    = 0x6Cu;
constexpr uint32_t kBmod     = 0x80u;
constexpr uint32_t kPldmnd   = 0x84u;
constexpr uint32_t kDbaddr   = 0x88u;
constexpr uint32_t kIdsts    = 0x8Cu;
constexpr uint32_t kIdinten  = 0x90u;
constexpr uint32_t kFifo     = 0x200u; // RK3326 DW-MMC FIFO data port (version >= 2.40a)

// CTRL bits
constexpr uint32_t kCtrlReset    = 1u << 0;
constexpr uint32_t kCtrlFifoRst  = 1u << 1;
constexpr uint32_t kCtrlDmaRst   = 1u << 2;
constexpr uint32_t kCtrlUseIdmac = 1u << 25;

// CMD bits
constexpr uint32_t kCmdRespExp   = 1u << 6;
constexpr uint32_t kCmdRespLong  = 1u << 7;
constexpr uint32_t kCmdCheckCrc  = 1u << 8;
constexpr uint32_t kCmdDataExp   = 1u << 9;
constexpr uint32_t kCmdWrite     = 1u << 10;
constexpr uint32_t kCmdSendStop  = 1u << 12;
constexpr uint32_t kCmdPrvDatWt  = 1u << 13;
constexpr uint32_t kCmdSendInit  = 1u << 15;
constexpr uint32_t kCmdUpdClk    = 1u << 21;
constexpr uint32_t kCmdUseHold   = 1u << 29;
constexpr uint32_t kCmdStart     = 1u << 31;

// RINTSTS bits
constexpr uint32_t kIntCmdDone   = 1u << 2;
constexpr uint32_t kIntDto       = 1u << 3;
constexpr uint32_t kIntTxdr      = 1u << 4;
constexpr uint32_t kIntRxdr      = 1u << 5;
constexpr uint32_t kIntErrMask   = 0x0000BFC2u; // RCRC/DCRC/RTO/DRTO/HTO/FRUN/HLE/SBE/EBE/RE

// STATUS bits
constexpr uint32_t kStFifoEmpty  = 1u << 2;
constexpr uint32_t kStFifoFull   = 1u << 3;
constexpr uint32_t kStDataBusy   = 1u << 9;

// 32-bit IDMAC descriptor (16 bytes, chained)
struct IdmacDesc {
    uint32_t des0; // OWN(31), CES(30), ER(5), CH(4), FS(3), LD(2), DIC(1)
    uint32_t des1; // Buffer 1 size [12:0] (max 4096 bytes per descriptor)
    uint32_t des2; // Buffer 1 physical address
    uint32_t des3; // Next descriptor physical address
};
static_assert(sizeof(IdmacDesc) == 16);

constexpr uint32_t kMaxDesc      = 16u;
constexpr uint32_t kMaxDmaBytes  = kMaxDesc * 4096u; // 64 KiB
constexpr uint32_t kDmaTotal     = 4096u + kMaxDmaBytes; // 4 KiB descriptors + 64 KiB data

inline void dma_barrier() {
#if defined(__aarch64__)
    asm volatile("dsb osh" ::: "memory");
#elif defined(__riscv)
    asm volatile("fence iorw, iorw" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

struct DwMmcDev : BlkDev {
    volatile uint32_t* regs = nullptr;
    DmaMem dma{};
    uint32_t rca = 0;
    uint32_t bus_hz = 50'000'000u;
    uint32_t fifo_off = kFifo;
    bool sdhc = false;
    bool use_dma = false;
    bool pio_only = false;

    uint32_t r32(uint32_t off) const { return abi::le32_to_cpu(regs[off / 4u]); }
    void w32(uint32_t off, uint32_t v) { regs[off / 4u] = abi::cpu_to_le32(v); }

    bool wait_clear(uint32_t off, uint32_t mask, uint32_t loops = 200000u) const {
        for (uint32_t i = 0; i < loops; ++i) if ((r32(off) & mask) == 0u) return true;
        return false;
    }

    bool set_clock(uint32_t target_hz) {
        w32(kClkena, 0u);
        w32(kCmd, kCmdStart | kCmdUpdClk | kCmdPrvDatWt);
        if (!wait_clear(kCmd, kCmdStart)) return false;

        uint32_t div = 0u;
        if (target_hz && bus_hz > target_hz) {
            div = (bus_hz + 2u * target_hz - 1u) / (2u * target_hz);
            if (div > 255u) div = 255u;
        }
        w32(kClkdiv, div);
        w32(kClksrc, 0u);
        w32(kClkena, 1u | (1u << 16)); // enable clock + low-power mode for slot 0
        w32(kCmd, kCmdStart | kCmdUpdClk | kCmdPrvDatWt);
        return wait_clear(kCmd, kCmdStart);
    }

    bool cmd(uint32_t idx, uint32_t arg, uint32_t flags, uint32_t* r0 = nullptr, uint32_t* r1 = nullptr,
             uint32_t* r2 = nullptr, uint32_t* r3 = nullptr) {
        if (!wait_clear(kStatus, kStDataBusy)) return false;
        w32(kRintsts, 0xFFFFFFFFu);
        w32(kCmdarg, arg);
        w32(kCmd, kCmdStart | kCmdUseHold | (idx & 0x3Fu) | flags);
        if (!wait_clear(kCmd, kCmdStart)) return false;

        for (uint32_t i = 0; i < 200000u; ++i) {
            const uint32_t st = r32(kRintsts);
            if (st & kIntErrMask) {
                w32(kRintsts, 0xFFFFFFFFu);
                return false;
            }
            if (st & kIntCmdDone) {
                w32(kRintsts, kIntCmdDone);
                if (r0) *r0 = r32(kResp0);
                if (r1) *r1 = r32(kResp1);
                if (r2) *r2 = r32(kResp2);
                if (r3) *r3 = r32(kResp3);
                return true;
            }
        }
        return false;
    }

    bool init(abi::IoRing& ring) {
        // Card detect bit 0: 0 = card present, 1 = empty slot.
        if ((r32(kCdetect) & 1u) != 0u) return false;

        w32(kPwren, 1u);
        w32(kCtrl, kCtrlReset | kCtrlFifoRst | kCtrlDmaRst);
        if (!wait_clear(kCtrl, kCtrlReset | kCtrlFifoRst | kCtrlDmaRst)) return false;

        w32(kIntmask, 0u);
        w32(kRintsts, 0xFFFFFFFFu);
        w32(kTmout, 0xFFFFFFFFu);
        w32(kCtype, 0u); // 1-bit bus during init
        w32(kFifoth, (2u << 28) | (15u << 16) | 16u); // MSize=8, RX_WMark=15, TX_WMark=16

        if (!set_clock(400'000u)) return false;

        // CMD0: GO_IDLE_STATE
        if (!cmd(0u, 0u, kCmdSendInit)) return false;

        // CMD8: SEND_IF_COND
        uint32_t r0 = 0;
        const bool v2 = cmd(8u, 0x000001AAu, kCmdRespExp | kCmdCheckCrc, &r0) && ((r0 & 0xFFu) == 0xAAu);

        // ACMD41: SD_SEND_OP_COND
        uint32_t ocr = 0;
        const uint32_t arg = (v2 ? (1u << 30) : 0u) | 0x00300000u;
        for (uint32_t i = 0; i < 200u; ++i) {
            if (!cmd(55u, 0u, kCmdRespExp | kCmdCheckCrc)) return false;
            if (!cmd(41u, arg, kCmdRespExp, &ocr)) return false;
            if (ocr & (1u << 31)) break;
            usr::sleep_ms(ring, 5u);
        }
        if (!(ocr & (1u << 31))) return false;
        sdhc = (ocr & (1u << 30)) != 0u;

        // CMD2: ALL_SEND_CID & CMD3: SEND_RELATIVE_ADDR
        if (!cmd(2u, 0u, kCmdRespExp | kCmdRespLong | kCmdCheckCrc)) return false;
        if (!cmd(3u, 0u, kCmdRespExp | kCmdCheckCrc, &r0)) return false;
        rca = r0 & 0xFFFF0000u;

        // CMD9: SEND_CSD (128-bit response in RESP3..RESP0)
        uint32_t csd[4]{};
        if (!cmd(9u, rca, kCmdRespExp | kCmdRespLong | kCmdCheckCrc, &csd[0], &csd[1], &csd[2], &csd[3])) return false;
        const uint32_t csd_struct = (csd[3] >> 30) & 3u;
        if (csd_struct == 1u) {
            const uint64_t c_size = (static_cast<uint64_t>(csd[2] & 0x3Fu) << 16) | ((csd[1] >> 16) & 0xFFFFu);
            sectors = (c_size + 1ULL) * 1024ULL;
        } else {
            const uint32_t read_bl_len = (csd[2] >> 16) & 0xFu;
            const uint32_t c_size = ((csd[2] & 0x3FFu) << 2) | ((csd[1] >> 30) & 3u);
            const uint32_t c_size_mult = (csd[1] >> 15) & 7u;
            sectors = (static_cast<uint64_t>(c_size + 1u) << (c_size_mult + 2u + read_bl_len)) / 512ULL;
        }
        if (!sectors) return false;

        // CMD7: SELECT_CARD
        if (!cmd(7u, rca, kCmdRespExp | kCmdCheckCrc)) return false;
        if (!sdhc) (void)cmd(16u, 512u, kCmdRespExp | kCmdCheckCrc);

        // Switch to 4-bit bus width (ACMD6 arg=2) and 25 MHz operating clock.
        if (cmd(55u, rca, kCmdRespExp | kCmdCheckCrc) && cmd(6u, 2u, kCmdRespExp | kCmdCheckCrc)) {
            w32(kCtype, 1u);
        }
        (void)set_clock(25'000'000u);

        // Allocate 64 KiB 32-bit IDMAC descriptor + data pool (skipped on non-coherent PIO-only hosts).
        if (!pio_only && dma.alloc(ring, kDmaTotal, kDma32)) {
            w32(kBmod, 1u); // SWR
            (void)wait_clear(kBmod, 1u);
            w32(kIdinten, 0u);
            w32(kIdsts, 0xFFFFFFFFu);
            w32(kDbaddr, static_cast<uint32_t>(dma.pa));
            use_dma = true;
        }
        return true;
    }

    bool rw_dma(uint64_t lba, uint8_t* buf, uint32_t blocks, bool write) {
        if (!blocks || blocks * 512u > kMaxDmaBytes || lba + blocks > sectors) return false;
        const uint32_t bytes = blocks * 512u;
        auto* descs = reinterpret_cast<IdmacDesc*>(dma.va);
        auto* data_va = reinterpret_cast<uint8_t*>(dma.va + 4096u);
        const uint32_t desc_pa = static_cast<uint32_t>(dma.pa);
        const uint32_t data_pa = static_cast<uint32_t>(dma.pa + 4096u);

        if (write) __builtin_memcpy(data_va, buf, bytes);

        const uint32_t ndesc = (bytes + 4095u) / 4096u;
        for (uint32_t i = 0; i < ndesc; ++i) {
            const uint32_t chunk = (bytes - i * 4096u > 4096u) ? 4096u : (bytes - i * 4096u);
            uint32_t flags = (1u << 31) | (1u << 4); // OWN | CH
            if (i == 0u) flags |= (1u << 3);         // FS
            if (i + 1u == ndesc) flags |= (1u << 2) | (1u << 5); // LD | ER
            descs[i].des0 = abi::cpu_to_le32(flags);
            descs[i].des1 = abi::cpu_to_le32(chunk);
            descs[i].des2 = abi::cpu_to_le32(data_pa + i * 4096u);
            descs[i].des3 = abi::cpu_to_le32(i + 1u < ndesc ? (desc_pa + (i + 1u) * 16u) : 0u);
        }
        dma_barrier();

        w32(kCtrl, r32(kCtrl) | kCtrlFifoRst | kCtrlDmaRst);
        (void)wait_clear(kCtrl, kCtrlFifoRst | kCtrlDmaRst);
        w32(kCtrl, r32(kCtrl) | kCtrlUseIdmac);
        w32(kBmod, (1u << 7) | (1u << 1)); // DE | FB
        w32(kIdsts, 0xFFFFFFFFu);
        w32(kDbaddr, desc_pa);
        w32(kBlksiz, 512u);
        w32(kBytcnt, bytes);

        const uint32_t arg = sdhc ? static_cast<uint32_t>(lba) : static_cast<uint32_t>(lba * 512ULL);
        uint32_t flags = kCmdRespExp | kCmdCheckCrc | kCmdDataExp | kCmdPrvDatWt | (write ? kCmdWrite : 0u);
        uint32_t op = write ? 24u : 17u;
        if (blocks > 1u) {
            flags |= kCmdSendStop;
            op = write ? 25u : 18u;
        }
        w32(kPldmnd, 1u);
        if (!cmd(op, arg, flags)) return false;

        bool ok = false;
        for (uint32_t i = 0; i < 400000u; ++i) {
            const uint32_t st = r32(kRintsts);
            if (st & kIntErrMask) break;
            if (st & kIntDto) {
                w32(kRintsts, 0xFFFFFFFFu);
                ok = true;
                break;
            }
        }
        w32(kBmod, 0u);
        w32(kCtrl, r32(kCtrl) & ~kCtrlUseIdmac);
        if (!ok) return false;
        if (!write) {
            dma_barrier();
            __builtin_memcpy(buf, data_va, bytes);
        }
        return true;
    }

    bool rw_pio(uint64_t lba, uint8_t* buf, bool write) {
        if (lba >= sectors) return false;
        w32(kCtrl, (r32(kCtrl) & ~kCtrlUseIdmac) | kCtrlFifoRst);
        (void)wait_clear(kCtrl, kCtrlFifoRst);
        w32(kBlksiz, 512u);
        w32(kBytcnt, 512u);
        const uint32_t arg = sdhc ? static_cast<uint32_t>(lba) : static_cast<uint32_t>(lba * 512ULL);
        const uint32_t flags = kCmdRespExp | kCmdCheckCrc | kCmdDataExp | kCmdPrvDatWt | (write ? kCmdWrite : 0u);
        if (!cmd(write ? 24u : 17u, arg, flags)) return false;

        for (uint32_t i = 0; i < 128u; ++i) {
            if (write) {
                for (uint32_t s = 0; s < 100000u && (r32(kStatus) & kStFifoFull); ++s) {}
                w32(fifo_off, abi::rd_le32(buf + i * 4u));
            } else {
                for (uint32_t s = 0; s < 100000u && (r32(kStatus) & kStFifoEmpty); ++s) {}
                abi::wr_le32(buf + i * 4u, r32(fifo_off));
            }
        }
        for (uint32_t i = 0; i < 200000u; ++i) {
            const uint32_t st = r32(kRintsts);
            if (st & kIntErrMask) { w32(kRintsts, 0xFFFFFFFFu); return false; }
            if (st & (kIntDto | kIntRxdr | kIntTxdr)) {
                if (st & kIntDto) { w32(kRintsts, 0xFFFFFFFFu); return true; }
            }
        }
        return false;
    }
};

bool dw_read(BlkDev* dev, abi::IoRing&, uint64_t sector, char* buf, size_t len) {
    auto* d = static_cast<DwMmcDev*>(dev);
    if (!buf || !len) return false;
    if (d->use_dma && (len & 511u) == 0u) {
        size_t done = 0;
        while (done < len) {
            const size_t chunk = (len - done < kMaxDmaBytes) ? (len - done) : kMaxDmaBytes;
            if (!d->rw_dma(sector + done / 512u, reinterpret_cast<uint8_t*>(buf + done),
                           static_cast<uint32_t>(chunk / 512u), false)) return false;
            done += chunk;
        }
        return true;
    }
    uint8_t tmp[512];
    size_t done = 0;
    while (done < len) {
        const size_t chunk = (len - done < 512u) ? (len - done) : 512u;
        uint8_t* dst = (chunk == 512u) ? reinterpret_cast<uint8_t*>(buf + done) : tmp;
        if (d->use_dma) {
            if (!d->rw_dma(sector + done / 512u, dst, 1u, false)) return false;
        } else if (!d->rw_pio(sector + done / 512u, dst, false)) {
            return false;
        }
        if (chunk < 512u) for (size_t i = 0; i < chunk; ++i) buf[done + i] = static_cast<char>(tmp[i]);
        done += chunk;
    }
    return true;
}

bool dw_write(BlkDev* dev, abi::IoRing&, uint64_t sector, const char* buf, size_t len) {
    auto* d = static_cast<DwMmcDev*>(dev);
    if (!buf || !len || (len & 511u) != 0u) return false;
    if (d->use_dma) {
        size_t done = 0;
        while (done < len) {
            const size_t chunk = (len - done < kMaxDmaBytes) ? (len - done) : kMaxDmaBytes;
            if (!d->rw_dma(sector + done / 512u, const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(buf + done)),
                           static_cast<uint32_t>(chunk / 512u), true)) return false;
            done += chunk;
        }
        return true;
    }
    for (size_t done = 0; done < len; done += 512u) {
        if (!d->rw_pio(sector + done / 512u, const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(buf + done)), true))
            return false;
    }
    return true;
}

} // namespace

BlkDev* probe_dw_mmc(abi::IoRing& ring, const abi::PlatformDevInfo& info) {
    if (!info.mmio_va || info.mmio_size < 0x400u) return nullptr;
    auto* d = usr::make<DwMmcDev>();
    if (!d) return nullptr;
    d->regs = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(info.mmio_va));
    d->fifo_off = ((d->r32(kVerid) & 0xFFFFu) < 0x240Au) ? 0x100u : kFifo;
    d->pio_only = __builtin_memcmp(info.compat, "starfive,jh7110-mmc", 20) == 0;
    if (info.clock_hz) d->bus_hz = info.clock_hz;
    d->name = "dw-mmc";
    d->sector_size = 512u;
    d->max_copy_bytes = d->pio_only ? 4096u : kMaxDmaBytes;
    d->read_sector = dw_read;
    d->write_sector = dw_write;
    d->sync = [](BlkDev* dev, abi::IoRing&) -> bool {
        auto* card = static_cast<DwMmcDev*>(dev);
        for (uint32_t i = 0; i < 1000u; ++i) {
            uint32_t st = 0;
            if (!card->cmd(13u, card->rca << 16, kCmdRespExp | kCmdCheckCrc, &st)) return false;
            if (((st >> 9) & 0xFu) == 4u && (st & (1u << 8))) return true; // TRAN + READY_FOR_DATA
        }
        return false;
    };
    d->release = [](BlkDev* dev, abi::IoRing& r) {
        auto* card = static_cast<DwMmcDev*>(dev);
        if (card->use_dma) card->dma.free(r);
        usr::destroy(card);
    };
    if (!d->init(ring)) {
        usr::destroy(d);
        return nullptr;
    }
    usr::KlogLine(ring).s("dw-mmc: ").s(d->sdhc ? "SDHC " : "SDSC ").u(static_cast<uint32_t>(d->sectors >> 11))
        .s(d->use_dma ? " MiB (IDMAC)" : " MiB (PIO)");
    return d;
}

} // namespace blk
