// Ingenic JZ4780 MSC SD card host block driver, programmed I/O
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/ingenic_msc.h"
#include "common/klog.h"
#include "common/mem.h"
#include "drivers/blk_drv.h"
#include "drivers/sd_common.h"

namespace blk {
namespace {

using namespace usr::ingenic_msc;

constexpr uint32_t kMaxBlocks = 128u;     // of one command; NOB would take 32767

constexpr uint32_t kOcrVoltage = 0x00300000u, kOcrHcs = 1u << 30, kOcrReady = 1u << 31;
constexpr uint32_t kSwitchCheckHs = 0x00FFFFF1u, kSwitchSetHs = 0x80FFFFF1u, kSwitchBytes = 64u;

struct Sd : BlkDev, usr::IngenicMsc {
    uint32_t index = 0;
    uint32_t rca = 0;
    uint64_t retry_at = 0;
    bool sdhc = false;

    // Sleeps until the interrupt of the awaited flag
    struct Waiter {
        abi::IoRing& ring;
        IrqLine* irq;
        template <class Done> bool operator()(uint32_t ms, Done done) { return wait_done(ring, irq, ms, done); }
    };
    Waiter waiter(abi::IoRing& ring) { return {ring, &irq}; }
    bool host_reset(abi::IoRing& ring) {
        return IngenicMsc::host_reset([&](uint32_t ms, auto done) {
            for (Deadline limit(ring, ms); !done();)
                if (limit.passed()) return false;
            return true;
        });
    }
    bool command(abi::IoRing& ring, uint32_t op, uint32_t arg, uint32_t flags, uint32_t* resp = nullptr,
                 uint32_t blocks = 0, uint32_t block_bytes = 512u) {
        return IngenicMsc::command(waiter(ring), op, arg, flags, resp, blocks, block_bytes);
    }
    bool read_data(abi::IoRing& ring, uint8_t* buf, uint32_t bytes) { return IngenicMsc::read_data(waiter(ring), buf, bytes); }
    bool write_data(abi::IoRing& ring, const uint8_t* buf, uint32_t bytes) { return IngenicMsc::write_data(waiter(ring), buf, bytes); }
    bool data_end(abi::IoRing& ring, bool write) { return IngenicMsc::data_end(waiter(ring), write); }

    bool present(abi::IoRing& ring) const {
        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, abi::kDevMapMediaPresent, 100);
        q.aux[0] = index;
        return usr::ring_call(ring, q) == 1;
    }

    void error(abi::IoRing& ring, const char* what) const {
        usr::KlogLine(ring).s("ingenic-mmc: CMD").u(last_cmd).s(" ").s(what).s(", status=").x(last_status)
            .s(" ireg=").x(r32(kIreg));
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
