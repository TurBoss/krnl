// Rockchip RK3326 I2S1 + RK817 PMIC Audio Codec driver (R36S speaker & 3.5mm jack)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "drivers/snd_drv.h"

namespace snd {
namespace {

// Rockchip I2S1 registers (0xFF070000)
constexpr uint32_t kI2sTxcr    = 0x00u;
constexpr uint32_t kI2sRxcr    = 0x04u;
constexpr uint32_t kI2sCkr     = 0x08u;
constexpr uint32_t kI2sTxfifolr = 0x0Cu;
constexpr uint32_t kI2sXfer    = 0x18u;
constexpr uint32_t kI2sClr     = 0x1Cu;
constexpr uint32_t kI2sTxdr    = 0x24u;
constexpr uint32_t kI2sRxfifolr = 0x28u;
constexpr uint32_t kI2sRxdr    = 0x2Cu;

// Rockchip rk3x-i2c registers (0xFF180000, I2C0 -> RK817 at 7-bit addr 0x20)
constexpr uint32_t kI2cCon     = 0x00u;
constexpr uint32_t kI2cMtxcnt  = 0x10u;
constexpr uint32_t kI2cIpd     = 0x1Cu;
constexpr uint32_t kI2cTxdata0 = 0x100u;
constexpr uint8_t  kRk817Addr  = 0x20u;

// RK817 Codec register map
constexpr uint8_t kRk817CodecArefRtc = 0x12u;
constexpr uint8_t kRk817CodecAdacCfg = 0x18u;
constexpr uint8_t kRk817CodecDacLVol = 0x1Eu;
constexpr uint8_t kRk817CodecDacRVol = 0x1Fu;
constexpr uint8_t kRk817CodecSdt     = 0x24u;
constexpr uint8_t kRk817CodecClassD  = 0x2Fu;
constexpr uint8_t kRk817CodecHpGain  = 0x30u;
constexpr uint8_t kRk817CodecI2sFmt  = 0x3Eu;
constexpr uint8_t kRk817CodecClkEn   = 0x42u;

struct Rk817Dev : SndDev {
    volatile uint32_t* i2s = nullptr;
    volatile uint32_t* i2c = nullptr;

    static uint32_t r32(volatile uint32_t* base, uint32_t off) { return abi::le32_to_cpu(base[off / 4u]); }
    static void w32(volatile uint32_t* base, uint32_t off, uint32_t v) { base[off / 4u] = abi::cpu_to_le32(v); }

    bool i2c_write_reg(uint8_t reg, uint8_t val) {
        if (!i2c) return false;
        w32(i2c, kI2cIpd, 0x7Fu);
        // Start + TX mode + I2C enable
        w32(i2c, kI2cCon, (1u << 0) | (1u << 3)); // EN | START
        for (uint32_t i = 0; i < 20000u && !(r32(i2c, kI2cIpd) & (1u << 4)); ++i) {}
        w32(i2c, kI2cIpd, 1u << 4);
        w32(i2c, kI2cCon, 1u << 0); // clear START

        // Pack [slave_addr<<1 | 0, reg, val] into TXDATA0 (3 bytes)
        const uint32_t word = (static_cast<uint32_t>(kRk817Addr) << 1) |
                              (static_cast<uint32_t>(reg) << 8) |
                              (static_cast<uint32_t>(val) << 16);
        w32(i2c, kI2cTxdata0, word);
        w32(i2c, kI2cMtxcnt, 3u);
        for (uint32_t i = 0; i < 40000u && !(r32(i2c, kI2cIpd) & (1u << 2)); ++i) {}
        w32(i2c, kI2cIpd, 1u << 2);

        w32(i2c, kI2cCon, (1u << 0) | (1u << 4)); // EN | STOP
        for (uint32_t i = 0; i < 20000u && !(r32(i2c, kI2cIpd) & (1u << 5)); ++i) {}
        w32(i2c, kI2cIpd, 0x7Fu);
        w32(i2c, kI2cCon, 0u);
        return true;
    }

    void init_codec() {
        (void)i2c_write_reg(kRk817CodecClkEn,   0x3Fu); // Enable DAC/I2S clocks
        (void)i2c_write_reg(kRk817CodecArefRtc, 0x00u); // Power up reference
        (void)i2c_write_reg(kRk817CodecI2sFmt,  0x00u); // I2S 16-bit standard, slave
        (void)i2c_write_reg(kRk817CodecAdacCfg, 0x00u); // Power up L/R DAC
        (void)i2c_write_reg(kRk817CodecSdt,     0x00u); // Unmute DAC
        (void)i2c_write_reg(kRk817CodecClassD,  0x05u); // Enable Class-D speaker amp
        (void)i2c_write_reg(kRk817CodecHpGain,  0x77u); // Enable headphone driver
        apply_volume(volume);
    }

