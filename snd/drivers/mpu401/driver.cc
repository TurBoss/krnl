// ISA Sound Blaster / Roland MPU-401 UART-mode MIDI driver (0x330 / 0x300)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/snd_drv.h"
#include "common/klog.h"

namespace snd {
namespace {

#if defined(__i386__) || defined(__x86_64__)

inline uint8_t inb(uint16_t port) {
    uint8_t v = 0;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

inline void outb(uint16_t port, uint8_t val) {
    asm volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

inline void io_delay() {
    (void)inb(0x80u);
}

constexpr uint8_t kMpuStatusDsr = 0x80u; // 0 = RX data available
constexpr uint8_t kMpuStatusDrr = 0x40u; // 0 = TX ready for command/data
constexpr uint8_t kMpuCmdUart   = 0x3Fu; // Enter dumb UART mode
constexpr uint8_t kMpuCmdReset  = 0xFFu; // Reset MPU-401
constexpr uint8_t kMpuAck       = 0xFEu;

struct Mpu401State {
    MidiDev  base{};
    uint16_t io_base = 0;

    bool wait_tx_ready() const {
        for (int i = 0; i < 4096; ++i) {
            if ((inb(static_cast<uint16_t>(io_base + 1u)) & kMpuStatusDrr) == 0u) return true;
            io_delay();
        }
        return false;
    }

    bool wait_rx_ready() const {
        for (int i = 0; i < 4096; ++i) {
            if ((inb(static_cast<uint16_t>(io_base + 1u)) & kMpuStatusDsr) == 0u) return true;
            io_delay();
        }
        return false;
    }

    bool send_cmd_ack(uint8_t cmd) const {
        if (!wait_tx_ready()) return false;
        outb(static_cast<uint16_t>(io_base + 1u), cmd);
        for (int tries = 0; tries < 32; ++tries) {
            if (!wait_rx_ready()) return false;
            if (inb(io_base) == kMpuAck) return true;
        }
        return false;
    }
};

Mpu401State g_mpu{};

int32_t mpu_write(MidiDev*, const uint8_t* data, size_t len) {
    if (!g_mpu.io_base || !data) return abi::kErrInval;
    size_t sent = 0;
    for (; sent < len; ++sent) {
        if (!g_mpu.wait_tx_ready()) break;
        outb(g_mpu.io_base, data[sent]);
    }
    g_mpu.base.tx_bytes += sent;
    return static_cast<int32_t>(sent);
}

int32_t mpu_read(MidiDev*, uint8_t* out, size_t max_len) {
    if (!g_mpu.io_base || !out) return abi::kErrInval;
    size_t got = 0;
    while (got < max_len) {
        const uint8_t st = inb(static_cast<uint16_t>(g_mpu.io_base + 1u));
        if ((st & kMpuStatusDsr) != 0u) break;
        out[got++] = inb(g_mpu.io_base);
    }
    g_mpu.base.rx_bytes += got;
    return static_cast<int32_t>(got);
}

#endif

} // namespace

MidiDev* probe_mpu401_isa(abi::IoRing& ring) {
#if defined(__i386__) || defined(__x86_64__)
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, 5, 236)) != 0) {
        return nullptr;
    }

    constexpr uint16_t kPorts[] = {0x330u, 0x300u};
    for (uint16_t port : kPorts) {
        // Floating ISA bus reads 0xFF on status port.
        if (inb(static_cast<uint16_t>(port + 1u)) == 0xFFu) continue;
        g_mpu = Mpu401State{};
        g_mpu.io_base = port;
        if (!g_mpu.send_cmd_ack(kMpuCmdReset)) continue;
        if (!g_mpu.send_cmd_ack(kMpuCmdUart)) continue;

        g_mpu.base.name = "mpu401-uart";
        g_mpu.base.hw_present = true;
        g_mpu.base.io_base = port;
        g_mpu.base.write = mpu_write;
        g_mpu.base.read = mpu_read;
        usr::KlogLine(ring).s("[mpu401] UART mode MIDI ready io=0x").x(port);
        return &g_mpu.base;
    }
    return nullptr;
#else
    (void)ring;
    return nullptr;
#endif
}

} // namespace snd
