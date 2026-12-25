// Broadcom BCM2835 to BCM2837 SDHOST SD card controller block driver, programmed I/O
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "common/mem.h"
#include "drivers/blk_drv.h"
#include "drivers/sd_common.h"

namespace blk {
namespace {

// Registers and their bits: Linux drivers/mmc/host/bcm2835.c:52-140, there is no public manual
constexpr uint32_t kCmd = 0x00, kArg = 0x04, kTimeout = 0x08, kClockDiv = 0x0C, kRsp0 = 0x10, kStatus = 0x20, kPower = 0x30, kDebug = 0x34,
                   kConfig = 0x38, kByteCount = 0x3C, kData = 0x40, kBlockCount = 0x50, kRegEnd = 0x54;

constexpr uint32_t kCmdNew = 0x8000, kCmdFail = 0x4000, kCmdBusy = 0x800, kCmdNoRsp = 0x400, kCmdLongRsp = 0x200, kCmdWrite = 0x80, kCmdRead = 0x40;

constexpr uint32_t kStBusy = 0x400, kStBlock = 0x200, kStSdio = 0x100, kStDataTimeout = 0x80, kStCmdTimeout = 0x40, kStCrc16 = 0x20,
                   kStCrc7 = 0x10, kStFifo = 0x08, kStData = 0x01;
constexpr uint32_t kStEvents = kStBusy | kStBlock | kStSdio | kStData, kStErrors = kStDataTimeout | kStCmdTimeout | kStCrc16 | kStCrc7 | kStFifo;

constexpr uint32_t kCfgBusyIrq = 1u << 10, kCfgBlockIrq = 1u << 8, kCfgDataIrq = 1u << 4, kCfgSlowCard = 1u << 3, kCfgWideExt = 1u << 2,
                   kCfgWideInt = 1u << 1;

constexpr uint32_t kFsmMask = 0xF, kFsmIdent = 0, kFsmData = 1, kFsmReadWait = 4, kFsmWriteStart = 10;
constexpr uint32_t kForceDataMode = 1u << 19;

constexpr uint32_t kFifoWords = 16, kBurstWords = 8, kFifoThreshold = 4; // a higher one meets a fault of the chip, bcm2835.c:257
constexpr uint32_t kMaxDiv = 0x7FF;
constexpr uint32_t kMaxBlocks = 128;                // of one command; the counter has 9 bits
constexpr uint32_t kCmdTimeoutMs = 100, kDataTimeoutMs = 1000;
constexpr uint32_t kFastestCoreHz = 400'000'000;    // of the chips this is in, when the HAL does not know it

constexpr uint32_t kOcrVoltage = 0x00300000, kOcrHcs = 1u << 30, kOcrReady = 1u << 31;
constexpr uint32_t kSwitchCheckHs = 0x00FFFFF1, kSwitchSetHs = 0x80FFFFF1, kSwitchBytes = 64;

struct Sd : BlkDev {
    uintptr_t base = 0;
    uint32_t module_hz = 0, bus_hz = 0;
    uint32_t config = 0;
    uint32_t seen = 0;          // events of the running command, which the registers forget once they are cleared
    uint32_t rca = 0;
    uint32_t last_cmd = 0;
    uint64_t retry_at = 0;
    bool sdhc = false;

    uint32_t rd(uint32_t off) const { return usr::mmio_le_r32(base + off); }
    void wr(uint32_t off, uint32_t v) const { usr::mmio_le_w32(base + off, v); }

    uint32_t look() {
        const uint32_t st = rd(kStatus);
        if (st & kStEvents) wr(kStatus, st & kStEvents);
        return seen |= st;
    }
    template <class Done>
    bool wait(abi::IoRing& ring, uint32_t ms, Done done) {
        return wait_done(ring, &irq, ms, done, [this] { (void)look(); });
    }

    void set_config(uint32_t v) { wr(kConfig, config = v); }

    void set_clock(uint32_t hz) {
        // Rounded up, so never faster; the divider is the register plus two
        uint32_t div = (module_hz + hz - 1u) / hz;
        div = div < 2u ? 0u : div - 2u;
        if (div > kMaxDiv) div = kMaxDiv;
        bus_hz = module_hz / (div + 2u);
        wr(kClockDiv, div);
        wr(kTimeout, bus_hz / 2u); // 500 ms
    }

