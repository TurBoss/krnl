// Broadcom BCM43455 SDIO FullMAC Wi-Fi driver (Raspberry Pi 4B Arasan SDHCI)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "common/read_all.h"
#include "drivers/nic.h"

namespace net {
namespace {

// SDHCI register offsets (32-bit aligned for BCM2835/2711 Arasan SDHCI)
constexpr uint32_t kRegBlkSizeCnt  = 0x04u;
constexpr uint32_t kRegArg1        = 0x08u;
constexpr uint32_t kRegXferCmd     = 0x0Cu;
constexpr uint32_t kRegResp0       = 0x10u;
constexpr uint32_t kRegDataPort    = 0x20u;
constexpr uint32_t kRegPresent     = 0x24u;
constexpr uint32_t kRegIntStatus   = 0x30u;

constexpr uint32_t kIntCmdDone     = 1u << 0;
constexpr uint32_t kIntXferDone    = 1u << 1;
constexpr uint32_t kIntBufWrReady  = 1u << 4;
constexpr uint32_t kIntBufRdReady  = 1u << 5;
constexpr uint32_t kIntErrMask     = 0xFFFF8000u;

constexpr uint32_t kCmdResp48      = 2u << 16;
constexpr uint32_t kCmdCrcCheck    = 1u << 19;
constexpr uint32_t kCmdIdxCheck    = 1u << 20;
constexpr uint32_t kCmdDataPresent = 1u << 21;
constexpr uint32_t kXferRead       = 1u << 4;

// Broadcom SDIO Backplane (Function 1) & SDPCM constants
constexpr uint32_t kSbsdioFunc1WinLow  = 0x1000Au;
constexpr uint32_t kSbsdioFunc1WinMid  = 0x1000Bu;
constexpr uint32_t kSbsdioFunc1WinHigh = 0x1000Cu;
constexpr uint32_t kSbsdioFunc1ChipClk = 0x1000Eu;
constexpr uint32_t kSbsdioWindowMask   = 0x00007FFFu;
constexpr uint32_t kSbsdioDataAddr     = 0x00008000u; // Function 2 SDPCM frame FIFO
constexpr uint32_t kCr4RamBase         = 0x00198000u; // BCM43455 ARM CR4 RAM base
constexpr uint32_t kCr4RamSize         = 0x000C8000u; // 800 KiB on-chip SRAM
constexpr uint32_t kCr4WrapBase        = 0x18102000u; // BCM43455 ARM CR4 AXI wrapper
constexpr uint32_t kAiIoCtrl           = 0x0408u;
constexpr uint32_t kAiResetCtrl        = 0x0800u;
constexpr uint32_t kSicfClockEn        = 0x0001u;
constexpr uint32_t kSicfFgc            = 0x0002u;
constexpr uint32_t kSicfCpuHalt        = 0x0020u;
constexpr uint32_t kAircReset          = 0x0001u;
constexpr uint32_t kBrcmSdioVid        = 0x02D0u;

struct BrcmWifi {
    NicDev base;
    volatile uint32_t* regs;
    uint32_t rca;
    uint32_t cur_win;
    uint16_t chip_id;
    uint8_t  tx_seq;
    bool     fw_loaded;
    uint8_t  rx_buf[2048];
    uint32_t rx_len;
    bool     rx_ready;

    uint32_t r32(uint32_t off) const { return abi::le32_to_cpu(regs[off / 4u]); }
    void w32(uint32_t off, uint32_t v) { regs[off / 4u] = abi::cpu_to_le32(v); }

    bool wait_clear(uint32_t off, uint32_t mask, uint32_t loops = 100000u) const {
        for (uint32_t i = 0; i < loops; ++i) if ((r32(off) & mask) == 0u) return true;
        return false;
    }

    bool wait_set(uint32_t off, uint32_t mask, uint32_t loops = 100000u) const {
        for (uint32_t i = 0; i < loops; ++i) {
            const uint32_t v = r32(off);
            if (v & kIntErrMask) return false;
            if ((v & mask) == mask) return true;
        }
        return false;
    }

