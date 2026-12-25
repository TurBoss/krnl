// SDIO card on the MSC of an Ingenic JZ4780, programmed I/O
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ingenic_msc.h"
#include "common/sdio.h"

namespace usr {

// Commands are polled, the interrupt line is for the card alone.
struct MscSdioHost final : SdioHost {
    MscSdioHost(abi::IoRing& ring, uint64_t regs, uint32_t module_hz, uint32_t line) : ring_(ring) {
        irq = line;
        msc.regs = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(regs));
        msc.module_hz = module_hz;
        msc.wait_irq = false;
    }

    bool command(uint32_t op, uint32_t arg, SdioResp type, uint32_t* resp) override {
        using namespace ingenic_msc;
        // R4 comes without a CRC like R3 (Linux jz4740_mmc.c, mmc_resp_type)
        const uint32_t flags = type == SdioResp::kR4 ? kRspR3 : kRspR1;
        return msc.command(Waiter{ring_}, op, arg, flags, resp);
    }

    bool transfer(uint32_t arg, uint32_t* resp, uint8_t* buf, uint32_t block_bytes, uint32_t blocks, bool write) override {
        using namespace ingenic_msc;
        Waiter wait{ring_};
        const uint32_t bytes = blocks * block_bytes;
        const bool ok = msc.command(wait, 53u, arg, kRspR1 | kCmdatData | (write ? kCmdatWrite : 0u), resp, blocks, block_bytes) &&
                        (write ? msc.write_data(wait, buf, bytes) : msc.read_data(wait, buf, bytes)) && msc.data_end(wait, write);
        if (!ok) (void)reset();
        return ok;
    }

    bool set_bus(uint32_t hz, bool wide) override {
        msc.bus_width = wide ? ingenic_msc::kCmdatBus4 : 0u;
        if (!msc.bus_hz) {
            if (!reset()) return false;
            msc.send_init = true;
        }
        msc.set_clock(hz);
        return true;
    }

    bool enable_card_irq(bool on) override {
        card_irq_on_ = on;
        msc.w32(ingenic_msc::kImask, on ? ~ingenic_msc::kIrqSdio : ~0u);
        return true;
    }

    // Both follow the level of DAT1 in the interrupt period (JZ4780 programming manual 32.6.3, 32.6.12, 32.7.9.1).
    bool card_irq() const override {
        return (msc.r32(ingenic_msc::kStatus) & ingenic_msc::kStatusSdioInt) || (msc.r32(ingenic_msc::kIreg) & ingenic_msc::kIrqSdio);
    }

    IngenicMsc msc;

private:
    // Commands take microseconds: looks for a while before it sleeps.
    struct Waiter {
        abi::IoRing& ring;
        template <class Done> bool operator()(uint32_t ms, Done done) const {
            for (uint32_t i = 0; i < 4096u; ++i)
                if (done()) return true;
            for (const uint64_t start = clock_us(ring);;) {
                const uint64_t used = clock_us(ring) - start;
                if (done()) return true;
                if (used >= ms * 1000ull) return done();
                if (used > 2000u) sleep_ms(ring, 1u);
            }
        }
    };

    bool reset() {
        const bool ok = msc.host_reset(Waiter{ring_});
        if (card_irq_on_) (void)enable_card_irq(true);
        return ok;
    }

    abi::IoRing& ring_;
    bool card_irq_on_ = false;
};

} // namespace usr
