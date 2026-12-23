// ISA & ISAPnP 1.0a bus enumeration, resource parser, and legacy ISA probing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/isa.h"
#include "hw/i8042.h"
#include "hw/i8254.h"
#include "hw/mc146818.h"
#include "hw/uart16550.h"

namespace kern::isa {

inline constexpr size_t kMaxIsaDevices = 32;

#if defined(__i386__) || defined(__x86_64__)

inline uint8_t inb(uint16_t port) {
    uint8_t val = 0;
    asm volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

inline void outb(uint16_t port, uint8_t val) {
    asm volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

inline void io_delay() {
    outb(0x80u, 0x00u);
}

inline void pnp_write_reg(uint8_t reg, uint8_t val) {
    outb(abi::kIsaPnpAddrPort, reg);
    outb(abi::kIsaPnpWritePort, val);
}

// Send the ISAPnP 1.0a 32-byte LFSR Initiation Key to move all cards from Wait-For-Key to Sleep.
inline void pnp_send_init_key() {
    outb(abi::kIsaPnpAddrPort, 0x00u);
    outb(abi::kIsaPnpAddrPort, 0x00u);
    uint8_t lfsr = 0x6Au;
    for (int i = 0; i < 32; ++i) {
        outb(abi::kIsaPnpAddrPort, lfsr);
        const uint8_t bit = static_cast<uint8_t>(((lfsr >> 1) ^ lfsr) & 1u);
        lfsr = static_cast<uint8_t>((lfsr >> 1) | (bit << 7));
    }
}

inline void pnp_wait_for_key() {
    pnp_write_reg(abi::kIsaPnpRegCfgCtrl, abi::kIsaPnpCtrlWaitKey);
}

inline uint8_t pnp_read_reg(uint16_t rd_port, uint8_t reg) {
    outb(abi::kIsaPnpAddrPort, reg);
    return inb(rd_port);
}

inline bool pnp_read_res_byte(uint16_t rd_port, uint8_t& out) {
    for (uint32_t tries = 0; tries < 256u; ++tries) {
        if ((pnp_read_reg(rd_port, abi::kIsaPnpRegStatus) & 0x01u) != 0u) {
            out = pnp_read_reg(rd_port, abi::kIsaPnpRegResData);
            return true;
        }
    }
    return false;
}

inline void copy_str(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        while (i + 1 < cap && src[i] != '\0') {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

inline uint8_t first_set_bit16(uint16_t mask) {
    for (uint8_t b = 0; b < 16u; ++b) {
        if ((mask & (1u << b)) != 0u) return b;
    }
    return 0u;
}

inline uint8_t first_set_bit8(uint8_t mask) {
    for (uint8_t b = 0; b < 8u; ++b) {
        if ((mask & (1u << b)) != 0u) return b;
    }
    return abi::kIsaNoDma;
}

// Activate an ISAPnP logical device with its assigned I/O base, IRQ, and DMA channel.
inline void pnp_activate_logical_device(uint8_t csn, uint8_t ldn,
                                        uint16_t io_base, uint8_t irq, uint8_t dma) {
    pnp_write_reg(abi::kIsaPnpRegWake, csn);
    pnp_write_reg(abi::kIsaPnpRegLdn, ldn);
    if (io_base != 0u) {
        pnp_write_reg(abi::kIsaPnpRegIo0Hi, static_cast<uint8_t>(io_base >> 8));
        pnp_write_reg(abi::kIsaPnpRegIo0Lo, static_cast<uint8_t>(io_base & 0xFFu));
    }
    if (irq != 0u) {
        pnp_write_reg(abi::kIsaPnpRegIrq0Level, irq);
        pnp_write_reg(abi::kIsaPnpRegIrq0Type, 0x02u); // High true edge sensitive
    }
    if (dma != abi::kIsaNoDma && dma < 8u) {
        pnp_write_reg(abi::kIsaPnpRegDma0, dma);
    }
    pnp_write_reg(abi::kIsaPnpRegActivate, 0x01u);
}

// Perform ISAPnP 1.0a 72-bit Serial Isolation read and verify LFSR checksum.
inline bool pnp_isolate_one(uint16_t rd_port, uint8_t serial_out[9]) {
    outb(abi::kIsaPnpAddrPort, abi::kIsaPnpRegIsol);
    io_delay();

    uint8_t lfsr = 0x6Au;
    bool seen_55_aa = false;
    for (int i = 0; i < 9; ++i) serial_out[i] = 0u;

    for (int bit_idx = 0; bit_idx < 72; ++bit_idx) {
        const uint8_t b0 = inb(rd_port);
        const uint8_t b1 = inb(rd_port);
        uint8_t bit = 0u;
        if (b0 == 0x55u && b1 == 0xAAu) {
            bit = 1u;
            seen_55_aa = true;
        }
        serial_out[bit_idx / 8] |= static_cast<uint8_t>(bit << (bit_idx % 8));
        if (bit_idx < 64) {
            const uint8_t fb = static_cast<uint8_t>((((lfsr >> 1) ^ lfsr ^ bit) & 1u));
            lfsr = static_cast<uint8_t>((lfsr >> 1) | (fb << 7));
        }
    }

    if (!seen_55_aa) return false;
    if (lfsr != serial_out[8]) return false;
    // Reject all-zero or all-FF vendor IDs.
    if ((serial_out[0] == 0x00u && serial_out[1] == 0x00u) ||
        (serial_out[0] == 0xFFu && serial_out[1] == 0xFFu)) {
        return false;
    }
    return true;
}

// Parse ISAPnP 1.0a Resource Data stream (small and large tags) for an isolated card.
inline void pnp_parse_resources(uint16_t rd_port, uint8_t csn, const uint8_t card_id[4],
                                abi::IsaDevice* out_devs, size_t max_devs, size_t& count) {
    char card_ansi[32]{};
    char card_pnp[8]{};
    abi::isa_decode_pnp_id(card_id, card_pnp);

    abi::IsaDevice cur{};
    bool has_ldn = false;
    uint8_t next_ldn = 0;

    auto flush_device = [&]() {
        if (!has_ldn || count >= max_devs) return;
        if (cur.name[0] == '\0') {
            copy_str(cur.name, sizeof(cur.name),
                     card_ansi[0] != '\0' ? card_ansi : abi::isa_pnp_device_name(cur.pnp_id));
        }
        out_devs[count++] = cur;
        has_ldn = false;
    };

    auto start_ldn = [&](const uint8_t id4[4]) {
        flush_device();
        cur = abi::IsaDevice{};
        cur.csn    = csn;
        cur.ldn    = next_ldn++;
        cur.dma    = abi::kIsaNoDma;
        cur.is_pnp = 1;
        cur.active = 1;
        abi::isa_decode_pnp_id(id4, cur.pnp_id);
        has_ldn = true;
    };

    size_t bytes_read = 0;
    constexpr size_t kMaxResourceBytes = 512;
    while (bytes_read < kMaxResourceBytes) {
        uint8_t hdr = 0;
        if (!pnp_read_res_byte(rd_port, hdr)) break;
        ++bytes_read;

        if ((hdr & 0x80u) == 0u) {
            // Small tag: bits [6:3] = tag ID, bits [2:0] = length.
            const uint8_t tag = static_cast<uint8_t>((hdr >> 3) & 0x0Fu);
            const uint8_t len = static_cast<uint8_t>(hdr & 0x07u);
            uint8_t buf[8]{};
            bool ok = true;
            for (uint8_t i = 0; i < len; ++i) {
                if (bytes_read >= kMaxResourceBytes || !pnp_read_res_byte(rd_port, buf[i])) {
                    ok = false;
                    break;
                }
                ++bytes_read;
            }
            if (!ok) break;

            if (tag == abi::kIsaTagEnd) {
                break;
            } else if (tag == abi::kIsaTagPnpVersion) {
                // buf[0] = PnP version (BCD), buf[1] = vendor version
            } else if (tag == abi::kIsaTagLogDevId && len >= 4u) {
                start_ldn(buf);
            } else if (tag == abi::kIsaTagCompatId && len >= 4u && has_ldn) {
                abi::isa_decode_pnp_id(buf, cur.compat_id);
            } else if (tag == abi::kIsaTagIrq && len >= 2u && has_ldn) {
                const uint16_t mask = static_cast<uint16_t>(buf[0]) |
                                      (static_cast<uint16_t>(buf[1]) << 8);
                if (cur.irq == 0u && mask != 0u) cur.irq = first_set_bit16(mask);
            } else if (tag == abi::kIsaTagDma && len >= 1u && has_ldn) {
                if (cur.dma == abi::kIsaNoDma && buf[0] != 0u) cur.dma = first_set_bit8(buf[0]);
            } else if (tag == abi::kIsaTagIoPort && len >= 7u && has_ldn) {
                const uint16_t min_base = static_cast<uint16_t>(buf[1]) |
                                          (static_cast<uint16_t>(buf[2]) << 8);
                const uint8_t io_len = buf[6];
                if (cur.io_base == 0u && min_base != 0u) {
                    cur.io_base = min_base;
                    cur.io_len  = io_len ? io_len : 1u;
                }
            } else if (tag == abi::kIsaTagFixedIo && len >= 3u && has_ldn) {
                const uint16_t base = static_cast<uint16_t>((buf[0] | (static_cast<uint16_t>(buf[1]) << 8)) & 0x03FFu);
                const uint8_t io_len = buf[2];
                if (cur.io_base == 0u && base != 0u) {
                    cur.io_base = base;
                    cur.io_len  = io_len ? io_len : 1u;
                }
            }
        } else {
            // Large tag: 2-byte little-endian length follows.
            uint8_t lo = 0, hi = 0;
            if (!pnp_read_res_byte(rd_port, lo) || !pnp_read_res_byte(rd_port, hi)) break;
            bytes_read += 2;
            const uint16_t len = static_cast<uint16_t>(lo) | (static_cast<uint16_t>(hi) << 8);
            if (len > kMaxResourceBytes - bytes_read) break;

            uint8_t lbuf[64]{};
            bool ok = true;
            for (uint16_t i = 0; i < len; ++i) {
                uint8_t b = 0;
                if (!pnp_read_res_byte(rd_port, b)) { ok = false; break; }
                ++bytes_read;
                if (i < sizeof(lbuf)) lbuf[i] = b;
            }
            if (!ok) break;

            if (hdr == abi::kIsaTagAnsiStr) {
                char* dst = has_ldn ? cur.name : card_ansi;
                size_t k = 0;
                for (uint16_t i = 0; i < len && i < sizeof(lbuf) && k < 31u; ++i) {
                    const char c = static_cast<char>(lbuf[i]);
                    if (c >= 0x20 && c <= 0x7E) dst[k++] = (c == ' ') ? '_' : c;
                }
                dst[k] = '\0';
            } else if (hdr == abi::kIsaTagMem24 && len >= 9u && has_ldn) {
                const uint32_t min_base = (static_cast<uint32_t>(lbuf[1]) |
                                           (static_cast<uint32_t>(lbuf[2]) << 8)) << 8;
                const uint32_t mlen     = (static_cast<uint32_t>(lbuf[7]) |
                                           (static_cast<uint32_t>(lbuf[8]) << 8)) << 8;
                if (cur.mem_base == 0u && min_base != 0u) {
                    cur.mem_base = min_base;
                    cur.mem_len  = mlen;
                }
            } else if (hdr == abi::kIsaTagMem32 && len >= 17u && has_ldn) {
                const uint32_t min_base = static_cast<uint32_t>(lbuf[1])        |
                                          (static_cast<uint32_t>(lbuf[2]) << 8) |
                                          (static_cast<uint32_t>(lbuf[3]) << 16)|
                                          (static_cast<uint32_t>(lbuf[4]) << 24);
                const uint32_t mlen     = static_cast<uint32_t>(lbuf[13])        |
                                          (static_cast<uint32_t>(lbuf[14]) << 8) |
                                          (static_cast<uint32_t>(lbuf[15]) << 16)|
                                          (static_cast<uint32_t>(lbuf[16]) << 24);
                if (cur.mem_base == 0u && min_base != 0u) {
                    cur.mem_base = min_base;
                    cur.mem_len  = mlen;
                }
            }
        }
    }

    if (!has_ldn && count < max_devs) {
        // Card with no explicit logical device tag: register the card itself.
        abi::IsaDevice dev{};
        dev.csn    = csn;
        dev.ldn    = 0;
        dev.dma    = abi::kIsaNoDma;
        dev.is_pnp = 1;
        dev.active = 1;
        copy_str(dev.pnp_id, sizeof(dev.pnp_id), card_pnp);
        copy_str(dev.name, sizeof(dev.name),
                 card_ansi[0] != '\0' ? card_ansi : abi::isa_pnp_device_name(card_pnp));
        out_devs[count++] = dev;
    } else {
        flush_device();
    }
}

// Run ISAPnP 1.0a enumeration across candidate READ_DATA ports, then exit with Wait For Key.
inline uint16_t enumerate_isapnp(abi::IsaDevice* out_devs, size_t max_devs, size_t& count) {
    static constexpr uint16_t kCandidateRdPorts[] = {
        0x203u, 0x213u, 0x243u, 0x273u, 0x2B3u, 0x313u, 0x353u, 0x3E3u,
    };
    constexpr uint8_t kMaxCsn = 8u;

    uint16_t active_rd_port = 0;
    uint8_t next_csn = 1u;

    for (size_t pi = 0; pi < sizeof(kCandidateRdPorts) / sizeof(kCandidateRdPorts[0]); ++pi) {
        const uint16_t rd_port = kCandidateRdPorts[pi];
        pnp_send_init_key();
        pnp_write_reg(abi::kIsaPnpRegCfgCtrl, abi::kIsaPnpCtrlResetCsn);
        io_delay();
        pnp_send_init_key();
        pnp_write_reg(abi::kIsaPnpRegWake, 0x00u);
        pnp_write_reg(abi::kIsaPnpRegSetRdData, static_cast<uint8_t>(rd_port >> 2));
        io_delay();

        uint8_t serial[9]{};
        if (!pnp_isolate_one(rd_port, serial)) {
            pnp_wait_for_key();
            continue;
        }

        active_rd_port = rd_port;
        while (next_csn <= kMaxCsn && count < max_devs) {
            pnp_write_reg(abi::kIsaPnpRegCsn, next_csn);
            pnp_parse_resources(rd_port, next_csn, serial, out_devs, max_devs, count);
            ++next_csn;

            // Wake remaining un-assigned cards (CSN == 0) to isolate the next card.
            pnp_write_reg(abi::kIsaPnpRegWake, 0x00u);
            if (!pnp_isolate_one(rd_port, serial)) break;
        }
        pnp_wait_for_key();
        break;
    }

    pnp_wait_for_key();
    return active_rd_port;
}

inline bool has_io_base(const abi::IsaDevice* devs, size_t count, uint16_t io_base) {
    for (size_t i = 0; i < count; ++i) {
        if (devs[i].io_base == io_base) return true;
    }
    return false;
}

inline void add_legacy_dev(abi::IsaDevice* devs, size_t max_devs, size_t& count,
                           const char* pnp_id, uint16_t io_base, uint16_t io_len,
                           uint8_t irq, uint8_t dma, const char* name) {
    if (count >= max_devs || has_io_base(devs, count, io_base)) return;
    abi::IsaDevice d{};
    d.csn     = 0;
    d.ldn     = 0;
    d.irq     = irq;
    d.dma     = dma;
    d.io_base = io_base;
    d.io_len  = io_len;
    d.is_pnp  = 0;
    d.active  = 1;
    copy_str(d.pnp_id, sizeof(d.pnp_id), pnp_id);
    copy_str(d.name, sizeof(d.name), name);
    devs[count++] = d;
}

// Safe non-destructive 16550 UART scratchpad probe.
inline bool probe_uart_16550(uint16_t base) {
    const uint8_t lsr = inb(static_cast<uint16_t>(base + 5u));
    if (lsr == 0xFFu) return false;
    const uint8_t orig = inb(static_cast<uint16_t>(base + 7u));
    outb(static_cast<uint16_t>(base + 7u), 0x5Au);
    const uint8_t r1 = inb(static_cast<uint16_t>(base + 7u));
    outb(static_cast<uint16_t>(base + 7u), 0xA5u);
    const uint8_t r2 = inb(static_cast<uint16_t>(base + 7u));
    outb(static_cast<uint16_t>(base + 7u), orig);
    return r1 == 0x5Au && r2 == 0xA5u;
}

// Safe Sound Blaster 16 DSP presence check at 0x220.
inline bool probe_sb16(uint16_t base) {
    if (inb(static_cast<uint16_t>(base + 0x0Cu)) == 0xFFu &&
        inb(static_cast<uint16_t>(base + 0x0Eu)) == 0xFFu) {
        return false;
    }
    outb(static_cast<uint16_t>(base + 0x06u), 0x01u);
    io_delay();
    io_delay();
    outb(static_cast<uint16_t>(base + 0x06u), 0x00u);
    for (int i = 0; i < 64; ++i) {
        if ((inb(static_cast<uint16_t>(base + 0x0Eu)) & 0x80u) != 0u) {
            return inb(static_cast<uint16_t>(base + 0x0Au)) == 0xAAu;
        }
        io_delay();
    }
    return false;
}

// Safe NE2000 (DP8390) presence check at 0x300.
inline bool probe_ne2000(uint16_t base) {
    const uint8_t cr = inb(base);
    if (cr == 0xFFu) return false;
    outb(base, 0x21u); // Page 0, STOP, no DMA
    io_delay();
    const uint8_t cr2 = inb(base);
    outb(base, cr);
    return (cr2 & 0x3Fu) == 0x21u;
}

inline bool probe_parport_spp(uint16_t base) {
    outb(static_cast<uint16_t>(base + 2u), 0x0Cu); // nINIT | SELECT_IN, forward mode
    outb(base, 0xAAu);
    io_delay();
    const uint8_t r1 = inb(base);
    outb(base, 0x55u);
    io_delay();
    const uint8_t r2 = inb(base);
    if (r1 == 0xAAu && r2 == 0x55u) {
        outb(base, 0x00u);
        return true;
    }
    return false;
}

inline size_t enumerate_isa_bus(abi::IsaDevice* out_devs, size_t max_devs, uint16_t* out_rd_port = nullptr) {
    size_t count = 0;
    const uint16_t rd_port = enumerate_isapnp(out_devs, max_devs, count);
    if (out_rd_port) *out_rd_port = rd_port;

    // Legacy non-PnP ISA devices (probed safely).
    if (probe_uart_16550(hw::kCom1)) {
        add_legacy_dev(out_devs, max_devs, count, "PNP0501", hw::kCom1, hw::kUartRegs, 4u, abi::kIsaNoDma, "ns16550a-uart");
    }
    if (probe_uart_16550(hw::kCom2)) {
        add_legacy_dev(out_devs, max_devs, count, "PNP0501", hw::kCom2, hw::kUartRegs, 3u, abi::kIsaNoDma, "ns16550a-uart");
    }
    static constexpr uint16_t kLptPorts[3] = {0x378u, 0x278u, 0x3BCu};
    for (uint16_t lpt : kLptPorts) {
        if (probe_parport_spp(lpt)) {
            add_legacy_dev(out_devs, max_devs, count, "PNP0400", lpt, 3u,
                           lpt == 0x278u ? 5u : 7u, abi::kIsaNoDma, "lpt-parallel");
            break;
        }
    }
    if (inb(hw::kPs2Stat) != 0xFFu) {
        add_legacy_dev(out_devs, max_devs, count, "PNP0303", hw::kPs2Data, 5u, 1u, abi::kIsaNoDma, "i8042-ps2");
    }
    // Standard PC PIT 8254 & MC146818 RTC.
    add_legacy_dev(out_devs, max_devs, count, "PNP0100", hw::kPitCh0, 4u, 0u, abi::kIsaNoDma, "pit-8254");
    add_legacy_dev(out_devs, max_devs, count, "PNP0B00", hw::kCmosIndex, 2u, 8u, abi::kIsaNoDma, "mc146818-rtc");
    outb(hw::kCmosIndex, hw::kCmosFloppy);
    if (inb(hw::kCmosData) != 0 && inb(0x3F4u) != 0xFFu) { // a controller with a drive
        add_legacy_dev(out_devs, max_devs, count, "PNP0700", 0x3F0u, 8u, 6u, 2u, "fdc-82077");
    }
    if (inb(0x3CCu) != 0xFFu || inb(0x3DAu) != 0xFFu) {
        add_legacy_dev(out_devs, max_devs, count, "PNP0900", 0x3C0u, 32u, 0u, abi::kIsaNoDma, "vga-compat");
    }
    if (probe_sb16(0x220u)) {
        add_legacy_dev(out_devs, max_devs, count, "PNPB002", 0x220u, 16u, 5u, 1u, "sb16-audio");
    }
    if (probe_ne2000(0x300u)) {
        add_legacy_dev(out_devs, max_devs, count, "PNP80D6", 0x300u, 32u, 9u, abi::kIsaNoDma, "ne2000-isa");
    }
    return count;
}

#else

inline size_t enumerate_isa_bus(abi::IsaDevice*, size_t, uint16_t* out_rd_port = nullptr) {
    if (out_rd_port) *out_rd_port = 0;
    return 0;
}

#endif // defined(__i386__) || defined(__x86_64__)

} // namespace kern::isa
