// NVIDIA Fermi display: VBIOS init script interpreter for the output device (IED) scripts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Opcode semantics follow nouveau nvkm/subdev/bios/init.c. Memory (RAM restrict), GPIO and DP AUX
// opcodes are not implemented: GPIO and RAM restrict stop the script, AUX behaves as an absent channel.

#include "disp.h"

namespace fb::nvf {
namespace {

constexpr uint32_t kMaxOps = 100000, kMaxNest = 16;
constexpr uint8_t kConnEdp = 0x47;

class Init {
public:
    Init(Device& d, const Bios& b, uint32_t crystal, const InitArgs& a)
        : d_(d), b_(b), m_(d.mmio), crystal_(crystal), a_(a) {}

    bool run(uint16_t offset) {
        off_ = offset;
        return exec() && !abort_;
    }

private:
    // ---- execution state (init_exec / init_exec_set / init_exec_inv / init_exec_force) ----
    [[nodiscard]] bool on() const { return exec_ == 1 || (exec_ & 5) == 5; }
    void set(bool e) { exec_ = e ? (exec_ & 0xfd) : (exec_ | 0x02); }
    void force(bool e) { exec_ = e ? (exec_ | 0x04) : (exec_ & 0xfb); }

    int or_id() { return on() && a_.or_id >= 0 ? a_.or_id : 0; }
    int link() { return on() && a_.link ? (a_.link == 2) : 0; }
    int head() { return on() && a_.head >= 0 ? a_.head : 0; }

    // ---- register access with the NV50 head/OR/link address mangling (init_nvreg) ----
    uint32_t nvreg(uint32_t reg) {
        reg &= ~3u;
        if (reg & 0x80000000u) {
            reg += static_cast<uint32_t>(head()) * 0x800u;
            reg &= ~0x80000000u;
        }
        if (reg & 0x40000000u) {
            reg += static_cast<uint32_t>(or_id()) * 0x800u;
            reg &= ~0x40000000u;
            if (reg & 0x20000000u) {
                reg += static_cast<uint32_t>(link()) * 0x80u;
                reg &= ~0x20000000u;
            }
        }
        return reg;
    }
    // Addresses outside the 16 MiB BAR0 register space are ignored instead of accessed.
    uint32_t rd32(uint32_t reg) {
        reg = nvreg(reg);
        return on() && !(reg & ~0x00fffffcu) ? m_.rd(reg) : 0;
    }
    void wr32(uint32_t reg, uint32_t v) {
        reg = nvreg(reg);
        if (on() && !(reg & ~0x00fffffcu)) m_.wr(reg, v);
    }
    uint32_t mask(uint32_t reg, uint32_t clr, uint32_t set) {
        reg = nvreg(reg);
        if (!on() || (reg & ~0x00fffffcu)) return 0;
        return m_.mask(reg, clr, set);
    }

    // ---- legacy VGA ports, byte-wide at 0x601000 on NV50+ (engine/disp/vga.c) ----
    volatile uint8_t* port(uint16_t p) { return reinterpret_cast<volatile uint8_t*>(m_.base()) + 0x601000 + p; }
    uint8_t rdport(uint16_t p) { return on() ? *port(p) : 0; }
    void wrport(uint16_t p, uint8_t v) {
        if (on()) *port(p) = v;
    }
    uint8_t rdvgai(uint16_t p, uint8_t idx) {
        if (!on() || (p != 0x3c4 && p != 0x3ce && p != 0x3d4)) return 0;
        *port(p) = idx;
        return *port(static_cast<uint16_t>(p + 1));
    }
    void wrvgai(uint16_t p, uint8_t idx, uint8_t v) {
        if (!on() || (p != 0x3c4 && p != 0x3ce && p != 0x3d4)) return;
        *port(p) = idx;
        *port(static_cast<uint16_t>(p + 1)) = v;
    }

    // ---- I2C (init_i2c bus index mapping) ----
    bool bus(uint8_t index, CcbEntry& e) {
        if (index == 0xff || index == 0x80) index = ccb_default(b_, false);
        else if (index == 0x81) index = ccb_default(b_, true);
        return ccb_entry(b_, index, e) && e.type != kCcbUnused;
    }
    int rdi2cr(uint8_t index, uint8_t addr, uint8_t reg) {
        CcbEntry e;
        return bus(index, e) && on() ? i2c_rd_reg(m_, e, addr, reg) : -1;
    }
    void wri2cr(uint8_t index, uint8_t addr, uint8_t reg, uint8_t v) {
        CcbEntry e;
        if (bus(index, e) && on()) (void)i2c_wr_reg(m_, e, addr, reg, v);
    }