    bool cmd(uint32_t idx, uint32_t arg, uint32_t flags, uint32_t* r0 = nullptr) {
        const uint32_t inhibit = 1u | ((flags & kCmdDataPresent) ? 2u : 0u);
        if (!wait_clear(kRegPresent, inhibit)) return false;
        w32(kRegIntStatus, 0xFFFFFFFFu);
        w32(kRegArg1, arg);
        w32(kRegXferCmd, ((idx & 0x3Fu) << 24) | flags);
        if (!wait_set(kRegIntStatus, kIntCmdDone)) {
            w32(kRegIntStatus, 0xFFFFFFFFu);
            return false;
        }
        w32(kRegIntStatus, kIntCmdDone);
        if (r0) *r0 = r32(kRegResp0);
        return true;
    }

    // SDIO CMD52 (IO_RW_DIRECT): read/write 1 byte in function 0/1/2.
    bool cmd52(bool write, uint8_t fn, uint32_t addr, uint8_t val_in, uint8_t* val_out = nullptr) {
        const uint32_t arg = (write ? (1u << 31) : 0u) |
                             (static_cast<uint32_t>(fn & 7u) << 28) |
                             ((addr & 0x1FFFFu) << 9) |
                             (write ? val_in : 0u);
        uint32_t r0 = 0;
        if (!cmd(52u, arg, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck, &r0)) return false;
        if (val_out) *val_out = static_cast<uint8_t>(r0 & 0xFFu);
        return true;
    }

    // SDIO CMD53 (IO_RW_EXTENDED) byte-mode PIO transfer (up to 512 bytes).
    bool cmd53_bytes(bool write, uint8_t fn, uint32_t addr, bool incr, uint8_t* buf, uint32_t len) {
        if (!len || len > 512u) return false;
        const uint32_t count = (len == 512u) ? 0u : len;
        const uint32_t arg = (write ? (1u << 31) : 0u) |
                             (static_cast<uint32_t>(fn & 7u) << 28) |
                             (incr ? (1u << 26) : 0u) |
                             ((addr & 0x1FFFFu) << 9) |
                             (count & 0x1FFu);
        w32(kRegBlkSizeCnt, (1u << 16) | len);
        const uint32_t flags = kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck | kCmdDataPresent | (write ? 0u : kXferRead);
        if (!cmd(53u, arg, flags)) return false;
        if (!wait_set(kRegIntStatus, write ? kIntBufWrReady : kIntBufRdReady)) {
            w32(kRegIntStatus, 0xFFFFFFFFu);
            return false;
        }
        w32(kRegIntStatus, write ? kIntBufWrReady : kIntBufRdReady);
        const uint32_t words = (len + 3u) / 4u;
        for (uint32_t i = 0; i < words; ++i) {
            if (write) {
                uint32_t w = 0;
                for (uint32_t b = 0; b < 4u && i * 4u + b < len; ++b)
                    w |= static_cast<uint32_t>(buf[i * 4u + b]) << (b * 8u);
                w32(kRegDataPort, w);
            } else {
                const uint32_t w = r32(kRegDataPort);
                for (uint32_t b = 0; b < 4u && i * 4u + b < len; ++b)
                    buf[i * 4u + b] = static_cast<uint8_t>(w >> (b * 8u));
            }
        }
        const bool ok = wait_set(kRegIntStatus, kIntXferDone);
        w32(kRegIntStatus, 0xFFFFFFFFu);
        return ok;
    }

    bool set_backplane_win(uint32_t addr) {
        const uint32_t win = addr & ~kSbsdioWindowMask;
        if (win == cur_win) return true;
        if (!cmd52(true, 1u, kSbsdioFunc1WinLow,  static_cast<uint8_t>((win >> 8) & 0x80u))) return false;
        if (!cmd52(true, 1u, kSbsdioFunc1WinMid,  static_cast<uint8_t>(win >> 16))) return false;
        if (!cmd52(true, 1u, kSbsdioFunc1WinHigh, static_cast<uint8_t>(win >> 24))) return false;
        cur_win = win;
        return true;
    }