    void host_reset(abi::IoRing& ring) {
        wr(kPower, 0);
        wr(kCmd, 0);
        wr(kArg, 0);
        wr(kTimeout, 0xF00000);
        wr(kClockDiv, 0);
        wr(kStatus, 0x7F8);
        wr(kConfig, 0);
        wr(kByteCount, 0);
        wr(kBlockCount, 0);
        wr(kDebug, (rd(kDebug) & ~(0x1Fu << 14 | 0x1Fu << 9)) | kFifoThreshold << 14 | kFifoThreshold << 9);
        usr::sleep_ms(ring, 20);
        wr(kPower, 1);
        usr::sleep_ms(ring, 20);
        // The wide divider at all times: the one for fast cards is too small for core clocks above 250 MHz
        set_config(kCfgSlowCard | kCfgWideInt | kCfgBusyIrq | kCfgBlockIrq | (config & kCfgWideExt));
        if (bus_hz) set_clock(bus_hz);
    }

    // `flags`: the bits of kCmd besides the opcode. A long response fills four words, bits 127:96 first.
    bool command(abi::IoRing& ring, uint32_t op, uint32_t arg, uint32_t flags, uint32_t* resp = nullptr, uint32_t blocks = 0,
                 uint32_t block_bytes = 512) {
        last_cmd = op;
        if (!wait(ring, kCmdTimeoutMs, [&] { return !(rd(kCmd) & kCmdNew); })) return false;
        wr(kStatus, kStErrors | kStEvents);
        seen = 0;
        if (blocks) {
            wr(kByteCount, block_bytes);
            wr(kBlockCount, blocks);
        }
        wr(kArg, arg);
        wr(kCmd, op | flags | kCmdNew);
        const bool busy = (flags & kCmdBusy) != 0;
        const bool done = wait(ring, busy ? kIoTimeoutMs : kCmdTimeoutMs, [&] {
            const uint32_t cmd = rd(kCmd);
            return !(cmd & kCmdNew) && (!busy || (cmd & kCmdFail) || (look() & (kStBusy | kStErrors)));
        });
        (void)look();
        if (!done) return false;
        if (rd(kCmd) & kCmdFail) {
            const bool only_crc = (seen & kStErrors) == kStCrc7;
            wr(kStatus, kStErrors);
            if (op != 41u || !only_crc) { // R3 has no checksum
                leave_wait();
                return false;
            }
            seen &= ~kStErrors;
        }
        if (resp && (flags & kCmdLongRsp)) {
            for (uint32_t i = 0; i < 4u; ++i) resp[3u - i] = rd(kRsp0 + i * 4u);
        } else if (resp) {
            resp[0] = rd(kRsp0);
        }
        return true;
    }

    // The controller waits for a next block, or for CMD12: without either it has to be told that this was all.
    void leave_wait() const {
        const uint32_t dbg = rd(kDebug), fsm = dbg & kFsmMask;
        if (fsm == kFsmReadWait || fsm == kFsmWriteStart) wr(kDebug, dbg | kForceDataMode);
    }
    bool data_end(abi::IoRing& ring, bool write) {
        const uint32_t rest = write ? kFsmWriteStart : kFsmReadWait;
        const bool ok = wait(ring, kDataTimeoutMs, [&] {
            const uint32_t fsm = rd(kDebug) & kFsmMask;
            return fsm == kFsmIdent || fsm == kFsmData || fsm == rest;
        });
        leave_wait();
        return ok && !(look() & kStErrors);
    }

    uint32_t fifo_level() const { return rd(kDebug) >> 4 & 0x1Fu; }

