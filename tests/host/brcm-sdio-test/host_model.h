// Models of the SD host controllers with a card: the MSC of the Ingenic JZ4780 and SDHCI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "chip_model.h"

struct HostModel {
    explicit HostModel(ChipModel& c) : chip(c) {}
    virtual ~HostModel() = default;
    virtual uint32_t read(uint32_t off, uint32_t bytes) = 0;
    virtual void write(uint32_t off, uint32_t bytes, uint32_t val) = 0;
    virtual bool line() const { return false; }
    void bad(const char* what) { chip.errors.push_back(what); }
    ChipModel& chip;
    uint32_t transfers = 0;
};

// Registers and bits as in Linux jz4740_mmc.c; FIFO requests for eight words or the rest (JZ4780 programming manual 32.6)
struct MscModel final : HostModel {
    using HostModel::HostModel;

    uint32_t read(uint32_t off, uint32_t bytes) override {
        switch (off) {
        case 0x04: return status | (chip.interrupt() ? 1u << 14 : 0u) | (fifo_empty() ? 1u << 6 : 0u);
        case 0x28: return ireg | (chip.interrupt() ? 1u << 7 : 0u) | requests();
        case 0x34: {
            if (bytes != 2u) bad("width of the response FIFO");
            const uint32_t v = resp_at < 3u ? resp[resp_at] : 0u;
            ++resp_at;
            return v;
        }
        case 0x38: {
            uint32_t v = 0;
            for (uint32_t b = 0; b < 4u && pos < data.size(); ++b) v |= uint32_t(data[pos++]) << (b * 8u);
            if (pos >= data.size()) end();
            return v;
        }
        default: return regs[off];
        }
    }

    void write(uint32_t off, uint32_t, uint32_t val) override {
        regs[off] = val;
        if (off == 0x28u) ireg &= ~val;
        if (off == 0x3Cu) {
            for (uint32_t b = 0; b < 4u && data.size() < want; ++b) data.push_back(uint8_t(val >> (b * 8u)));
            if (data.size() == want && writing) {
                const bool ok = chip.write(regs[0x30], data);
                if (!ok) status |= 1u << 2;
                end();
            }
        }
        if (off != 0u) return;
        if (val & 8u) {
            status = 0, ireg = 0, busy = false;
            regs[0x24] = ~0u;
            return;
        }
        if ((val & 3u) == 1u) status &= ~(1u << 8);
        if ((val & 3u) == 2u) status |= 1u << 8;
        if (val & 4u) start();
    }

    bool line() const override { return chip.interrupt() && !(regs.count(0x24) ? regs.at(0x24) & 1u << 7 : 1u); }

    uint32_t module_hz = 24'000'000;

private:
    std::map<uint32_t, uint32_t> regs;
    uint32_t status = 0, ireg = 0, resp[3]{}, resp_at = 0, pos = 0, want = 0;
    Bytes data;
    bool writing = false, busy = false;

    bool fifo_empty() const { return writing || pos >= data.size(); }
    uint32_t requests() const { return !busy ? 0u : writing ? 1u << 6 : pos < data.size() ? 1u << 5 : 0u; }
    void end() { busy = false, ireg |= 1u; }

    void start() {
        const uint32_t op = regs[0x2C] & 0x3Fu, cmdat = regs[0x0C], arg = regs[0x30];
        status &= 1u << 8 | 1u << 14;
        if (busy) bad("command during a transfer");
        if (!(status & 1u << 8)) bad("command without a clock");
        if (module_hz >> regs[0x08] > 25'000'000u) bad("bus too fast");
        uint32_t r = 0;
        resp_at = 0;
        if (!chip.command(op, arg, &r)) {
            status |= 1u << 1;
            return;
        }
        resp[0] = op << 8 | r >> 24, resp[1] = r >> 8 & 0xFFFFu, resp[2] = r & 0xFFu;
        ireg |= 1u << 2;
        if ((cmdat & 7u) != (op == 5u ? 3u : 1u)) bad("response format");
        if (!(cmdat & 8u)) return;
        ++transfers;
        if (op != 53u) bad("data without CMD53");
        if (regs[0x08]) bad("data at a divided clock");
        if (!(cmdat & 1u << 10)) bad("data on one line");
        want = regs[0x18] * regs[0x1C];
        writing = cmdat & 1u << 4;
        busy = true;
        data.clear();
        pos = 0;
        if (writing != bool(arg >> 31)) bad("direction");
        if (!writing) {
            if (!chip.read(arg, data)) status |= 1u << 4;
            if (data.size() != want) bad("BLKLEN and NOB");
        }
    }
};