    bool bp_write(uint32_t addr, const uint8_t* data, size_t len) {
        size_t done = 0;
        while (done < len) {
            const uint32_t cur = addr + static_cast<uint32_t>(done);
            if (!set_backplane_win(cur)) return false;
            const uint32_t off = cur & kSbsdioWindowMask;
            const uint32_t win_rem = 0x8000u - off;
            uint32_t chunk = static_cast<uint32_t>(len - done);
            if (chunk > 512u) chunk = 512u;
            if (chunk > win_rem) chunk = win_rem;
            if (!cmd53_bytes(true, 1u, off, true, const_cast<uint8_t*>(data + done), chunk)) return false;
            done += chunk;
        }
        return true;
    }

    bool bp_read32(uint32_t addr, uint32_t* out) {
        if (!set_backplane_win(addr)) return false;
        uint8_t buf[4]{};
        if (!cmd53_bytes(false, 1u, (addr & kSbsdioWindowMask) | 0x8000u, true, buf, 4u)) return false;
        *out = abi::rd_le32(buf);
        return true;
    }

    bool bp_write32(uint32_t addr, uint32_t val) {
        if (!set_backplane_win(addr)) return false;
        uint8_t buf[4]{};
        abi::wr_le32(buf, val);
        return cmd53_bytes(true, 1u, (addr & kSbsdioWindowMask) | 0x8000u, true, buf, 4u);
    }

    void cr4_set_passive() {
        (void)bp_write32(kCr4WrapBase + kAiIoCtrl, kSicfCpuHalt | kSicfFgc | kSicfClockEn);
        (void)bp_write32(kCr4WrapBase + kAiResetCtrl, kAircReset);
        (void)bp_write32(kCr4WrapBase + kAiResetCtrl, 0u);
        (void)bp_write32(kCr4WrapBase + kAiIoCtrl, kSicfCpuHalt | kSicfClockEn);
    }

    void cr4_set_active(uint32_t rstvec) {
        (void)bp_write32(0x00000000u, rstvec);
        (void)bp_write32(kCr4WrapBase + kAiIoCtrl, kSicfClockEn);
        (void)bp_write32(kCr4WrapBase + kAiResetCtrl, 0u);
    }

    static bool read_fw_file(abi::IoRing& ring, const char* name, usr::Vec<char>& out) {
        char path[96]{};
        auto try_prefix = [&](const char* prefix) {
            size_t n = 0;
            while (*prefix && n + 1 < sizeof(path)) path[n++] = *prefix++;
            const char* s = name;
            while (*s && n + 1 < sizeof(path)) path[n++] = *s++;
            path[n] = '\0';
            out.clear();
            return usr::read_all(ring, path, out) && !out.empty();
        };
        return try_prefix("/lib/firmware/brcm/") || try_prefix("/ext2/lib/firmware/brcm/");
    }