    bool read_data(abi::IoRing& ring, uint8_t* buf, uint32_t bytes) {
        set_config(config | kCfgDataIrq);
        bool ok = true;
        for (uint32_t left = bytes / 4u; left && ok;) {
            const uint32_t need = left < kBurstWords ? left : kBurstWords;
            uint32_t n = fifo_level();
            if (n < need) {
                ok = wait(ring, kDataTimeoutMs, [&] { return (n = fifo_level()) >= need || (look() & kStErrors); }) && n >= need;
                if (!ok) break;
            }
            if (n > left) n = left;
            left -= n;
            for (; n; --n, buf += 4) abi::wr_le32(buf, rd(kData));
        }
        set_config(config & ~kCfgDataIrq);
        return ok && !(look() & kStErrors);
    }

    bool write_data(abi::IoRing& ring, const uint8_t* buf, uint32_t bytes) {
        for (uint32_t done = 0; done < bytes; done += 512u) {
            seen &= ~kStBlock;
            for (uint32_t left = 512u / 4u; left;) {
                const uint32_t need = left < kBurstWords ? left : kBurstWords;
                uint32_t n = kFifoWords - fifo_level();
                if (n < need && !(wait(ring, kDataTimeoutMs, [&] {
                        return (n = kFifoWords - fifo_level()) >= need || (look() & kStErrors);
                    }) && n >= need))
                    return false;
                if (n > left) n = left;
                left -= n;
                for (; n; --n, buf += 4) wr(kData, abi::rd_le32(buf));
            }
            if (!wait(ring, kDataTimeoutMs, [&] { return (look() & (kStBlock | kStErrors)) != 0; }) || (seen & kStErrors)) return false;
        }
        return true;
    }

    void error(abi::IoRing& ring, const char* what) const {
        usr::KlogLine(ring).s("bcm-sdhost: CMD").u(last_cmd).s(" ").s(what).s(", status=").x(seen).s(" debug=").x(rd(kDebug));
    }

    // The card is back in the transfer state and takes data.
    bool ready(abi::IoRing& ring) {
        Deadline limit(ring, kIoTimeoutMs);
        for (;;) {
            uint32_t st = 0;
            if (!command(ring, 13u, rca << 16, 0, &st)) return false;
            if ((st >> 9 & 15u) == 4u && (st & 1u << 8)) return true;
            if (limit.passed()) return false;
        }
    }

    bool transfer(abi::IoRing& ring, uint64_t lba, uint8_t* buf, uint32_t blocks, bool write) {
        const uint32_t arg = static_cast<uint32_t>(sdhc ? lba : lba * 512u);
        const uint32_t op = write ? (blocks > 1u ? 25u : 24u) : (blocks > 1u ? 18u : 17u);
        if (!command(ring, op, arg, write ? kCmdWrite : kCmdRead, nullptr, blocks)) return false;
        bool ok = write ? write_data(ring, buf, blocks * 512u) : read_data(ring, buf, blocks * 512u);
        const uint32_t failed_seen = seen;
        if (blocks > 1u) ok = command(ring, 12u, 0u, kCmdBusy) && ok;
        else ok = data_end(ring, write) && ok;
        if (!ok) {
            last_cmd = op;
            seen |= failed_seen;
            return false;
        }
        return !write || ready(ring);
    }

    // One more attempt after a failure, with the controller reset and the card stopped.
    bool io(abi::IoRing& ring, uint64_t lba, uint8_t* buf, uint32_t blocks, bool write) {
        if (!sectors || lba + blocks > sectors) return false;
        if (transfer(ring, lba, buf, blocks, write)) return true;
        error(ring, write ? "write failed" : "read failed");
        host_reset(ring);
        (void)command(ring, 12u, 0u, kCmdBusy);
        return ready(ring) && transfer(ring, lba, buf, blocks, write);
    }

    // SD_SWITCH function group 1 to high speed: asks first, the status of the switch tells if the card did it.
    bool high_speed(abi::IoRing& ring) {
        uint8_t st[kSwitchBytes];
        const auto ask = [&](uint32_t arg) {
            return command(ring, 6u, arg, kCmdRead, nullptr, 1u, kSwitchBytes) && read_data(ring, st, kSwitchBytes) && data_end(ring, false);
        };
        return ask(kSwitchCheckHs) && (st[13] & 2u) && ask(kSwitchSetHs) && (st[16] & 15u) == 1u;
    }

