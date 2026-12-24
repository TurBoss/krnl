// Ingenic JZ4780 MSC SD card host block driver, programmed I/O
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "common/mem.h"
#include "drivers/blk_drv.h"
#include "drivers/sd_common.h"

namespace blk {
namespace {

// Registers and bits: Linux drivers/mmc/host/jz4740_mmc.c:30-112
constexpr uint32_t kStrpcl = 0x00u, kStatus = 0x04u, kClkrt = 0x08u, kCmdat = 0x0Cu;
constexpr uint32_t kBlklen = 0x18u, kNob = 0x1Cu, kImask = 0x24u, kIreg = 0x28u;
constexpr uint32_t kCmd = 0x2Cu, kArg = 0x30u, kResFifo = 0x34u, kRxFifo = 0x38u, kTxFifo = 0x3Cu;
constexpr uint32_t kLpm = 0x40u, kDmac = 0x44u, kRegEnd = 0x48u;

constexpr uint32_t kStrpclReset = 1u << 3, kStrpclStartOp = 1u << 2, kStrpclClockStart = 2u, kStrpclClockStop = 1u;

constexpr uint32_t kStatusResetting = 1u << 15, kStatusClkEn = 1u << 8, kStatusFifoEmpty = 1u << 6;
constexpr uint32_t kStatusCrcRes = 1u << 5, kStatusTimeoutRes = 1u << 1;
constexpr uint32_t kStatusReadErr = (1u << 4) | (1u << 0), kStatusWriteErr = (1u << 3) | (1u << 2);

constexpr uint32_t kCmdatBus4 = 1u << 10, kCmdatInit = 1u << 7, kCmdatBusy = 1u << 6;
constexpr uint32_t kCmdatWrite = 1u << 4, kCmdatData = 1u << 3;
constexpr uint32_t kRspNone = 0u, kRspR1 = 1u, kRspR2 = 2u, kRspR3 = 3u, kRspMask = 7u;

constexpr uint32_t kIrqTxReq = 1u << 6, kIrqRxReq = 1u << 5, kIrqEndCmd = 1u << 2, kIrqPrgDone = 1u << 1, kIrqDataDone = 1u << 0;

// Above 25 MHz: drive and sample a quarter phase late; the clock stops while the bus idles (jz4740_mmc.c:906)
constexpr uint32_t kLpmFast = (1u << 31) | (1u << 29) | (1u << 0);

constexpr uint32_t kMaxClkDiv = 7u;       // CLKRT divides by 2^n
constexpr uint32_t kFifoBytes = 32u;      // a FIFO request stands for eight words (jz4740_mmc.c:527,571)
constexpr uint32_t kMaxBlocks = 128u;     // of one command; NOB would take 32767
constexpr uint32_t kCmdTimeoutMs = 1000u, kDataTimeoutMs = 5000u;

constexpr uint32_t kOcrVoltage = 0x00300000u, kOcrHcs = 1u << 30, kOcrReady = 1u << 31;
constexpr uint32_t kSwitchCheckHs = 0x00FFFFF1u, kSwitchSetHs = 0x80FFFFF1u, kSwitchBytes = 64u;

struct Sd : BlkDev {
    volatile uint8_t* regs = nullptr;
    uint32_t index = 0;
    uint32_t module_hz = 0;
    uint32_t bus_hz = 0;
    uint32_t bus_width = 0;   // CMDAT bits
    uint32_t rca = 0;
    uint32_t last_cmd = 0, last_status = 0;
    uint64_t retry_at = 0;
    bool sdhc = false;
    bool send_init = false;

    uint32_t r32(uint32_t off) const { return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(regs + off)); }
    uint32_t r16(uint32_t off) const { return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(regs + off)); }
    void w32(uint32_t off, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(regs + off) = abi::cpu_to_le32(v); }
    void w16(uint32_t off, uint32_t v) { *reinterpret_cast<volatile uint16_t*>(regs + off) = abi::cpu_to_le16(static_cast<uint16_t>(v)); }
    void w8(uint32_t off, uint32_t v) { regs[off] = static_cast<uint8_t>(v); }