    // Sanitize Broadcom NVRAM text: strip comments/blank lines, NUL-separate key=val,
    // 4-byte NUL pad, and append 4-byte LE inverted-length token.
    static bool sanitize_nvram(const usr::Vec<char>& raw, usr::Vec<uint8_t>& out) {
        out.clear();
        const size_t n = raw.size();
        size_t i = 0;
        while (i < n) {
            size_t line_start = i;
            while (i < n && raw[i] != '\n' && raw[i] != '\r') ++i;
            size_t line_end = i;
            while (i < n && (raw[i] == '\n' || raw[i] == '\r')) ++i;

            while (line_start < line_end && (raw[line_start] == ' ' || raw[line_start] == '\t')) ++line_start;
            if (line_start >= line_end || raw[line_start] == '#') continue;

            for (size_t j = line_start; j < line_end; ++j) {
                if (raw[j] == '#') {
                    line_end = j;
                    break;
                }
            }
            while (line_end > line_start && (raw[line_end - 1] == ' ' || raw[line_end - 1] == '\t')) --line_end;
            if (line_end <= line_start) continue;

            bool has_eq = false;
            for (size_t j = line_start; j < line_end; ++j) {
                if (raw[j] == '=') { has_eq = true; break; }
            }
            if (!has_eq) continue;

            for (size_t j = line_start; j < line_end; ++j) {
                if (!out.push(static_cast<uint8_t>(raw[j]))) return false;
            }
            if (!out.push(0u)) return false;
        }
        if (out.empty()) return false;
        if (!out.push(0u)) return false;
        while ((out.size() & 3u) != 0u) {
            if (!out.push(0u)) return false;
        }
        const uint32_t nv_words = static_cast<uint32_t>(out.size() / 4u);
        const uint32_t token = ((~nv_words & 0xFFFFu) << 16) | (nv_words & 0xFFFFu);
        uint8_t tok[4]{};
        abi::wr_le32(tok, token);
        for (uint32_t b = 0; b < 4u; ++b) {
            if (!out.push(tok[b])) return false;
        }
        return true;
    }

    bool read_cis_ids(uint16_t* vid, uint16_t* pid) {
        // CCCR 0x09..0x0B = Common CIS Pointer (24-bit LE)
        uint8_t c0 = 0, c1 = 0, c2 = 0;
        if (!cmd52(false, 0u, 0x09u, 0u, &c0) || !cmd52(false, 0u, 0x0Au, 0u, &c1) ||
            !cmd52(false, 0u, 0x0Bu, 0u, &c2)) return false;
        uint32_t ptr = c0 | (static_cast<uint32_t>(c1) << 8) | (static_cast<uint32_t>(c2) << 16);
        if (!ptr || ptr >= 0x17000u) return false;
        for (uint32_t step = 0; step < 32u; ++step) {
            uint8_t code = 0, tlen = 0;
            if (!cmd52(false, 0u, ptr++, 0u, &code) || code == 0xFFu) break;
            if (code == 0x00u) continue;
            if (!cmd52(false, 0u, ptr++, 0u, &tlen)) break;
            if (code == 0x20u && tlen >= 4u) { // CISTPL_MANFID
                uint8_t id[4]{};
                for (uint32_t i = 0; i < 4u; ++i) (void)cmd52(false, 0u, ptr + i, 0u, &id[i]);
                *vid = abi::rd_le16(id);
                *pid = abi::rd_le16(id + 2u);
                return true;
            }
            ptr += tlen;
        }
        return false;
    }