    void prog_pll(uint32_t id, uint32_t khz) {
        if (on() && !pll_set(d_, b_, crystal_, id, khz)) ++warnings_;
    }
    void delay_ms(uint32_t ms) { delay_us(m_, ms * 1000u); }

    // ---- BIT 'I' init tables ----
    uint16_t table(uint32_t off) {
        BitEntry e;
        if (!bit_entry(b_, 'I', e) || e.length < off + 2) return 0;
        return b_.rd16(e.offset + off);
    }
    bool cond_met(uint8_t c) {
        const uint16_t t = table(0x06);
        if (!t) return false;
        const uint32_t reg = b_.rd32(t + c * 12u), msk = b_.rd32(t + c * 12u + 4), val = b_.rd32(t + c * 12u + 8);
        return (rd32(reg) & msk) == val;
    }
    bool io_cond_met(uint8_t c) {
        const uint16_t t = table(0x08);
        if (!t) return false;
        const uint32_t e = t + c * 5u;
        return (rdvgai(b_.rd16(e), b_.rd8(e + 2)) & b_.rd8(e + 3)) == b_.rd8(e + 4);
    }
    bool io_flag_cond_met(uint8_t c) {
        const uint16_t t = table(0x0a);
        if (!t) return false;
        const uint32_t e = t + c * 9u;
        const uint8_t io = static_cast<uint8_t>((rdvgai(b_.rd16(e), b_.rd8(e + 2)) & b_.rd8(e + 3)) >> b_.rd8(e + 4));
        return (b_.rd8(b_.rd16(e + 5) + io) & b_.rd8(e + 7)) == b_.rd8(e + 8);
    }
    static uint32_t shift(uint32_t v, uint8_t s) { return s < 0x80 ? v >> s : v << (0x100 - s); }

    uint32_t tmds_reg(uint8_t tmds) {
        static constexpr uint32_t kOffs[13] = {0, 0, 0x8, 0, 0x2000, 0, 0, 0, 0x2008, 0, 0, 0, 0x2000};
        static constexpr uint32_t kTable[4] = {0x6808b0, 0x6808b8, 0x6828b0, 0x6828b8};
        if (tmds >= 0x80) {
            if (!a_.outp || a_.outp->or_mask >= 13) return 0;
            uint32_t off = kOffs[a_.outp->or_mask];
            if (tmds == 0x81) off ^= 8;
            return 0x6808b0 + off;
        }
        return tmds < 4 ? kTable[tmds] : 0;
    }

    bool sub(uint16_t addr) {
        if (nested_ >= kMaxNest) return !(abort_ = true);
        const uint16_t save = off_;
        off_ = addr;
        if (!exec()) return false;
        off_ = save;
        return true;
    }

    uint8_t r8(uint32_t o) { return b_.rd8(off_ + o); }
    uint16_t r16(uint32_t o) { return b_.rd16(off_ + o); }
    uint32_t r32(uint32_t o) { return b_.rd32(off_ + o); }

    bool exec();
    bool op(uint8_t opcode);