    bool present(abi::IoRing& ring) const {
        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, abi::kDevMapMediaPresent, 100);
        q.aux[0] = index;
        return usr::ring_call(ring, q) == 1;
    }

    void error(abi::IoRing& ring, const char* what) const {
        usr::KlogLine(ring).s("ingenic-mmc: CMD").u(last_cmd).s(" ").s(what).s(", status=").x(last_status)
            .s(" ireg=").x(r32(kIreg));
    }

    // Only the awaited flag reaches the interrupt line; `fail` are STATUS bits that end the wait as well.
    bool wait_flag(abi::IoRing& ring, uint32_t flag, uint32_t fail, uint32_t ms) {
        w32(kImask, ~flag);
        const bool done = wait_done(ring, &irq, ms, [&] { return (r32(kIreg) & flag) || (r32(kStatus) & fail); });
        w32(kImask, ~0u);
        last_status = r32(kStatus);
        return done && !(last_status & fail);
    }

    bool clock_stop() {
        w16(kStrpcl, kStrpclClockStop);
        for (uint32_t i = 0; i < 100000u; ++i)
            if (!(r32(kStatus) & kStatusClkEn)) return true;
        return false;
    }

    void set_clock(uint32_t hz) {
        uint32_t div = 0, rate = module_hz;
        for (; rate > hz && div < kMaxClkDiv; ++div) rate >>= 1;
        (void)clock_stop();
        w16(kClkrt, div);
        w32(kLpm, rate > 25'000'000u ? kLpmFast : 0u);
        bus_hz = rate;
    }

    bool host_reset(abi::IoRing& ring) {
        w16(kStrpcl, kStrpclReset);
        Deadline limit(ring, 100u);
        while (r32(kStatus) & kStatusResetting)
            if (limit.passed()) return false;
        w32(kImask, ~0u);
        w32(kIreg, ~0u);
        w32(kDmac, 0u);
        if (bus_hz) set_clock(bus_hz);
        return true;
    }

    // `flags`: response format, kCmdatBusy, kCmdatData and kCmdatWrite. R2 fills four words, bits 127:96 first.
    bool command(abi::IoRing& ring, uint32_t op, uint32_t arg, uint32_t flags, uint32_t* resp = nullptr,
                 uint32_t blocks = 0, uint32_t block_bytes = 512u) {
        last_cmd = op;
        if (!clock_stop()) {
            last_status = r32(kStatus);
            return false;
        }
        uint32_t cmdat = bus_width | flags;
        if (send_init) cmdat |= kCmdatInit;
        send_init = false;
        if (flags & kCmdatData) {
            w16(kBlklen, block_bytes);
            w16(kNob, blocks);
        }
        w32(kIreg, kIrqEndCmd | kIrqPrgDone | kIrqDataDone);
        w8(kCmd, op);
        w32(kArg, arg);
        w32(kCmdat, cmdat);
        w16(kStrpcl, kStrpclClockStart | kStrpclStartOp);

        const uint32_t rsp = flags & kRspMask;
        const uint32_t fail = rsp == kRspNone ? 0u : rsp == kRspR3 ? kStatusTimeoutRes : kStatusTimeoutRes | kStatusCrcRes;
        const bool ok = wait_flag(ring, kIrqEndCmd, fail, kCmdTimeoutMs);
        w32(kIreg, kIrqEndCmd);
        if (!ok) return false;

        if (rsp == kRspR2) {
            uint32_t word = r16(kResFifo);
            for (uint32_t i = 0; i < 4u; ++i) {
                uint32_t v = word << 24;
                word = r16(kResFifo);
                v |= word << 8;
                word = r16(kResFifo);
                v |= word >> 8;
                if (resp) resp[i] = v;
            }
        } else if (rsp != kRspNone) {
            uint32_t v = r16(kResFifo) << 24;
            v |= r16(kResFifo) << 8;
            v |= r16(kResFifo) & 0xFFu;
            if (resp) resp[0] = v;
        }
        if (flags & kCmdatBusy) {
            const bool idle = wait_flag(ring, kIrqPrgDone, 0u, kDataTimeoutMs);
            w32(kIreg, kIrqPrgDone);
            return idle;
        }
        return true;
    }

    bool read_data(abi::IoRing& ring, uint8_t* buf, uint32_t bytes) {
        for (uint32_t done = 0; done < bytes;) {
            if (!wait_flag(ring, kIrqRxReq, kStatusReadErr, kDataTimeoutMs)) return false;
            const uint32_t end = bytes - done < kFifoBytes ? bytes : done + kFifoBytes;
            for (; done < end; done += 4u) abi::wr_le32(buf + done, r32(kRxFifo));
        }
        // at times one word more than requested is in the FIFO (jz4740_mmc.c:617)
        for (uint32_t i = 0; i < 1000u && !(r32(kStatus) & kStatusFifoEmpty); ++i) (void)r32(kRxFifo);
        return true;
    }

    bool write_data(abi::IoRing& ring, const uint8_t* buf, uint32_t bytes) {
        for (uint32_t done = 0; done < bytes;) {
            if (!wait_flag(ring, kIrqTxReq, kStatusWriteErr, kDataTimeoutMs)) return false;
            const uint32_t end = bytes - done < kFifoBytes ? bytes : done + kFifoBytes;
            for (; done < end; done += 4u) w32(kTxFifo, abi::rd_le32(buf + done));
        }
        return true;
    }

    bool data_end(abi::IoRing& ring, bool write) {
        const bool ok = wait_flag(ring, kIrqDataDone, write ? kStatusWriteErr : kStatusReadErr, kDataTimeoutMs);
        w32(kIreg, kIrqDataDone);
        return ok;
    }

    // The card is back in the transfer state and takes data.
    bool ready(abi::IoRing& ring) {
        Deadline limit(ring, kIoTimeoutMs);
        for (;;) {
            uint32_t st = 0;
            if (!command(ring, 13u, rca << 16, kRspR1, &st)) return false;
            if (((st >> 9) & 15u) == 4u && (st & (1u << 8))) return true;
            if (limit.passed()) return false;
        }
    }

    bool transfer(abi::IoRing& ring, uint64_t lba, uint8_t* buf, uint32_t blocks, bool write) {
        const uint32_t arg = sdhc ? static_cast<uint32_t>(lba) : static_cast<uint32_t>(lba * 512u);
        const uint32_t op = write ? (blocks > 1u ? 25u : 24u) : (blocks > 1u ? 18u : 17u);
        if (!command(ring, op, arg, kRspR1 | kCmdatData | (write ? kCmdatWrite : 0u), nullptr, blocks)) return false;
        bool ok = (write ? write_data(ring, buf, blocks * 512u) : read_data(ring, buf, blocks * 512u)) && data_end(ring, write);
        const uint32_t failed_cmd = last_cmd, failed_status = last_status;
        if (blocks > 1u && !command(ring, 12u, 0u, kRspR1 | (write ? kCmdatBusy : 0u)) && ok) return false;
        if (!ok) {
            last_cmd = failed_cmd;
            last_status = failed_status;
            return false;
        }
        return !write || ready(ring);
    }

    // One more attempt after a failure, with the controller reset and the card stopped.
    bool io(abi::IoRing& ring, uint64_t lba, uint8_t* buf, uint32_t blocks, bool write) {
        if (!sectors || lba + blocks > sectors) return false;
        if (transfer(ring, lba, buf, blocks, write)) return true;
        error(ring, write ? "write failed" : "read failed");
        if (!present(ring) || !host_reset(ring)) return false;
        (void)command(ring, 12u, 0u, kRspR1);
        return ready(ring) && transfer(ring, lba, buf, blocks, write);
    }

    // SD_SWITCH function group 1 to high speed: asks first, the status of the switch tells if the card did it.
    bool high_speed(abi::IoRing& ring) {
        uint8_t st[kSwitchBytes];
        const uint32_t flags = kRspR1 | kCmdatData;
        if (!command(ring, 6u, kSwitchCheckHs, flags, nullptr, 1u, kSwitchBytes) || !read_data(ring, st, kSwitchBytes) ||
            !data_end(ring, false) || !(st[13] & 2u))
            return false;
        return command(ring, 6u, kSwitchSetHs, flags, nullptr, 1u, kSwitchBytes) && read_data(ring, st, kSwitchBytes) &&
               data_end(ring, false) && (st[16] & 15u) == 1u;
    }

    bool configure(abi::IoRing& ring) {
        sectors = 0;
        bus_width = 0;
        bus_hz = 0;
        if (!host_reset(ring)) return false;
        set_clock(400'000u);
        send_init = true;
        if (!command(ring, 0u, 0u, kRspNone)) return false;

        uint32_t r = 0;
        const bool v2 = command(ring, 8u, 0x1AAu, kRspR1, &r) && (r & 0xFFu) == 0xAAu;
        uint32_t ocr = 0;
        Deadline limit(ring, 1000u);
        for (;;) {
            if (!command(ring, 55u, 0u, kRspR1) || !command(ring, 41u, kOcrVoltage | (v2 ? kOcrHcs : 0u), kRspR3, &ocr)) return false;
            if (ocr & kOcrReady) break;
            if (limit.passed()) return false;
            usr::sleep_ms(ring, 5u);
        }
        sdhc = (ocr & kOcrHcs) != 0u;

        uint32_t csd[4]{};
        if (!command(ring, 2u, 0u, kRspR2) || !command(ring, 3u, 0u, kRspR1, &r)) return false;
        rca = r >> 16;
        if (!command(ring, 9u, rca << 16, kRspR2, csd)) return false;
        const uint64_t count = sd_csd_sectors(csd[0], csd[1], csd[2], sdhc);
        if (!count) return false;
        if (!command(ring, 7u, rca << 16, kRspR1 | kCmdatBusy)) return false;
        if (!sdhc && !command(ring, 16u, 512u, kRspR1)) return false;

        if (command(ring, 55u, rca << 16, kRspR1) && command(ring, 6u, 2u, kRspR1)) bus_width = kCmdatBus4;
        set_clock(module_hz > 25'000'000u && high_speed(ring) ? 50'000'000u : 25'000'000u);
        if (!ready(ring)) return false;
        sectors = count;
        return true;
    }
};