struct SdhciModel final : HostModel {
    // base_hz 0: the firmware has set clock, power and width up
    SdhciModel(ChipModel& c, uint32_t base_hz) : HostModel(c), module_hz(base_hz) {}

    bool line() const override { return card() && reg(0x38) & 1u << 8; }

    uint32_t read(uint32_t off, uint32_t bytes) override {
        if (bytes != 4u) bad("SDHCI registers take 32 bits here");
        switch (off) {
        case 0x10: return resp;
        case 0x20: {
            uint32_t v = 0;
            for (uint32_t b = 0; b < 4u && pos < data.size(); ++b) v |= uint32_t(data[pos++]) << (b * 8u);
            if (pos == data.size()) status |= failed ? 1u << 15 | 1u << 21 : 2u;
            else if (pos % block == 0u) status |= 1u << 5;
            return v;
        }
        case 0x24: return 0;
        case 0x30: return status | (card() ? 1u << 8 : 0u);
        case 0x2C: return regs[off] | (regs[off] & 1u ? 2u : 0u);
        default: return regs[off];
        }
    }

    void write(uint32_t off, uint32_t bytes, uint32_t val) override {
        if (bytes != 4u) bad("SDHCI registers take 32 bits here");
        if (module_hz && off == last_off && fake::now_us - last_us < gap_us()) bad("write within two card clocks of the last one");
        last_off = off;
        last_us = fake::now_us;
        if (off == 0x2Cu && val & 1u << 24) {
            regs.clear();
            status = 0;
            return;
        }
        if (off == 0x30u) {
            status &= ~val;
            return;
        }
        regs[off] = val;
        if (off == 0x2Cu && val & 3u << 25) {
            stuck = false;
            regs[off] = val & ~(3u << 25);
        }
        if (off == 0x20u) {
            for (uint32_t b = 0; b < 4u && data.size() < want; ++b) data.push_back(uint8_t(val >> (b * 8u)));
            if (data.size() == want) {
                if (chip.write(regs[0x08], data)) status |= 2u;
                else status |= 1u << 15 | 1u << 20, stuck = true;
            } else if (data.size() % block == 0u) status |= 1u << 4;
        }
        if (off == 0x0Cu) start(val);
    }

private:
    std::map<uint32_t, uint32_t> regs;
    uint32_t module_hz, last_off = ~0u;
    uint64_t last_us = 0;

    uint32_t reg(uint32_t off) const { return regs.count(off) ? regs.at(off) : 0u; }
    bool card() const { return chip.interrupt() && reg(0x34) & 1u << 8; }
    uint32_t card_hz() const {
        const uint32_t clk = reg(0x2C), div = (clk >> 8 & 0xFFu) | (clk & 0xC0u) << 2;
        return (clk & 5u) != 5u ? 0u : div ? module_hz / (2u * div) : module_hz;
    }
    uint64_t gap_us() const { return card_hz() && card_hz() <= 400'000u ? 5u : 0u; }

    uint32_t status = 0, resp = 0, pos = 0, want = 0, block = 1;
    Bytes data;
    bool failed = false, stuck = false;

    void start(uint32_t cmd) {
        const uint32_t op = cmd >> 24 & 0x3Fu, arg = regs[0x08];
        if (module_hz) {
            if (!card_hz() || card_hz() > 25'000'000u) bad("clock of the bus");
            if ((reg(0x28) >> 8 & 0xFu) != 0xFu) bad("card without power");
            if ((reg(0x34) & 0xFFFF003Fu) != 0xFFFF003Fu) bad("status bits are off");
            if (cmd & 1u << 21 && (!(reg(0x28) & 2u) || card_hz() < 20'000'000u)) bad("data on one line or at the slow clock");
        }
        if (!chip.command(op, arg, &resp)) {
            status |= 1u << 15 | 1u << 16;
            return;
        }
        status |= 1u;
        if (!(cmd & 1u << 21)) return;
        if (stuck) bad("transfer without a reset after an error");
        ++transfers;
        block = regs[0x04] & 0xFFFu;
        want = block * (regs[0x04] >> 16);
        data.clear();
        pos = 0;
        failed = false;
        if ((regs[0x04] >> 16 > 1u) != bool(cmd & 1u << 5)) bad("multiple blocks");
        if (cmd & 1u << 4) {
            failed = !chip.read(arg, data);
            stuck = failed;
            if (data.size() != want) bad("block size and count");
            status |= 1u << 5;
        } else {
            status |= 1u << 4;
        }
    }
};