    void load_firmware(abi::IoRing& ring) {
        usr::Vec<char> fw, nvram_raw;
        if (!read_fw_file(ring, "brcmfmac43455-sdio.bin", fw) || fw.size() < 1024u || fw.size() > kCr4RamSize - 4096u) {
            usr::KlogLine(ring).s("brcmfmac: BCM43455 detected (add /lib/firmware/brcm/brcmfmac43455-sdio.bin)");
            return;
        }
        // Request HT clock on backplane and wait briefly for HT clock availability.
        (void)cmd52(true, 1u, kSbsdioFunc1ChipClk, 0x10u);
        for (uint32_t t = 0; t < 50u; ++t) {
            uint8_t clk = 0;
            if (cmd52(false, 1u, kSbsdioFunc1ChipClk, 0u, &clk) && (clk & 0x80u)) break;
            usr::sleep_ms(ring, 1u);
        }

        // Hold ARMCR4 core in reset while uploading firmware and sanitized NVRAM.
        cr4_set_passive();
        if (!bp_write(kCr4RamBase, reinterpret_cast<const uint8_t*>(fw.data()), fw.size())) return;

        bool nvram_ok = false;
        if (read_fw_file(ring, "brcmfmac43455-sdio.txt", nvram_raw) && nvram_raw.size() < 32768u) {
            usr::Vec<uint8_t> nv_blob;
            if (sanitize_nvram(nvram_raw, nv_blob) && nv_blob.size() < 32768u) {
                const uint32_t nv_addr = kCr4RamBase + kCr4RamSize - static_cast<uint32_t>(nv_blob.size());
                nvram_ok = bp_write(nv_addr, nv_blob.data(), nv_blob.size());
            }
        }

        // Release ARMCR4 reset with firmware reset vector.
        const uint32_t rstvec = abi::rd_le32(reinterpret_cast<const uint8_t*>(fw.data()));
        cr4_set_active(rstvec);

        // Enable Function 2 (WLAN) and wait for IOR2 ready.
        (void)cmd52(true, 0u, 0x02u, 0x06u); // IOEx = F1 | F2
        for (uint32_t t = 0; t < 200u; ++t) {
            uint8_t ior = 0;
            if (cmd52(false, 0u, 0x03u, 0u, &ior) && (ior & 0x04u)) {
                fw_loaded = true;
                break;
            }
            usr::sleep_ms(ring, 5u);
        }
        if (fw_loaded) {
            usr::KlogLine(ring).s("brcmfmac: BCM43455 firmware loaded (")
                .u(static_cast<uint32_t>(fw.size())).s(" bytes")
                .s(nvram_ok ? ", nvram ok)" : ", no nvram)");
        }
    }
};

BrcmWifi& self(NicDev* n) { return *reinterpret_cast<BrcmWifi*>(n); }

void brcm_tx_frame(NicDev* nic, abi::IoRing&, const uint8_t* frame, size_t len) {
    auto& d = self(nic);
    if (!d.fw_loaded || !len || len > 1518u) return;
    // Encapsulate Ethernet frame in SDPCM (12B) + BDC (4B) header for Function 2.
    uint8_t pkt[1600]{};
    const uint16_t total = static_cast<uint16_t>(16u + len);
    abi::wr_le16(pkt + 0u, total);
    abi::wr_le16(pkt + 2u, static_cast<uint16_t>(~total));
    pkt[4] = d.tx_seq++;
    pkt[5] = 2u;   // SDPCM data channel
    pkt[7] = 12u;  // data offset
    pkt[12] = 0x20u; // BDC v2 header
    nic_fast_copy(pkt + 16u, frame, len);
    const uint32_t aligned = (total + 3u) & ~3u;
    size_t done = 0;
    while (done < aligned) {
        const uint32_t chunk = (aligned - done > 512u) ? 512u : static_cast<uint32_t>(aligned - done);
        if (!d.cmd53_bytes(true, 2u, kSbsdioDataAddr, false, pkt + done, chunk)) break;
        done += chunk;
    }
}

bool brcm_rx_pending(const NicDev* nic) {
    auto* d = const_cast<BrcmWifi*>(reinterpret_cast<const BrcmWifi*>(nic));
    if (!d->fw_loaded) return false;
    if (d->rx_ready) return true;
    uint8_t hdr[12]{};
    if (!d->cmd53_bytes(false, 2u, kSbsdioDataAddr, false, hdr, 12u)) return false;
    const uint16_t len = abi::rd_le16(hdr);
    const uint16_t inv = abi::rd_le16(hdr + 2u);
    if (len < 16u || len > sizeof(d->rx_buf) || static_cast<uint16_t>(len ^ inv) != 0xFFFFu) return false;
    const uint32_t rem = len - 12u;
    size_t done = 0;
    while (done < rem) {
        const uint32_t chunk = (rem - done > 512u) ? 512u : static_cast<uint32_t>(rem - done);
        if (!d->cmd53_bytes(false, 2u, kSbsdioDataAddr, false, d->rx_buf + done, chunk)) return false;
        done += chunk;
    }
    const uint8_t chan = hdr[5] & 0x0Fu;
    if (chan == 2u && rem > 4u) {
        const uint32_t bdc_off = 4u + (d->rx_buf[3] * 4u);
        if (bdc_off < rem) {
            d->rx_len = rem - bdc_off;
            for (uint32_t i = 0; i < d->rx_len; ++i) d->rx_buf[i] = d->rx_buf[bdc_off + i];
            d->rx_ready = true;
            return true;
        }
    }
    return false;
}

bool brcm_rx_pop(NicDev* nic, const volatile uint8_t** frame, uint32_t* len, uint32_t* token) {
    auto& d = self(nic);
    if (!d.rx_ready) return false;
    *frame = d.rx_buf;
    *len = d.rx_len;
    *token = 0u;
    d.rx_ready = false;
    return true;
}

} // namespace

NicDev* probe_brcmfmac_sdio(abi::IoRing& ring, const abi::PlatformDevInfo& info) {
    if (!info.mmio_va || info.mmio_size < 0x100u) return nullptr;
    NicProbe<BrcmWifi> probe(ring);
    if (!probe.dev) return nullptr;
    BrcmWifi& d = *probe.dev;
    d.regs = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(info.mmio_va));
    d.cur_win = 0xFFFFFFFFu;