    void apply_volume(uint8_t vol) {
        // RK817 DAC volume: 0x00 = 0 dB (max), 0xFF = mute (-95 dB).
        const uint8_t atten = vol >= 100u ? 0u : static_cast<uint8_t>((100u - vol) * 2u);
        (void)i2c_write_reg(kRk817CodecDacLVol, atten);
        (void)i2c_write_reg(kRk817CodecDacRVol, atten);
    }
};

int32_t rk817_write_pcm(SndDev* self, abi::IoRing&, const void* pcm, size_t bytes) {
    auto* d = static_cast<Rk817Dev*>(self);
    if (!pcm || bytes < 4u) return 0;
    const auto* src = static_cast<const uint8_t*>(pcm);
    const size_t frames = bytes / 4u;
    size_t written = 0;
    for (size_t i = 0; i < frames; ++i) {
        // TXFIFOLR[5:0] = current FIFO entries (depth 32 words).
        bool room = false;
        for (uint32_t spin = 0; spin < 4000u; ++spin) {
            if ((Rk817Dev::r32(d->i2s, kI2sTxfifolr) & 0x3Fu) < 30u) {
                room = true;
                break;
            }
        }
        if (!room) break;
        const int16_t l = static_cast<int16_t>(abi::rd_le16(src + i * 4u));
        const int16_t r = static_cast<int16_t>(abi::rd_le16(src + i * 4u + 2u));
        // Push stereo 16-bit samples (L then R, 32-bit sign-extended into I2S TXDR).
        Rk817Dev::w32(d->i2s, kI2sTxdr, static_cast<uint32_t>(static_cast<uint16_t>(l)) << 16);
        Rk817Dev::w32(d->i2s, kI2sTxdr, static_cast<uint32_t>(static_cast<uint16_t>(r)) << 16);
        ++written;
    }
    d->frames_played += written;
    return static_cast<int32_t>(written * 4u);
}

int32_t rk817_read_pcm(SndDev* self, abi::IoRing&, void* pcm, size_t bytes) {
    auto* d = static_cast<Rk817Dev*>(self);
    if (!pcm || bytes < 4u) return 0;
    auto* dst = static_cast<uint8_t*>(pcm);
    const size_t frames = bytes / 4u;
    size_t got = 0;
    for (size_t i = 0; i < frames; ++i) {
        if ((Rk817Dev::r32(d->i2s, kI2sRxfifolr) & 0x3Fu) < 2u) break;
        const uint16_t l = static_cast<uint16_t>(Rk817Dev::r32(d->i2s, kI2sRxdr) >> 16);
        const uint16_t r = static_cast<uint16_t>(Rk817Dev::r32(d->i2s, kI2sRxdr) >> 16);
        abi::wr_le16(dst + i * 4u, l);
        abi::wr_le16(dst + i * 4u + 2u, r);
        ++got;
    }
    d->frames_recorded += got;
    return static_cast<int32_t>(got * 4u);
}

bool rk817_set_volume(SndDev* self, uint8_t vol) {
    auto* d = static_cast<Rk817Dev*>(self);
    d->volume = vol > 100u ? 100u : vol;
    d->apply_volume(d->volume);
    return true;
}

} // namespace

SndDev* probe_rk817_audio(abi::IoRing& ring) {
    static Rk817Dev dev{};
    uintptr_t i2s_va = 0, i2c_va = 0;
    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& info) {
        if (!i2s_va) i2s_va = static_cast<uintptr_t>(info.mmio_va);
        else if (!i2c_va) i2c_va = static_cast<uintptr_t>(info.mmio_va);
        return !i2c_va;
    }, abi::kPlatformRk817Audio);
    if (!i2s_va || !i2c_va) return nullptr;

    dev.i2s = reinterpret_cast<volatile uint32_t*>(i2s_va);
    dev.i2c = reinterpret_cast<volatile uint32_t*>(i2c_va);

    // Configure Rockchip I2S1: reset TX/RX FIFOs, 16-bit stereo I2S master, enable TX+RX.
    Rk817Dev::w32(dev.i2s, kI2sXfer, 0u);
    Rk817Dev::w32(dev.i2s, kI2sClr, 3u); // TXC | RXC
    Rk817Dev::w32(dev.i2s, kI2sTxcr, 15u); // VDW = 16-bit (15), I2S normal stereo
    Rk817Dev::w32(dev.i2s, kI2sRxcr, 15u); // VDW = 16-bit (15), I2S normal stereo
    Rk817Dev::w32(dev.i2s, kI2sCkr, (3u << 16) | (63u << 0)); // MDIV=4, TSD=64 -> 48 kHz from 12.288 MHz
    Rk817Dev::w32(dev.i2s, kI2sXfer, 3u); // TXS | RXS enable

    dev.name = "rk817-i2s1";
    dev.hw_present = true;
    dev.sample_rate = 48000u;
    dev.channels = 2u;
    dev.bits = 16u;
    dev.volume = 80u;
    dev.write_pcm = rk817_write_pcm;
    dev.read_pcm = rk817_read_pcm;
    dev.set_volume = rk817_set_volume;
    dev.init_codec();

    usr::KlogLine(ring).s("rk817: RK3326 I2S1 + RK817 codec ready (48000 Hz stereo)");
    return &dev;
}

} // namespace snd