    Device& d_;
    const Bios& b_;
    const Mmio& m_;
    uint32_t crystal_;
    InitArgs a_;
    uint8_t exec_ = 1;
    uint16_t off_ = 0, repeat_ = 0, repend_ = 0;
    uint32_t nested_ = 0, ops_ = 0, warnings_ = 0;
    bool abort_ = false;
};

bool Init::exec() {
    ++nested_;
    while (off_ && !abort_) {
        if (++ops_ > kMaxOps || !op(r8(0))) {
            abort_ = true;
            break;
        }
    }
    --nested_;
    return !abort_;
}

bool Init::op(uint8_t opcode) {
    switch (opcode) {
    case 0x32: { // IO_RESTRICT_PROG
        const uint8_t conf = static_cast<uint8_t>((rdvgai(r16(1), r8(3)) & r8(4)) >> r8(5));
        const uint8_t count = r8(6);
        const uint32_t reg = r32(7);
        off_ += 11;
        for (uint8_t i = 0; i < count; ++i, off_ += 4)
            if (i == conf) wr32(reg, r32(0));
        return true;
    }
    case 0x33: { // REPEAT
        uint8_t count = r8(1);
        const uint16_t save = repeat_;
        off_ += 2;
        repeat_ = repend_ = off_;
        while (count--) {
            off_ = repeat_;
            if (!exec()) return false;
        }
        off_ = repend_;
        repeat_ = save;
        return true;
    }
    case 0x34: { // IO_RESTRICT_PLL
        const uint8_t conf = static_cast<uint8_t>((rdvgai(r16(1), r8(3)) & r8(4)) >> r8(5));
        const int8_t iofc = static_cast<int8_t>(r8(6));
        const uint8_t count = r8(7);
        const uint32_t reg = r32(8);
        off_ += 12;
        for (uint8_t i = 0; i < count; ++i, off_ += 2) {
            if (i != conf) continue;
            uint32_t khz = r16(0) * 10u;
            if (iofc > 0 && io_flag_cond_met(static_cast<uint8_t>(iofc))) khz *= 2;
            prog_pll(reg, khz);
        }
        return true;
    }
    case 0x36: // END_REPEAT
        off_ += 1;
        if (repeat_) repend_ = off_, off_ = 0;
        return true;
    case 0x37: { // COPY
        const uint32_t reg = r32(1);
        const uint8_t sh = r8(5), smask = r8(6), idx = r8(9), msk = r8(10);
        const uint16_t p = r16(7);
        off_ += 11;
        uint8_t v = rdvgai(p, idx) & msk;
        v = static_cast<uint8_t>(v | (shift(rd32(reg), sh) & smask));
        wrvgai(p, idx, v);
        return true;
    }
    case 0x38: off_ += 1, exec_ ^= 0x02; return true; // NOT
    case 0x39: { // IO_FLAG_CONDITION
        const uint8_t c = r8(1);
        off_ += 2;
        if (!io_flag_cond_met(c)) set(false);
        return true;
    }
    case 0x3a: { // GENERIC_CONDITION
        const uint8_t c = r8(1), size = r8(2);
        off_ += 3;
        switch (c) {
        case 0: // internal DP connector
            if (!a_.outp || conn_type(b_, a_.outp->connector) != kConnEdp) set(false);
            break;
        case 1:
        case 2: break; // SPPLL selection needs the DP output table; nouveau warns and continues
        case 5:        // ASSR support read over AUX, which is absent
        case 7: set(false); break;
        default: off_ += size; break;
        }
        return true;
    }
    case 0x3b:
    case 0x3c: { // IO_MASK_OR / IO_OR
        const uint8_t idx = r8(1);
        const int o = or_id();
        off_ += 2;
        const uint8_t v = rdvgai(0x3d4, idx);
        wrvgai(0x3d4, idx, static_cast<uint8_t>(opcode == 0x3b ? v & ~(1u << o) : v | (1u << o)));
        return true;
    }
    case 0x47:
    case 0x48: { // ANDN_REG / OR_REG
        const uint32_t reg = r32(1), msk = r32(5);
        off_ += 9;
        if (opcode == 0x47) mask(reg, msk, 0);
        else mask(reg, 0, msk);
        return true;
    }
    case 0x49: { // IDX_ADDR_LATCHED
        const uint32_t creg = r32(1), dreg = r32(5), msk = r32(9), data = r32(13);
        uint8_t count = r8(17);
        off_ += 18;
        while (count--) {
            const uint8_t ia = r8(0), id = r8(1);
            off_ += 2;
            wr32(dreg, id);
            mask(creg, ~msk, data | ia);
        }
        return true;
    }
    case 0x4a: { // IO_RESTRICT_PLL2
        const uint8_t conf = static_cast<uint8_t>((rdvgai(r16(1), r8(3)) & r8(4)) >> r8(5));
        const uint8_t count = r8(6);
        const uint32_t reg = r32(7);
        off_ += 11;
        for (uint8_t i = 0; i < count; ++i, off_ += 4)
            if (i == conf) prog_pll(reg, r32(0));
        return true;
    }
    case 0x4b: { // PLL2
        const uint32_t reg = r32(1), khz = r32(5);
        off_ += 9;
        prog_pll(reg, khz);
        return true;
    }
    case 0x4c:
    case 0x4d: { // I2C_BYTE / ZM_I2C_BYTE
        const uint8_t idx = r8(1), addr = static_cast<uint8_t>(r8(2) >> 1);
        uint8_t count = r8(3);
        off_ += 4;
        while (count--) {
            const uint8_t reg = r8(0);
            if (opcode == 0x4c) {
                const uint8_t msk = r8(1), data = r8(2);
                off_ += 3;
                const int v = rdi2cr(idx, addr, reg);
                if (v >= 0) wri2cr(idx, addr, reg, static_cast<uint8_t>((v & msk) | data));
            } else {
                const uint8_t data = r8(1);
                off_ += 2;
                wri2cr(idx, addr, reg, data);
            }
        }
        return true;
    }
    case 0x4e: { // ZM_I2C
        const uint8_t idx = r8(1), addr = static_cast<uint8_t>(r8(2) >> 1), count = r8(3);
        off_ += 4;
        gpu::Vec<uint8_t> buf;
        if (!buf.resize(count)) return false;
        for (uint8_t i = 0; i < count; ++i) buf[i] = r8(i);
        off_ += count;
        CcbEntry e;
        if (on() && bus(idx, e)) {
            I2cMsg msg{addr, false, buf.data(), count};
            if (!i2c_xfer(m_, e, &msg, 1)) ++warnings_;
        }
        return true;
    }
    case 0x4f: { // TMDS
        const uint8_t tmds = r8(1), addr = r8(2), msk = r8(3), data = r8(4);
        const uint32_t reg = tmds_reg(tmds);
        off_ += 5;
        if (!reg) return true;
        wr32(reg + 0, addr | 0x00010000u);
        wr32(reg + 4, data | (rd32(reg + 4) & msk));
        wr32(reg + 0, addr);
        return true;
    }
    case 0x50: { // ZM_TMDS_GROUP
        const uint32_t reg = tmds_reg(r8(1));
        uint8_t count = r8(2);
        off_ += 3;
        while (count--) {
            const uint8_t addr = r8(0), data = r8(1);
            off_ += 2;
            if (!reg) continue;
            wr32(reg + 4, data);
            wr32(reg + 0, addr);
        }
        return true;
    }
    case 0x51: { // CR_INDEX_ADDRESS_LATCHED
        const uint8_t a0 = r8(1), a1 = r8(2);
        uint8_t base = r8(3), count = r8(4);
        off_ += 5;
        const uint8_t save = rdvgai(0x3d4, a0);
        while (count--) {
            const uint8_t data = r8(0);
            off_ += 1;
            wrvgai(0x3d4, a0, base++);
            wrvgai(0x3d4, a1, data);
        }
        wrvgai(0x3d4, a0, save);
        return true;
    }
    case 0x52: { // CR
        const uint8_t addr = r8(1), msk = r8(2), data = r8(3);
        off_ += 4;
        wrvgai(0x3d4, addr, static_cast<uint8_t>((rdvgai(0x3d4, addr) & msk) | data));
        return true;
    }
    case 0x53: { // ZM_CR
        const uint8_t addr = r8(1), data = r8(2);
        off_ += 3;
        wrvgai(0x3d4, addr, data);
        return true;
    }
    case 0x54: { // ZM_CR_GROUP
        uint8_t count = r8(1);
        off_ += 2;
        while (count--) {
            const uint8_t addr = r8(0), data = r8(1);
            off_ += 2;
            wrvgai(0x3d4, addr, data);
        }
        return true;
    }
    case 0x56: { // CONDITION_TIME
        const uint8_t c = r8(1), retry = r8(2);
        uint32_t wait = retry * 50u < 100u ? retry * 50u : 100u;
        off_ += 3;
        if (!on()) return true;
        while (wait--) {
            if (cond_met(c)) return true;
            delay_ms(20);
        }
        set(false);
        return true;
    }
    case 0x57: { // LTIME
        const uint16_t ms = r16(1);
        off_ += 3;
        if (on()) delay_ms(ms);
        return true;
    }
    case 0x58: { // ZM_REG_SEQUENCE
        uint32_t base = r32(1);
        uint8_t count = r8(5);
        off_ += 6;
        while (count--) {
            wr32(base, r32(0));
            off_ += 4;
            base += 4;
        }
        return true;
    }
    case 0x59: { // PLL_INDIRECT
        const uint32_t reg = r32(1), khz = b_.rd16(r16(5)) * 1000u;
        off_ += 7;
        prog_pll(reg, khz);
        return true;
    }
    case 0x5a: { // ZM_REG_INDIRECT: nouveau writes to the table address; the register operand is used here
        const uint32_t reg = r32(1), data = b_.rd32(r16(5));
        off_ += 7;
        wr32(reg, data);
        return true;
    }
    case 0x5b: { // SUB_DIRECT
        const uint16_t addr = r16(1);
        if (on() && !sub(addr)) return false;
        off_ += 3;
        return true;
    }
    case 0x5c: { // JUMP
        const uint16_t to = r16(1);
        if (on()) off_ = to;
        else off_ += 3;
        return true;
    }
    case 0x5e: { // I2C_IF
        const uint8_t idx = r8(1), addr = r8(2), reg = r8(3), msk = r8(4), data = r8(5);
        off_ += 6;
        force(true);
        const int v = rdi2cr(idx, addr, reg);
        if ((static_cast<uint8_t>(v) & msk) != data) set(false);
        force(false);
        return true;
    }
    case 0x5f: { // COPY_NV_REG
        const uint32_t sreg = r32(1), smask = r32(6), sxor = r32(10), dreg = r32(14), dmask = r32(18);
        const uint8_t sh = r8(5);
        off_ += 22;
        mask(dreg, ~dmask, (shift(rd32(sreg), sh) & smask) ^ sxor);
        return true;
    }
    case 0x62: { // ZM_INDEX_IO
        const uint16_t p = r16(1);
        const uint8_t idx = r8(3), data = r8(4);
        off_ += 5;
        wrvgai(p, idx, data);
        return true;
    }
    case 0x63: off_ += 1; return true; // COMPUTE_MEM: no memory init on GF100
    case 0x65: { // RESET
        const uint32_t reg = r32(1), d1 = r32(5), d2 = r32(9);
        off_ += 13;
        force(true);
        const uint32_t save = mask(0x00184c, 0x00000f00, 0);
        wr32(reg, d1);
        delay_us(m_, 10);
        wr32(reg, d2);
        wr32(0x00184c, save);
        mask(0x001850, 1, 0);
        force(false);
        return true;
    }
    case 0x66:
    case 0x67:
    case 0x68: // CONFIGURE_MEM / CLK / PREINIT end the script on BIT VBIOSes
        off_ += 1;
        if (b_.major > 2) off_ = 0;
        else return false;
        return true;
    case 0x69: { // IO
        const uint16_t p = r16(1);
        const uint8_t msk = r8(3), data = r8(4);
        off_ += 5;
        if (p == 0x3c3 && data == 0x01) {
            mask(0x614100, 0xf0800000, 0x00800000);
            mask(0x00e18c, 0x00020000, 0x00020000);
            mask(0x614900, 0xf0800000, 0x00800000);
            mask(0x000200, 0x40000000, 0x00000000);
            if (on()) delay_ms(10);
            mask(0x00e18c, 0x00020000, 0x00000000);
            mask(0x000200, 0x40000000, 0x40000000);
            wr32(0x614100, 0x00800018);
            wr32(0x614900, 0x00800018);
            if (on()) delay_ms(10);
            wr32(0x614100, 0x10000018);
            wr32(0x614900, 0x10000018);
        }
        wrport(p, static_cast<uint8_t>(data | (rdport(p) & msk)));
        return true;
    }
    case 0x6b: { // SUB
        const uint8_t idx = r8(1);
        const uint16_t t = table(0x00);
        const uint16_t addr = t ? b_.rd16(t + idx * 2u) : 0;
        if (addr && on() && !sub(addr)) return false;
        off_ += 2;
        return true;
    }
    case 0x6d: { // RAM_CONDITION
        const uint8_t msk = r8(1), val = r8(2);
        off_ += 3;
        if ((rd32(0x100000) & msk) != val) set(false);
        return true;
    }
    case 0x6e: { // NV_REG
        const uint32_t reg = r32(1), msk = r32(5), data = r32(9);
        off_ += 13;
        mask(reg, ~msk, data);
        return true;
    }
    case 0x6f: { // MACRO
        const uint8_t mac = r8(1);
        const uint16_t t = table(0x04);
        if (t) wr32(b_.rd32(t + mac * 8u), b_.rd32(t + mac * 8u + 4));
        off_ += 2;
        return true;
    }
    case 0x71: off_ = 0; return true;              // DONE
    case 0x72: off_ += 1, set(true); return true;  // RESUME
    case 0x73: { // STRAP_CONDITION
        const uint32_t msk = r32(1), val = r32(5);
        off_ += 9;
        if ((rd32(0x101000) & msk) != val) set(false);
        return true;
    }
    case 0x74: { // TIME
        const uint16_t us = r16(1);
        off_ += 3;
        if (on()) delay_us(m_, us < 1000 ? us : ((us + 900u) / 1000u) * 1000u);
        return true;
    }
    case 0x75:
    case 0x76: { // CONDITION / IO_CONDITION
        const uint8_t c = r8(1);
        off_ += 2;
        if (!(opcode == 0x75 ? cond_met(c) : io_cond_met(c))) set(false);
        return true;
    }
    case 0x77: { // ZM_REG16
        const uint32_t reg = r32(1);
        const uint16_t data = r16(5);
        off_ += 7;
        wr32(reg, data);
        return true;
    }
    case 0x78: { // INDEX_IO
        const uint16_t p = r16(1);
        const uint8_t idx = r8(3), msk = r8(4), data = r8(5);
        off_ += 6;
        wrvgai(p, idx, static_cast<uint8_t>(data | (rdvgai(p, idx) & msk)));
        return true;
    }
    case 0x79: { // PLL
        const uint32_t reg = r32(1), khz = r16(5) * 10u;
        off_ += 7;
        prog_pll(reg, khz);
        return true;
    }
    case 0x7a: { // ZM_REG
        const uint32_t reg = r32(1);
        uint32_t data = r32(5);
        off_ += 9;
        if (reg == 0x000200) data |= 1;
        wr32(reg, data);
        return true;
    }
    case 0x8c:
    case 0x8d: off_ += 1; return true; // RESET_BEGUN / RESET_END
    case 0x90: { // COPY_ZM_REG
        const uint32_t sreg = r32(1), dreg = r32(5);
        off_ += 9;
        wr32(dreg, rd32(sreg));
        return true;
    }
    case 0x91: { // ZM_REG_GROUP
        const uint32_t reg = r32(1);
        uint8_t count = r8(5);
        off_ += 6;
        while (count--) {
            wr32(reg, r32(0));
            off_ += 4;
        }
        return true;
    }
    case 0x92: off_ += 1; return true; // RESERVED
    case 0xaa: off_ += 4; return true; // RESERVED
    case 0x96: { // XLAT
        const uint32_t saddr = r32(1), daddr = r32(8), dmask = r32(12);
        const uint8_t ssh = r8(5), smask = r8(6), idx = r8(7), sh = r8(16);
        off_ += 17;
        const uint32_t v = shift(rd32(saddr), ssh) & smask;
        const uint16_t t = table(0x10);
        uint32_t x = 0;
        if (t) {
            const uint16_t p = b_.rd16(t + idx * 2u);
            if (p) x = b_.rd8(p + v);
        }
        mask(daddr, ~dmask, x << sh);
        return true;
    }
    case 0x97: { // ZM_MASK_ADD
        const uint32_t reg = r32(1), msk = r32(5), add = r32(9);
        off_ += 13;
        const uint32_t v = rd32(reg);
        wr32(reg, (v & msk) | ((v + add) & ~msk));
        return true;
    }
    case 0x98: off_ += 6 + r8(5) * 2u; return true; // AUXCH: no AUX channel
    case 0x99: off_ += 6 + r8(5); return true;      // ZM_AUXCH: no AUX channel
    case 0x9a: { // I2C_LONG_IF
        const uint8_t idx = r8(1), addr = static_cast<uint8_t>(r8(2) >> 1), lo = r8(3), hi = r8(4), msk = r8(5),
                      data = r8(6);
        off_ += 7;
        CcbEntry e;
        if (bus(idx, e)) {
            uint8_t in[2] = {hi, lo}, out = 0;
            I2cMsg msgs[2] = {{addr, false, in, 2}, {addr, true, &out, 1}};
            if (i2c_xfer(m_, e, msgs, 2) && (out & msk) == data) return true;
        }
        set(false);
        return true;
    }
    default: return false; // unknown or unsupported (RAM restrict 0x87/0x8f, GPIO 0x8e/0xa9)
    }
}

} // namespace

bool bios_init_run(Device& d, const Bios& b, uint32_t crystal, uint16_t offset, const InitArgs& a) {
    if (!offset) return true;
    Init init(d, b, crystal, a);
    return init.run(offset);
}

} // namespace fb::nvf