    // Probe SDIO device with CMD5 (IO_SEND_OP_COND) — fails cleanly on SD memory cards or empty slots.
    uint32_t ocr = 0;
    if (!d.cmd(5u, 0u, kCmdResp48, &ocr) || ((ocr >> 28) & 7u) == 0u) return nullptr;
    for (uint32_t i = 0; i < 100u; ++i) {
        if (!d.cmd(5u, 0x00300000u, kCmdResp48, &ocr)) return nullptr;
        if (ocr & (1u << 31)) break;
        usr::sleep_ms(ring, 5u);
    }
    if (!(ocr & (1u << 31))) return nullptr;

    uint32_t r0 = 0;
    if (!d.cmd(3u, 0u, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck, &r0)) return nullptr;
    d.rca = r0 & 0xFFFF0000u;
    if (!d.cmd(7u, d.rca, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck)) return nullptr;

    uint16_t vid = 0, pid = 0;
    if (!d.read_cis_ids(&vid, &pid) || vid != kBrcmSdioVid) return nullptr;
    d.chip_id = pid;

    // Enable Function 1 (Silicon Backplane) and read ChipCommon ID.
    (void)d.cmd52(true, 0u, 0x02u, 0x02u); // IOEx = F1
    for (uint32_t i = 0; i < 100u; ++i) {
        uint8_t ior = 0;
        if (d.cmd52(false, 0u, 0x03u, 0u, &ior) && (ior & 0x02u)) break;
        usr::sleep_ms(ring, 2u);
    }
    uint32_t cc_id = 0;
    if (d.bp_read32(0x18000000u, &cc_id)) d.chip_id = static_cast<uint16_t>(cc_id & 0xFFFFu);

    d.load_firmware(ring);

    d.base.name = "brcmfmac";
    d.base.rx_ring_size = 16u;
    d.base.tx_frame = brcm_tx_frame;
    d.base.rx_has_pending = brcm_rx_pending;
    d.base.rx_pop = brcm_rx_pop;
    d.base.rx_repost = [](NicDev*, uint32_t) {};
    d.base.ack_irq = [](NicDev*) {};
    d.base.link_up = [](NicDev* n) { return self(n).fw_loaded; };
    d.base.set_promisc = [](NicDev*, abi::IoRing&, bool) -> int32_t { return abi::kErrOk; };
    for (size_t i = 0; i < 6u; ++i) d.base.mac[i] = info.mac[i];
    if (d.base.mac[0] == 0 && d.base.mac[1] == 0) {
        d.base.mac[0] = 0x02u;
        d.base.mac[1] = 0x43u;
        d.base.mac[2] = 0x45u;
        d.base.mac[5] = 0x01u;
    }
    usr::KlogLine(ring).s("brcmfmac: Broadcom SDIO Wi-Fi chip=0x").x(d.chip_id, 4);
    return probe.done();
}

} // namespace net