bool read_blocks(BlkDev* dev, abi::IoRing& ring, uint64_t sector, char* buf, size_t len) {
    auto* sd = static_cast<Sd*>(dev);
    if (!buf || !len) return false;
    auto* out = reinterpret_cast<uint8_t*>(buf);
    size_t done = 0;
    for (const size_t whole = len & ~size_t{511}; done < whole;) {
        const uint32_t blocks = whole - done < kMaxBlocks * 512u ? static_cast<uint32_t>((whole - done) / 512u) : kMaxBlocks;
        if (!sd->io(ring, sector + done / 512u, out + done, blocks, false)) return false;
        done += blocks * 512u;
    }
    if (done < len) {
        uint8_t tmp[512];
        if (!sd->io(ring, sector + done / 512u, tmp, 1u, false)) return false;
        __builtin_memcpy(out + done, tmp, len - done);
    }
    return true;
}

bool write_blocks(BlkDev* dev, abi::IoRing& ring, uint64_t sector, const char* buf, size_t len) {
    auto* sd = static_cast<Sd*>(dev);
    if (!buf || !len || (len & 511u)) return false;
    auto* in = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(buf));
    for (size_t done = 0; done < len;) {
        const uint32_t blocks = len - done < kMaxBlocks * 512u ? static_cast<uint32_t>((len - done) / 512u) : kMaxBlocks;
        if (!sd->io(ring, sector + done / 512u, in + done, blocks, true)) return false;
        done += blocks * 512u;
    }
    return true;
}