    bool configure(abi::IoRing& ring) {
        sectors = 0;
        config = 0;
        bus_hz = 0;
        host_reset(ring);
        set_clock(400'000);
        usr::sleep_ms(ring, 1); // 74 clocks for the card to start
        if (!command(ring, 0u, 0u, kCmdNoRsp)) return false;

        uint32_t r = 0;
        const bool v2 = command(ring, 8u, 0x1AAu, 0, &r) && (r & 0xFFu) == 0xAAu;
        uint32_t ocr = 0;
        Deadline limit(ring, 1000u);
        for (;;) {
            if (!command(ring, 55u, 0u, 0) || !command(ring, 41u, kOcrVoltage | (v2 ? kOcrHcs : 0u), 0, &ocr)) return false;
            if (ocr & kOcrReady) break;
            if (limit.passed()) return false;
            usr::sleep_ms(ring, 5u);
        }
        sdhc = (ocr & kOcrHcs) != 0u;

        uint32_t csd[4]{};
        if (!command(ring, 2u, 0u, kCmdLongRsp) || !command(ring, 3u, 0u, 0, &r)) return false;
        rca = r >> 16;
        if (!command(ring, 9u, rca << 16, kCmdLongRsp, csd)) return false;
        const uint64_t count = sd_csd_sectors(csd[0], csd[1], csd[2], sdhc);
        if (!count) return false;
        if (!command(ring, 7u, rca << 16, kCmdBusy)) return false;
        if (!sdhc && !command(ring, 16u, 512u, 0)) return false;

        if (command(ring, 55u, rca << 16, 0) && command(ring, 6u, 2u, 0)) set_config(config | kCfgWideExt);
        set_clock(high_speed(ring) ? 50'000'000u : 25'000'000u);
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

// The slots have no contact that tells of a card, so only its answer does.
bool media_ready(BlkDev* dev, abi::IoRing& ring, bool online) {
    auto* sd = static_cast<Sd*>(dev);
    if (online) {
        // one failed status command alone does not drop a mounted card
        uint32_t st = 0;
        for (unsigned attempt = 0; attempt < 2u; ++attempt)
            if (sd->command(ring, 13u, sd->rca << 16, 0, &st)) return true;
        return false;
    }
    if (usr::clock_us(ring) < sd->retry_at) return false;
    if (!sd->configure(ring)) {
        if (sd->last_cmd != 55u) sd->error(ring, "card setup failed"); // CMD55 is what an empty slot does not answer
        sd->sectors = 0;
        sd->retry_at = usr::clock_us(ring) + 2000000u;
        return false;
    }
    sd->retry_at = 0;
    usr::KlogLine(ring).s("bcm-sdhost: ").s(sd->sdhc ? "SDHC, " : "SD, ").u(static_cast<uint32_t>(sd->sectors >> 11))
        .s(" MiB, ").u(sd->bus_hz / 1000u).s(sd->config & kCfgWideExt ? " kHz, 4 bit" : " kHz, 1 bit");
    return true;
}

} // namespace

BlkDev* probe_bcm_sdhost(abi::IoRing& ring, const abi::PlatformDevInfo& info) {
    if (!info.mmio_va || info.mmio_size < kRegEnd) return nullptr;
    auto* sd = usr::make<Sd>();
    if (!sd) return nullptr;
    sd->base = static_cast<uintptr_t>(info.mmio_va);
    sd->module_hz = info.clock_hz ? info.clock_hz : kFastestCoreHz;
    sd->name = "bcm-sdhost";
    sd->max_copy_bytes = kMaxBlocks * 512u;
    sd->read_sector = read_blocks;
    sd->write_sector = write_blocks;
    sd->sync = [](BlkDev* dev, abi::IoRing& r) { return static_cast<Sd*>(dev)->ready(r); };
    sd->media_ready = media_ready;
    sd->release = [](BlkDev* dev, abi::IoRing&) {
        auto* card = static_cast<Sd*>(dev);
        card->wr(kConfig, 0);
        card->wr(kPower, 0);
        usr::destroy(card);
    };
    sd->wr(kConfig, 0);
    sd->irq.claim(ring, info.irq);
    return sd;
}

} // namespace blk
