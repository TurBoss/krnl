// Model of the STMicro KYRO II for the host test: registers, video memory, core clock and SDRAM, the display's timing
// generator, PLL, LUT and cursor, two I2C buses with a monitor EEPROM and a CH7009 encoder; renders through isp.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/powervr-kyro/test/isp.h"
#include "drivers/powervr-kyro/test/pcore.h"
#include "drivers/powervr-kyro/kyro_regs.h"
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace emu {

namespace K = fb::kyro;

// A register file slave on the bit level: a write's first byte selects the register, later bytes are written to it and the
// following ones; reads return from the selected register on
struct RegSlave {
    uint8_t addr = 0;
    std::vector<uint8_t> regs = std::vector<uint8_t>(256);
    std::vector<std::pair<uint8_t, uint8_t>> writes; // every register write in order
    bool present = true;
    bool scl = true, sda = true, out = true, ack = false, master_ack = false, first = false;
    enum { kIdle, kAddr, kWrite, kRead } mode = kIdle;
    uint32_t bit = 0, byte = 0, ptr = 0;
    bool line_sda() const { return sda && out; }
    void update(bool nscl, bool nsda) {
        if (scl && nscl && sda != nsda) { // start or stop
            mode = nsda ? kIdle : kAddr, bit = byte = 0, out = true, ack = false;
        } else if (!scl && nscl) {
            if (ack && mode == kRead) master_ack = !(nsda && out);
            else if (!ack && (mode == kAddr || mode == kWrite)) byte = byte << 1 | nsda, ++bit;
        } else if (scl && !nscl && mode != kIdle) {
            if (ack) {
                ack = false, out = true;
                if (mode == kAddr) {
                    mode = !present || byte >> 1 != addr ? kIdle : byte & 1 ? kRead : kWrite;
                    first = mode == kWrite;
                    if (mode == kRead) load();
                } else if (mode == kWrite) {
                    if (first) ptr = byte & 0xff, first = false;
                    else writes.push_back({static_cast<uint8_t>(ptr), static_cast<uint8_t>(byte)}), regs[ptr] = static_cast<uint8_t>(byte), ptr = (ptr + 1) & 0xff;
                } else if (master_ack) {
                    ptr = (ptr + 1) & 0xff, load();
                } else {
                    mode = kIdle;
                }
                if (mode != kRead) bit = byte = 0;
            } else if (mode == kRead) {
                if (++bit < 8) out = byte >> (7 - bit) & 1;
                else out = true, ack = true;
            } else if (bit == 8) {
                ack = true, out = mode == kWrite || (present && byte >> 1 == addr) ? false : true;
            }
        }
        scl = nscl, sda = nsda;
    }
    void load() { byte = regs[ptr], bit = 0, out = byte >> 7 & 1; }
};

struct I2cWires {
    DdcSlave eeprom;  // a monitor, or the panel behind a DVI encoder
    RegSlave enc;     // the encoder, only on the 0x064 bus
    bool sda_out = true, scl_out = true;
    bool sda() const { return sda_out && eeprom.line_sda() && enc.line_sda(); }
    bool scl() const { return scl_out; }
    void drive(bool scl, bool sda) {
        scl_out = scl, sda_out = sda;
        eeprom.update(scl, sda), enc.update(scl, sda); // the slaves see the master's levels, the wired AND is read back
    }
};

struct Write {
    uint32_t off, val;
    bool vblank;
};

struct Kyro {
    std::vector<uint32_t> reg = std::vector<uint32_t>(K::kRegsBytes / 4);
    std::vector<uint8_t> vram;
    std::vector<Write> log; // display and core writes in order
    std::function<void(const std::string&)> error = [](const std::string&) {};
    I2cWires ddc, encbus;
    // core clock through configuration word 0x70
    uint16_t cfg70 = 0;
    uint16_t pll_lo = 0, pll_hi = 0, core_pll = 0;
    std::vector<uint16_t> core_plls; // each completed word
    bool pll_clock_running = false;  // the SDRAM clock ran during a PLL change after the first
    bool fast_clock_fails = false;   // the SDRAM clock does not start at 175 MHz
    static constexpr uint16_t kI2cOther = 0x00a0; // bits of the port outside the two lines, kept by every write
    uint32_t line = 0, line_step = 37; // the line counter advances with each read
    uint32_t lut[256]{};
    bool lut_index_fresh = false; // the index was written since the last data word
    uint32_t lut_stale = 0;       // data words without an index before them
    Isp isp;
    bool rendering = false; // started, rendered once the driver looks at the progress counters
    PCore pcore;            // the firmware threads, when the driver boots them

    Kyro() {
        reg[K::kI2cDdc / 4] = reg[K::kI2cEncoder / 4] = kI2cOther | 3;
        ddc.enc.present = false;
        encbus.enc.addr = K::kCh7009Addr;
        encbus.enc.regs[K::kCh7009RegId] = 0x84;
    }
    uint32_t vtotal() const { return reg[K::kVtgV0 / 4] & 0xfff; }
    uint32_t vdisplay() const { return (reg[K::kVtgV2 / 4] & 0xfff) - (reg[K::kVtgV1 / 4] & 0xfff); }
    bool in_vblank() const { return vtotal() && line >= vdisplay() && line < vtotal(); }

    uint32_t read(uint32_t off) {
        if (off >= K::kRegsBytes || (off & 3)) return error("read of register " + std::to_string(off)), 0;
        if (off == K::kLineCount) {
            if (!vtotal()) return 0;
            line = (line + line_step) % vtotal();
            return line;
        }
        if (off == K::kSdramPower) return reg[K::kSdramConf2 / 4] & K::kSdramClockStop || (fast_clock_fails && core_pll == K::kCorePll175) ? 0u : 1u;
        if (rendering && off >= 0xcc0 && off <= K::kRenderSig0) finish_render();
        return reg[off / 4];
    }
    void write(uint32_t off, uint32_t v) {
        if (off >= K::kRegsBytes || (off & 3)) return error("write of register " + std::to_string(off));
        if (off == K::kLutIndex) lut_index_fresh = true;
        if (off == K::kLutData) {
            lut_stale += !lut_index_fresh, lut_index_fresh = false;
            lut[reg[K::kLutIndex / 4] & 255] = v & 0xffffff;
        }
        if (off == K::kStartRender) start_render(v);
        if (off == K::kSoftReset && pcore.booted) error("host write of the reset register while BG3D owns the ISP");
        if (off == K::kThread0 && !(v & 1)) pcore.booted = false, pcore.pending.clear();
        if (off == K::kThread0 && (v & 1)) firmware().boot(reg[K::kThread0Entry / 4], reg[K::kSoftReset / 4], reg[K::kCore1Translation / 4]);
        if (off == K::kDoorbell0 || off == K::kDoorbell1) {
            reg[off / 4] = v;
            return firmware().doorbell(off == K::kDoorbell1, v);
        }
        if (off == K::kSoftReset && !(v & K::kRst3d)) {
            if (rendering) error("3D unit reset during a render");
            reg[K::kRenderSig0 / 4] = 0;
        }
        if ((off >= 0x600 && off < 0x700) || (off >= 0xbfc && off < K::kSdramArb)) return void(reg[off / 4] = v); // render registers stay out of the log
        log.push_back({off, v, in_vblank()});
        reg[off / 4] = v;
    }
    PCore& firmware() {
        pcore.vram = &vram, pcore.error = error;
        pcore.render = [this](const uint32_t* pairs, uint32_t count) { // BG3D loads the pairs, resets and starts the ISP
            if (rendering) return error("BG3D render during a direct render"), false;
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t r = pairs[2 * i];
                if (r >= K::kRegsBytes || (r & 3)) return error("BG3D pair of register " + std::to_string(r)), false;
                reg[r / 4] = pairs[2 * i + 1];
            }
            isp.vram = vram.data(), isp.vram_bytes = vram.size();
            const uint64_t before = isp.renders;
            isp.render(reg);
            const bool ok = isp.err.empty() && isp.renders == before + 1;
            if (!isp.err.empty()) error("ISP: " + isp.err), isp.err.clear();
            return ok;
        };
        return pcore;
    }
    void start_render(uint32_t v) {
        if (v != 1) return error("0x680 write of " + std::to_string(v));
        if (!(reg[K::kSoftReset / 4] & K::kRst3d)) return error("render started with the 3D unit in reset");
        if (rendering) return error("render started during a render");
        rendering = true;
    }
    void finish_render() {
        rendering = false;
        isp.vram = vram.data(), isp.vram_bytes = vram.size();
        isp.render(reg);
        if (!isp.err.empty()) error("ISP: " + isp.err), isp.err.clear();
        reg[K::kRenderSig0 / 4] = static_cast<uint32_t>(isp.renders);
    }
    I2cWires* bus(uint32_t off) { return off == K::kI2cDdc ? &ddc : off == K::kI2cEncoder ? &encbus : nullptr; }
    uint16_t read16(uint32_t off) {
        I2cWires* b = bus(off);
        if (!b) return error("16-bit read of " + std::to_string(off)), 0;
        const uint16_t v = static_cast<uint16_t>(reg[off / 4] & 0xf3u);
        return static_cast<uint16_t>(v | (b->sda() ? K::kI2cSdaIn : 0) | (b->scl() ? K::kI2cSclIn : 0));
    }
    void write16(uint32_t off, uint16_t v) {
        I2cWires* b = bus(off);
        if (!b) return error("16-bit write of " + std::to_string(off));
        if (v & 0xff00) error("I2C port write with bits 15:8 set");
        if ((v & 0xf0) != kI2cOther) error("I2C port write changed bits 7:4");
        reg[off / 4] = v;
        b->drive(v & K::kI2cSclOut, v & K::kI2cSdaOut);
    }
    // PCI configuration 0x70: a byte with its select in 9:8 is taken on the strobe
    void cfg_write16(uint16_t off, uint16_t v) {
        if (off != K::kCfgCorePll) return error("configuration write of " + std::to_string(off));
        if ((v & K::kCorePllStrobe) && !(cfg70 & K::kCorePllStrobe)) {
            if ((v & 0x300) == K::kCorePllLo) pll_lo = v & 0xff;
            else if ((v & 0x300) == K::kCorePllHi) {
                pll_hi = v & 0xff, core_pll = static_cast<uint16_t>(pll_hi << 8 | pll_lo), core_plls.push_back(core_pll);
                if (core_plls.size() > 1 && !(reg[K::kSdramConf2 / 4] & K::kSdramClockStop)) pll_clock_running = true;
            } else {
                error("core PLL strobe of an unknown byte");
            }
        }
        cfg70 = v;
    }
    // Index of the last write of a register in the log, -1: none
    int last(uint32_t off) const {
        for (size_t i = log.size(); i--;)
            if (log[i].off == off) return static_cast<int>(i);
        return -1;
    }
};

} // namespace emu