bool media_ready(BlkDev* dev, abi::IoRing& ring, bool online) {
    auto* sd = static_cast<Sd*>(dev);
    if (!sd->present(ring)) {
        sd->retry_at = 0;
        return false;
    }
    if (online) {
        // one failed status command alone does not drop a mounted card
        uint32_t st = 0;
        for (unsigned attempt = 0; attempt < 2u; ++attempt)
            if (sd->command(ring, 13u, sd->rca << 16, kRspR1, &st)) return true;
        return false;
    }

    if (usr::clock_us(ring) < sd->retry_at) return false;
    usr::sleep_ms(ring, 20); // contacts settle
    if (!sd->present(ring)) return false;
    if (!sd->configure(ring) || !sd->present(ring)) {
        sd->error(ring, "card setup failed");
        sd->sectors = 0;
        sd->retry_at = usr::clock_us(ring) + 1000000u;
        return false;
    }
    sd->retry_at = 0;
    usr::KlogLine(ring).s("ingenic-mmc: ").s(sd->sdhc ? "SDHC, " : "SD, ").u(static_cast<uint32_t>(sd->sectors >> 11))
        .s(" MiB, ").u(sd->bus_hz / 1000u).s(sd->bus_width ? " kHz, 4 bit" : " kHz, 1 bit");
    return true;
}

} // namespace

BlkDev* probe_ingenic_mmc(abi::IoRing& ring, const abi::PlatformDevInfo& info, uint32_t index) {
    if (!info.mmio_va || info.mmio_size < kRegEnd || !info.clock_hz) return nullptr;
    auto* sd = usr::make<Sd>();
    if (!sd) return nullptr;
    sd->regs = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(info.mmio_va));
    sd->module_hz = info.clock_hz;
    sd->index = index;
    sd->name = "ingenic-mmc";
    sd->max_copy_bytes = kMaxBlocks * 512u;
    sd->read_sector = read_blocks;
    sd->write_sector = write_blocks;
    sd->sync = [](BlkDev* dev, abi::IoRing& r) { return static_cast<Sd*>(dev)->ready(r); };
    sd->media_ready = media_ready;
    sd->release = [](BlkDev* dev, abi::IoRing& r) {
        auto* card = static_cast<Sd*>(dev);
        (void)card->host_reset(r);
        usr::destroy(card);
    };
    sd->w32(kImask, ~0u);
    sd->irq.claim(ring, info.irq);
    return sd;
}

} // namespace blk
