// Broadcom FullMAC Wi-Fi driver: BCM43455 SDIO (RPi 4B) and BCM4377/4378/4387/4388/4389 PCIe (Apple Silicon)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "common/read_all.h"
#include "common/sdhci.h"
#include "drivers/nic.h"

namespace net {
namespace {

using namespace usr::sdhci;

// Broadcom Silicon Backplane (AXI / BCMA) common constants
constexpr uint32_t kChipCommonBase     = 0x18000000u;
constexpr uint32_t kChipCommonEromPtr  = 0x00FCu;
constexpr uint32_t kAiIoCtrl           = 0x0408u;
constexpr uint32_t kAiResetCtrl        = 0x0800u;
constexpr uint32_t kSicfClockEn        = 0x0001u;
constexpr uint32_t kSicfFgc            = 0x0002u;
constexpr uint32_t kSicfCpuHalt        = 0x0020u;
constexpr uint32_t kAircReset          = 0x0001u;

// Broadcom Core IDs (EROM)
enum BrcmCoreId : uint16_t {
    kCoreChipCommon = 0x800u,
    kCoreSocRam     = 0x80Eu,
    kCorePcie2      = 0x83Cu,
    kCoreArmCr4     = 0x83Eu,
    kCoreArmCa7     = 0x847u,
    kCoreSysMem     = 0x849u,
};

// Broadcom SDIO Backplane (Function 1) & SDPCM constants
constexpr uint32_t kSbsdioFunc1WinLow  = 0x1000Au;
constexpr uint32_t kSbsdioFunc1WinMid  = 0x1000Bu;
constexpr uint32_t kSbsdioFunc1WinHigh = 0x1000Cu;
constexpr uint32_t kSbsdioFunc1ChipClk = 0x1000Eu;
constexpr uint32_t kSbsdioWindowMask   = 0x00007FFFu;
constexpr uint32_t kSbsdioDataAddr     = 0x00008000u;
constexpr uint32_t kCr4RamBase         = 0x00198000u;
constexpr uint32_t kCr4RamSize         = 0x000C8000u;
constexpr uint32_t kCr4WrapBase        = 0x18102000u;
constexpr uint32_t kBrcmSdioVid        = 0x02D0u;

// Broadcom Apple Silicon PCIe Wi-Fi Device IDs (Vendor 0x14E4)
constexpr uint16_t kPciDevBcm4377      = 0x4418u;
constexpr uint16_t kPciDevBcm4378      = 0x4425u;
constexpr uint16_t kPciDevBcm4387      = 0x4433u;
constexpr uint16_t kPciDevBcm4388      = 0x4434u;
constexpr uint16_t kPciDevBcm4388Alt   = 0x4435u; // M3/M4 BCM4388 rev2/alt Wi-Fi 6E
constexpr uint16_t kPciDevBcm4389      = 0x4441u; // M4/M5 BCM4389 Wi-Fi 7 (primary)
constexpr uint16_t kPciDevBcm4389Alt1  = 0x4442u; // M4/M5 BCM4389 Wi-Fi 7 (alt 1)
constexpr uint16_t kPciDevBcm4389Alt2  = 0x4443u; // M4/M5 BCM4389 Wi-Fi 7 (alt 2)

// PCIe config space backplane/TCM window registers
constexpr uint16_t kPciBar2Win         = 0x0070u;
constexpr uint16_t kPciBar0Win         = 0x0080u;
constexpr uint32_t kBar0WinSize        = 0x1000u;
constexpr uint32_t kBar0WinMask        = kBar0WinSize - 1u;

// PCIe2 core registers (rev < 64 vs rev >= 64)
enum PcieCoreReg : uint32_t {
    kPcie2IntStatus   = 0x0020u,
    kPcie2IntMask     = 0x0024u,
    kPcie2H2dMailBox0 = 0x0140u,
    kPcie2D2hMailBox0 = 0x0148u,
    kPcie64IntStatus  = 0x0C10u,
    kPcie64IntMask    = 0x0C14u,
    kPcie64H2dDb0     = 0x0C20u,
    kPcie64D2hDb0     = 0x0C30u,
};

constexpr uint32_t kPcieIrqFn0Mask     = 0x00010000u; // D2H mailbox / ring completion interrupt

// Shared firmware/host MsgBuf constants
constexpr uint32_t kSharedFlagHostReady = 1u << 16;
constexpr uint32_t kSharedFlagDmaIdx    = 1u << 8;

// Common MsgBuf ring IDs
constexpr uint32_t kRingH2dCtrlSubmit   = 0u;
constexpr uint32_t kRingH2dRxPost       = 1u;
constexpr uint32_t kRingD2hCtrlComplete = 2u;
constexpr uint32_t kRingD2hTxComplete   = 3u;
constexpr uint32_t kRingD2hRxComplete   = 4u;
constexpr uint32_t kRingH2dTxPost       = 5u;
constexpr uint32_t kCommonRingCount     = 5u;

constexpr uint32_t kRingItems           = 64u;
constexpr uint32_t kItemSizeCtrlSub     = 40u;
constexpr uint32_t kItemSizeRxPost      = 32u;
constexpr uint32_t kItemSizeCtrlComp    = 24u;
constexpr uint32_t kItemSizeTxComp      = 24u;
constexpr uint32_t kItemSizeRxComp      = 40u;
constexpr uint32_t kItemSizeTxPost      = 48u;

constexpr uint32_t kNumTxBufs           = 32u;
constexpr uint32_t kNumRxBufs           = 32u;
constexpr uint32_t kPktBufSize          = 2048u;
constexpr uint32_t kCtrlBufSize         = 4096u;
constexpr uint32_t kScratchBufSize      = 8192u;

// MsgBuf message types
constexpr uint8_t  kMsgTypeIoctlPtrReq  = 0x09u;
constexpr uint8_t  kMsgTypeIoctlResp    = 0x0Cu;
constexpr uint8_t  kMsgTypeTxPost       = 0x10u;
constexpr uint8_t  kMsgTypeTxStatus     = 0x11u;
constexpr uint8_t  kMsgTypeRxBufPost    = 0x12u;
constexpr uint8_t  kMsgTypeRxComplete   = 0x14u;
constexpr uint8_t  kMsgTypeFlowCreate   = 0x17u;

// Standard Broadcom WLC IOCTLs
constexpr uint32_t kWlcUp               = 2u;
constexpr uint32_t kWlcDown             = 3u;
constexpr uint32_t kWlcDisassoc         = 52u;
constexpr uint32_t kWlcGetVar           = 262u;
constexpr uint32_t kWlcSetVar           = 263u;

// --- Shared Firmware & NVRAM Helpers ---

bool read_fw_file(abi::IoRing& ring, const char* name, usr::Vec<char>& out) {
    char path[160]{};
    auto try_prefix = [&](const char* prefix) {
        size_t n = 0;
        while (*prefix && n + 1u < sizeof(path)) path[n++] = *prefix++;
        const char* s = name;
        while (*s && n + 1u < sizeof(path)) path[n++] = *s++;
        path[n] = '\0';
        out.clear();
        return usr::read_all(ring, path, out) && !out.empty();
    };
    return try_prefix("/lib/firmware/brcm/") || try_prefix("/ext2/lib/firmware/brcm/");
}

// Sanitize Broadcom NVRAM text: strip comments/blank lines, NUL-separate key=val,
// 4-byte NUL pad, and append 4-byte LE inverted-length token.
bool sanitize_nvram(const usr::Vec<char>& raw, usr::Vec<uint8_t>& out) {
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

// --- SDIO FullMAC Driver (BCM43455) ---

struct BrcmWifi {
    NicDev base;
    usr::SdhciRegs sd;
    uint32_t rca;
    uint32_t cur_win;
    uint16_t chip_id;
    uint8_t  tx_seq;
    bool     fw_loaded;
    uint8_t  rx_buf[2048];
    uint32_t rx_len;
    bool     rx_ready;

    bool cmd52(bool write, uint8_t fn, uint32_t addr, uint8_t val_in, uint8_t* val_out = nullptr) {
        const uint32_t arg = (write ? (1u << 31) : 0u) |
                             (static_cast<uint32_t>(fn & 7u) << 28) |
                             ((addr & 0x1FFFFu) << 9) |
                             (write ? val_in : 0u);
        uint32_t r0 = 0;
        if (!sd.cmd(52u, arg, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck, &r0)) return false;
        if (val_out) *val_out = static_cast<uint8_t>(r0 & 0xFFu);
        return true;
    }

    bool cmd53_bytes(bool write, uint8_t fn, uint32_t addr, bool incr, uint8_t* buf, uint32_t len) {
        if (!len || len > 512u) return false;
        const uint32_t count = (len == 512u) ? 0u : len;
        const uint32_t arg = (write ? (1u << 31) : 0u) |
                             (static_cast<uint32_t>(fn & 7u) << 28) |
                             (incr ? (1u << 26) : 0u) |
                             ((addr & 0x1FFFFu) << 9) |
                             (count & 0x1FFu);
        sd.w32(kRegBlkSizeCnt, (1u << 16) | len);
        const uint32_t flags = kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck | kCmdDataPresent | (write ? 0u : kXferRead);
        if (!sd.cmd(53u, arg, flags)) return false;
        if (!sd.wait_set(kRegIntStatus, write ? kIntBufWrReady : kIntBufRdReady)) {
            sd.w32(kRegIntStatus, 0xFFFFFFFFu);
            return false;
        }
        sd.w32(kRegIntStatus, write ? kIntBufWrReady : kIntBufRdReady);
        const uint32_t words = (len + 3u) / 4u;
        for (uint32_t i = 0; i < words; ++i) {
            if (write) {
                uint32_t w = 0;
                for (uint32_t b = 0; b < 4u && i * 4u + b < len; ++b)
                    w |= static_cast<uint32_t>(buf[i * 4u + b]) << (b * 8u);
                sd.w32(kRegDataPort, w);
            } else {
                const uint32_t w = sd.r32(kRegDataPort);
                for (uint32_t b = 0; b < 4u && i * 4u + b < len; ++b)
                    buf[i * 4u + b] = static_cast<uint8_t>(w >> (b * 8u));
            }
        }
        const bool ok = sd.wait_set(kRegIntStatus, kIntXferDone);
        sd.w32(kRegIntStatus, 0xFFFFFFFFu);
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

    bool read_cis_ids(uint16_t* vid, uint16_t* pid) {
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
            if (code == 0x20u && tlen >= 4u) {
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
        (void)cmd52(true, 1u, kSbsdioFunc1ChipClk, 0x10u);
        for (uint32_t t = 0; t < 50u; ++t) {
            uint8_t clk = 0;
            if (cmd52(false, 1u, kSbsdioFunc1ChipClk, 0u, &clk) && (clk & 0x80u)) break;
            usr::sleep_ms(ring, 1u);
        }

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

        const uint32_t rstvec = abi::rd_le32(reinterpret_cast<const uint8_t*>(fw.data()));
        cr4_set_active(rstvec);

        (void)cmd52(true, 0u, 0x02u, 0x06u);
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

BrcmWifi& sdio_self(NicDev* n) { return *reinterpret_cast<BrcmWifi*>(n); }

void brcm_sdio_tx_frame(NicDev* nic, abi::IoRing&, const uint8_t* frame, size_t len) {
    auto& d = sdio_self(nic);
    if (!d.fw_loaded || !len || len > 1518u) return;
    uint8_t pkt[1600]{};
    const uint16_t total = static_cast<uint16_t>(16u + len);
    abi::wr_le16(pkt + 0u, total);
    abi::wr_le16(pkt + 2u, static_cast<uint16_t>(~total));
    pkt[4] = d.tx_seq++;
    pkt[5] = 2u;
    pkt[7] = 12u;
    pkt[12] = 0x20u;
    nic_fast_copy(pkt + 16u, frame, len);
    const uint32_t aligned = (total + 3u) & ~3u;
    size_t done = 0;
    while (done < aligned) {
        const uint32_t chunk = (aligned - done > 512u) ? 512u : static_cast<uint32_t>(aligned - done);
        if (!d.cmd53_bytes(true, 2u, kSbsdioDataAddr, false, pkt + done, chunk)) break;
        done += chunk;
    }
}

bool brcm_sdio_rx_pending(const NicDev* nic) {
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

bool brcm_sdio_rx_pop(NicDev* nic, const volatile uint8_t** frame, uint32_t* len, uint32_t* token) {
    auto& d = sdio_self(nic);
    if (!d.rx_ready) return false;
    *frame = d.rx_buf;
    *len = d.rx_len;
    *token = 0u;
    d.rx_ready = false;
    return true;
}

// --- PCIe FullMAC MsgBuf Driver (BCM4377 / BCM4378 / BCM4387 / BCM4388 / BCM4389) ---

struct PcieChipProfile {
    uint16_t    pci_dev;
    uint16_t    chip_num;
    const char* name;
    const char* fw_base;
    const char* alt_fw_base;
    uint32_t    default_ram_base;
    uint32_t    default_ram_size;
    bool        is_ca7;
};

constexpr PcieChipProfile kPcieChips[] = {
    {kPciDevBcm4377,     0x4377u, "BCM4377", "brcmfmac4377b3-pcie", nullptr,               0x00170000u, 0x000F0000u, false},
    {kPciDevBcm4378,     0x4378u, "BCM4378", "brcmfmac4378b1-pcie", nullptr,               0x00370000u, 0x00240000u, true},
    {kPciDevBcm4387,     0x4387u, "BCM4387", "brcmfmac4387c2-pcie", nullptr,               0x00200000u, 0x00300000u, true},
    {kPciDevBcm4388,     0x4388u, "BCM4388", "brcmfmac4388c2-pcie", "brcmfmac4388c1-pcie", 0x00200000u, 0x00380000u, true},
    {kPciDevBcm4388Alt,  0x4388u, "BCM4388", "brcmfmac4388c2-pcie", "brcmfmac4388b0-pcie", 0x00200000u, 0x00380000u, true},
    {kPciDevBcm4389,     0x4389u, "BCM4389", "brcmfmac4389c1-pcie", "brcmfmac4389b0-pcie", 0x00200000u, 0x00400000u, true},
    {kPciDevBcm4389Alt1, 0x4389u, "BCM4389", "brcmfmac4389c1-pcie", "brcmfmac4389b0-pcie", 0x00200000u, 0x00400000u, true},
    {kPciDevBcm4389Alt2, 0x4389u, "BCM4389", "brcmfmac4389c1-pcie", "brcmfmac4389b0-pcie", 0x00200000u, 0x00400000u, true},
};

const PcieChipProfile* lookup_pcie_chip(uint16_t pci_dev) {
    for (const auto& c : kPcieChips) {
        if (c.pci_dev == pci_dev) return &c;
    }
    return nullptr;
}

struct MsgRing {
    uintptr_t va = 0;
    uint64_t  pa = 0;
    uint16_t  id = 0;
    uint16_t  max_items = 0;
    uint16_t  item_size = 0;
    uint16_t  w_ptr = 0;
    uint16_t  r_ptr = 0;
};

struct BrcmPcieWifi {
    NicDev base{};
    abi::IoRing* ring = nullptr;
    uint32_t  bdf = 0;
    uintptr_t bar0 = 0;
    uint64_t  bar0_size = 0;
    uintptr_t bar2 = 0;
    uint64_t  bar2_size = 0;

    uint32_t  cur_bar0_win = 0xFFFFFFFFu;
    uint32_t  cur_bar2_win = 0xFFFFFFFFu;

    const PcieChipProfile* profile = nullptr;
    uint16_t  chip_id = 0;
    uint8_t   chip_rev = 0;
    uint16_t  arm_core_id = 0;
    uint32_t  arm_base = 0;
    uint32_t  arm_wrap = 0;
    uint32_t  pcie_base = 0;
    uint8_t   pcie_rev = 64u;
    uint32_t  ram_base = 0;
    uint32_t  ram_size = 0;

    // Firmware shared metadata in TCM.
    uint32_t  shared_tcm = 0;
    uint32_t  shared_flags = 0;
    uint32_t  ring_info_tcm = 0;
    uint32_t  max_rxbufpost = kNumRxBufs;
    bool      fw_loaded = false;
    bool      rings_up = false;
    bool      radio_on = true;
    bool      associated = false;

    // MsgBuf rings.
    MsgRing   h2d_ctrl{};
    MsgRing   h2d_rxpost{};
    MsgRing   d2h_ctrl{};
    MsgRing   d2h_txcomp{};
    MsgRing   d2h_rxcomp{};
    MsgRing   h2d_txpost{};

    // DMA shared index arrays and buffers.
    uintptr_t idx_va = 0;
    uint64_t  idx_pa = 0;
    uintptr_t scratch_va = 0;
    uint64_t  scratch_pa = 0;
    uintptr_t ctrl_va = 0;
    uint64_t  ctrl_pa = 0;
    uintptr_t tx_buf_va = 0;
    uint64_t  tx_buf_pa = 0;
    uintptr_t rx_buf_va = 0;
    uint64_t  rx_buf_pa = 0;

    bool      tx_in_use[kNumTxBufs]{};
    uint16_t  ioctl_trans_id = 1u;
    uint32_t  tx_pkt_seq = 1u;
    uint64_t  tx_frames = 0;
    uint64_t  rx_frames = 0;

    // Apple DT firmware naming tokens (e.g. "apple,honshu", "MID", module/vendor, SoC tag).
    char      board_type[48]{};
    char      antenna_sku[24]{};
    char      module_name[24]{};
    char      vendor_name[24]{};
    char      soc_board[24]{};

    // --- BAR0 Backplane Access ---

    bool set_bar0_win(uint32_t addr) {
        const uint32_t win = addr & ~kBar0WinMask;
        if (win == cur_bar0_win) return true;
        if (!usr::pci_cfg_write_masked(*ring, bdf, kPciBar0Win, win, 0xFFFFFFFFu)) return false;
        cur_bar0_win = win;
        return true;
    }

    uint32_t bp_r32(uint32_t addr) {
        if (!set_bar0_win(addr)) return 0xFFFFFFFFu;
        return usr::mmio_le_r32(bar0 + (addr & kBar0WinMask));
    }

    void bp_w32(uint32_t addr, uint32_t val) {
        if (!set_bar0_win(addr)) return;
        usr::mmio_le_w32(bar0 + (addr & kBar0WinMask), val);
    }

    uint32_t pcie_r32(uint32_t off) const {
        if (off + 4u <= bar0_size && bar0_size >= 0x4000u) {
            // PCIe2 core registers are also directly mapped at BAR0 + 0x2000 on 32 KiB BAR0.
            return usr::mmio_le_r32(bar0 + 0x2000u + off);
        }
        return usr::mmio_le_r32(bar0 + off);
    }

    void pcie_w32(uint32_t off, uint32_t val) const {
        if (off + 4u <= bar0_size && bar0_size >= 0x4000u) {
            usr::mmio_le_w32(bar0 + 0x2000u + off, val);
            return;
        }
        usr::mmio_le_w32(bar0 + off, val);
    }

    // --- BAR2 TCM SRAM Access ---

    bool map_tcm_offset(uint32_t tcm_off, uintptr_t* out_va) {
        if (!bar2 || !bar2_size) return false;
        if (static_cast<uint64_t>(tcm_off) + 4u <= bar2_size) {
            *out_va = bar2 + tcm_off;
            return true;
        }
        const uint32_t win_sz = static_cast<uint32_t>(bar2_size < 0x400000u ? bar2_size : 0x400000u);
        const uint32_t win_base = tcm_off & ~(win_sz - 1u);
        if (win_base != cur_bar2_win) {
            if (!usr::pci_cfg_write_masked(*ring, bdf, kPciBar2Win, win_base, 0xFFFFFFFFu)) return false;
            cur_bar2_win = win_base;
        }
        *out_va = bar2 + (tcm_off - win_base);
        return true;
    }

    uint32_t tcm_r32(uint32_t off) {
        uintptr_t va = 0;
        if (!map_tcm_offset(off, &va)) return 0u;
        return usr::mmio_le_r32(va);
    }

    void tcm_w32(uint32_t off, uint32_t val) {
        uintptr_t va = 0;
        if (!map_tcm_offset(off, &va)) return;
        usr::mmio_le_w32(va, val);
    }

    void tcm_w16(uint32_t off, uint16_t val) {
        uintptr_t va = 0;
        if (!map_tcm_offset(off, &va)) return;
        usr::mmio_le_w16(va, val);
    }

    void tcm_w64(uint32_t off, uint64_t val) {
        tcm_w32(off, static_cast<uint32_t>(val & 0xFFFFFFFFu));
        tcm_w32(off + 4u, static_cast<uint32_t>(val >> 32));
    }

    bool tcm_write_bytes(uint32_t off, const uint8_t* data, size_t len) {
        size_t pos = 0;
        while (pos + 4u <= len) {
            tcm_w32(off + static_cast<uint32_t>(pos), abi::rd_le32(data + pos));
            pos += 4u;
        }
        while (pos < len) {
            uintptr_t va = 0;
            if (!map_tcm_offset(off + static_cast<uint32_t>(pos), &va)) return false;
            usr::mmio_w8(va, data[pos]);
            ++pos;
        }
        return true;
    }

    // --- Backplane EROM Core Discovery ---

    void discover_cores() {
        const uint32_t cc_id = bp_r32(kChipCommonBase);
        chip_id  = static_cast<uint16_t>(cc_id & 0xFFFFu);
        chip_rev = static_cast<uint8_t>((cc_id >> 16) & 0x0Fu);
        if (chip_id == 0u || chip_id == 0xFFFFu) chip_id = profile->chip_num;

        ram_base = profile->default_ram_base;
        ram_size = profile->default_ram_size;
        arm_core_id = profile->is_ca7 ? kCoreArmCa7 : kCoreArmCr4;

        const uint32_t erom_ptr = bp_r32(kChipCommonBase + kChipCommonEromPtr);
        if (erom_ptr == 0u || erom_ptr == 0xFFFFFFFFu) return;

        // Walk BCMA/AXI EROM entries (up to 1024 words).
        uint16_t cur_cid = 0;
        uint8_t  cur_rev = 0;
        uint32_t cur_base = 0;
        uint32_t cur_wrap = 0;

        auto commit_core = [&]() {
            if (!cur_cid) return;
            if (cur_cid == kCoreArmCr4 || cur_cid == kCoreArmCa7) {
                arm_core_id = cur_cid;
                arm_base = cur_base;
                arm_wrap = cur_wrap;
            } else if (cur_cid == kCorePcie2) {
                pcie_base = cur_base;
                pcie_rev = cur_rev;
            } else if ((cur_cid == kCoreSysMem || cur_cid == kCoreSocRam) && cur_base != 0u) {
                if (cur_base < 0x18000000u) ram_base = cur_base;
            }
        };

        for (uint32_t i = 0; i < 1024u; ++i) {
            const uint32_t w = bp_r32(erom_ptr + i * 4u);
            if (w == 0x0Fu || (w & 0x0Fu) == 0x0Fu) {
                commit_core();
                break;
            }
            const uint32_t tag = w & 0x07u;
            if (tag == 0x01u) { // Component ID A + B
                commit_core();
                cur_cid = static_cast<uint16_t>((w >> 8) & 0x0FFFu);
                cur_base = 0u;
                cur_wrap = 0u;
                const uint32_t w2 = bp_r32(erom_ptr + (++i) * 4u);
                cur_rev = static_cast<uint8_t>((w2 >> 24) & 0xFFu);
            } else if (tag == 0x05u) { // Address descriptor
                const uint32_t addr = w & 0xFFFFF000u;
                const uint32_t atype = (w >> 6) & 0x03u;
                if (w & (1u << 3)) ++i; // 64-bit address upper word
                if ((w & 0x30u) == 0x30u) {
                    const uint32_t sz = bp_r32(erom_ptr + (++i) * 4u);
                    if (sz & (1u << 3)) ++i;
                }
                if (atype == 0u && cur_base == 0u) cur_base = addr;
                else if (atype == 2u && cur_wrap == 0u) cur_wrap = addr;
            }
        }
    }

    // --- ARM CR4 / CA7 Reset Control ---

    void arm_hold_reset() {
        if (!arm_wrap) return;
        bp_w32(arm_wrap + kAiIoCtrl, kSicfCpuHalt | kSicfFgc | kSicfClockEn);
        bp_w32(arm_wrap + kAiResetCtrl, kAircReset);
        usr::sleep_ms(*ring, 1u);
        bp_w32(arm_wrap + kAiResetCtrl, 0u);
        bp_w32(arm_wrap + kAiIoCtrl, kSicfCpuHalt | kSicfClockEn);
    }

    void arm_release_reset(uint32_t rstvec) {
        if (arm_core_id == kCoreArmCr4) {
            tcm_w32(0u, rstvec);
        }
        if (!arm_wrap) return;
        bp_w32(arm_wrap + kAiIoCtrl, kSicfClockEn);
        bp_w32(arm_wrap + kAiResetCtrl, 0u);
        nic_mb();
    }

    // --- Apple DT Board-Type / Antenna-SKU Discovery ---

    void discover_apple_dt_tokens() {
        auto copy_str = [](char* dst, size_t cap, const char* src) {
            size_t i = 0;
            while (src[i] && i + 1u < cap) { dst[i] = src[i]; ++i; }
            dst[i] = '\0';
        };
        auto has_prefix = [](const char* s, const char* pfx) {
            while (*pfx) {
                if (*s++ != *pfx++) return false;
            }
            return true;
        };

        // Detect M3/M4/M5 Apple Silicon SoC family from boot platform devices as a fallback board tag.
        usr::for_each_platform_dev(*ring, [&](uint32_t, const abi::PlatformDevInfo& dev) {
            if (!dev.compat[0]) return true;
            if (has_prefix(dev.compat, "apple,t8142") || has_prefix(dev.compat, "apple,t605")) {
                copy_str(soc_board, sizeof(soc_board), "apple,t8142");
                return false;
            }
            if (has_prefix(dev.compat, "apple,t8132") || has_prefix(dev.compat, "apple,t604")) {
                copy_str(soc_board, sizeof(soc_board), "apple,t8132");
                return false;
            }
            if (has_prefix(dev.compat, "apple,t8122") || has_prefix(dev.compat, "apple,t603")) {
                copy_str(soc_board, sizeof(soc_board), "apple,t8122");
                return false;
            }
            return true;
        }, 0u, 32u);

        const int32_t fd = usr::p9_open(*ring, "/proc/cmdline", abi::kOpenRead);
        if (fd < 0) return;
        char buf[512]{};
        const int32_t n = usr::p9_read(*ring, fd, buf, sizeof(buf) - 1u);
        usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 141));
        if (n <= 0) return;

        auto extract = [&](const char* key, char* dst, size_t cap) {
            const size_t klen = usr::cstr_len(key);
            for (int32_t i = 0; i + static_cast<int32_t>(klen) < n; ++i) {
                if (i > 0 && buf[i - 1] != ' ') continue;
                if (__builtin_memcmp(buf + i, key, klen) != 0) continue;
                size_t p = 0;
                for (int32_t j = i + static_cast<int32_t>(klen);
                     j < n && buf[j] != ' ' && buf[j] != '\n' && p + 1u < cap; ++j) {
                    dst[p++] = buf[j];
                }
                dst[p] = '\0';
                return;
            }
        };
        extract("brcm.board=",  board_type,  sizeof(board_type));
        extract("brcm.sku=",    antenna_sku, sizeof(antenna_sku));
        extract("brcm.module=", module_name, sizeof(module_name));
        extract("brcm.vendor=", vendor_name, sizeof(vendor_name));
    }

    bool load_apple_fw_asset(const char* ext, usr::Vec<char>& out, char* matched_name, size_t name_cap) {
        auto try_name = [&](const char* a, const char* b, const char* c, const char* d, const char* e) {
            char fn[160]{};
            size_t n = 0;
            auto put = [&](const char* s) {
                while (s && *s && n + 1u < sizeof(fn)) fn[n++] = *s++;
            };
            put(a); put(b); put(c); put(d); put(e);
            fn[n] = '\0';
            if (!read_fw_file(*ring, fn, out)) return false;
            if (matched_name && name_cap > 0u) {
                size_t k = 0;
                while (fn[k] && k + 1u < name_cap) { matched_name[k] = fn[k]; ++k; }
                matched_name[k] = '\0';
            }
            return true;
        };

        auto try_base = [&](const char* fw_base) {
            if (!fw_base || !fw_base[0]) return false;
            // 1. Apple board-type + antenna-sku + module/vendor (e.g. brcmfmac4388c2-pcie.apple,fiji-X3-M-YS.txt)
            if (board_type[0] && antenna_sku[0] && module_name[0]) {
                char suffix[112]{};
                size_t n = 0;
                auto put = [&](const char* s) { while (s && *s && n + 1u < sizeof(suffix)) suffix[n++] = *s++; };
                put("."); put(board_type); put("-"); put(antenna_sku); put("-"); put(module_name);
                if (vendor_name[0]) { put("-"); put(vendor_name); }
                put(ext);
                suffix[n] = '\0';
                if (try_name(fw_base, suffix, nullptr, nullptr, nullptr)) return true;
            }
            // 2. Apple board-type + antenna-sku specific (e.g. brcmfmac4389c1-pcie.apple,samoa-X3.txt)
            if (board_type[0] && antenna_sku[0]) {
                char suffix[80]{};
                size_t n = 0;
                auto put = [&](const char* s) { while (*s && n + 1u < sizeof(suffix)) suffix[n++] = *s++; };
                put("."); put(board_type); put("-"); put(antenna_sku); put(ext);
                suffix[n] = '\0';
                if (try_name(fw_base, suffix, nullptr, nullptr, nullptr)) return true;
            }
            // 3. Apple board-type specific (e.g. brcmfmac4388c2-pcie.apple,fiji.bin / .txt / .clmb / .txcap_blob)
            if (board_type[0] && try_name(fw_base, ".", board_type, ext, nullptr)) return true;
            // 4. Apple M3/M4/M5 SoC generation fallback (+ optional antenna SKU)
            if (soc_board[0] && antenna_sku[0]) {
                char suffix[64]{};
                size_t n = 0;
                auto put = [&](const char* s) { while (*s && n + 1u < sizeof(suffix)) suffix[n++] = *s++; };
                put("."); put(soc_board); put("-"); put(antenna_sku); put(ext);
                suffix[n] = '\0';
                if (try_name(fw_base, suffix, nullptr, nullptr, nullptr)) return true;
            }
            if (soc_board[0] && try_name(fw_base, ".", soc_board, ext, nullptr)) return true;
            // 5. Revision-specific generic (e.g. brcmfmac4389c1-pcie.bin)
            return try_name(fw_base, ext, nullptr, nullptr, nullptr);
        };

        if (try_base(profile->fw_base)) return true;
        if (profile->alt_fw_base && try_base(profile->alt_fw_base)) return true;

        // 6. Generic chip fallback (e.g. brcmfmac4388-pcie.bin / brcmfmac4389-pcie.bin)
        char generic[32] = "brcmfmac";
        size_t g = 8u;
        const char* cname = profile->name + 3; // skip "BCM"
        while (*cname && g + 6u < sizeof(generic)) generic[g++] = *cname++;
        constexpr char kTail[] = "-pcie";
        for (size_t i = 0; i < 5u && g + 1u < sizeof(generic); ++i) generic[g++] = kTail[i];
        generic[g] = '\0';
        return try_base(generic);
    }

    // --- MsgBuf Ring Index & Doorbell Helpers ---

    volatile uint16_t* h2d_w_idx(uint32_t idx) const {
        return reinterpret_cast<volatile uint16_t*>(idx_va + idx * 2u);
    }
    volatile uint16_t* h2d_r_idx(uint32_t idx) const {
        return reinterpret_cast<volatile uint16_t*>(idx_va + 0x100u + idx * 2u);
    }
    volatile uint16_t* d2h_w_idx(uint32_t idx) const {
        return reinterpret_cast<volatile uint16_t*>(idx_va + 0x200u + idx * 2u);
    }
    volatile uint16_t* d2h_r_idx(uint32_t idx) const {
        return reinterpret_cast<volatile uint16_t*>(idx_va + 0x300u + idx * 2u);
    }

    void ring_h2d_doorbell(uint32_t val = 1u) {
        nic_dma_wmb();
        if (pcie_rev >= 64u) pcie_w32(kPcie64H2dDb0, val);
        else pcie_w32(kPcie2H2dMailBox0, val);
    }

    uint8_t* ring_slot(const MsgRing& r, uint16_t idx) const {
        return reinterpret_cast<uint8_t*>(r.va + static_cast<uintptr_t>(idx % r.max_items) * r.item_size);
    }

    bool alloc_ring(MsgRing& r, uint16_t id, uint16_t items, uint16_t item_size) {
        r.id = id;
        r.max_items = items;
        r.item_size = item_size;
        r.w_ptr = 0u;
        r.r_ptr = 0u;
        const uint32_t bytes = (static_cast<uint32_t>(items) * item_size + 4095u) & ~4095u;
        r.va = nic_dma_alloc(&base, *ring, bytes, &r.pa, 0u);
        return r.va != 0u;
    }

    void post_rx_buf(uint32_t idx) {
        if (!rings_up || idx >= kNumRxBufs) return;
        uint8_t* slot = ring_slot(h2d_rxpost, h2d_rxpost.w_ptr);
        __builtin_memset(slot, 0, h2d_rxpost.item_size);
        // Common MsgBuf header (8B) + RX post descriptor: [0]=msgtype, [1]=ifidx, [2]=flags, [8..11]=req_id,
        // [16..17]=data_buf_len, [24..31]=data_buf_addr (LE64).
        slot[0] = kMsgTypeRxBufPost;
        abi::wr_le32(slot + 8u, idx + 1u);
        abi::wr_le16(slot + 16u, static_cast<uint16_t>(kPktBufSize));
        abi::wr_le64(slot + 24u, rx_buf_pa + static_cast<uint64_t>(idx) * kPktBufSize);
        h2d_rxpost.w_ptr = static_cast<uint16_t>((h2d_rxpost.w_ptr + 1u) % h2d_rxpost.max_items);
        *h2d_w_idx(kRingH2dRxPost) = abi::cpu_to_le16(h2d_rxpost.w_ptr);
    }

    bool init_msgbuf_rings() {
        if (!alloc_ring(h2d_ctrl,   kRingH2dCtrlSubmit,   kRingItems, kItemSizeCtrlSub)) return false;
        if (!alloc_ring(h2d_rxpost, kRingH2dRxPost,       kRingItems, kItemSizeRxPost)) return false;
        if (!alloc_ring(d2h_ctrl,   kRingD2hCtrlComplete, kRingItems, kItemSizeCtrlComp)) return false;
        if (!alloc_ring(d2h_txcomp, kRingD2hTxComplete,   kRingItems, kItemSizeTxComp)) return false;
        if (!alloc_ring(d2h_rxcomp, kRingD2hRxComplete,   kRingItems, kItemSizeRxComp)) return false;
        if (!alloc_ring(h2d_txpost, kRingH2dTxPost,       kRingItems, kItemSizeTxPost)) return false;

        idx_va     = nic_dma_alloc(&base, *ring, 4096u, &idx_pa, 0u);
        scratch_va = nic_dma_alloc(&base, *ring, kScratchBufSize, &scratch_pa, 0u);
        ctrl_va    = nic_dma_alloc(&base, *ring, kCtrlBufSize, &ctrl_pa, 0u);
        tx_buf_va  = nic_dma_alloc(&base, *ring, kNumTxBufs * kPktBufSize, &tx_buf_pa, 0u);
        rx_buf_va  = nic_dma_alloc(&base, *ring, kNumRxBufs * kPktBufSize, &rx_buf_pa, 0u);
        if (!idx_va || !scratch_va || !ctrl_va || !tx_buf_va || !rx_buf_va) return false;

        // Program PcieRingInfo in TCM at ring_info_tcm.
        if (ring_info_tcm >= ram_base && ring_info_tcm + 0x40u < ram_base + ram_size) {
            const uint32_t ringmem_tcm = tcm_r32(ring_info_tcm + 0x00u);
            // Write DMA index base addresses (H2D write/read, D2H write/read).
            tcm_w64(ring_info_tcm + 0x08u, idx_pa + 0x000u);
            tcm_w64(ring_info_tcm + 0x10u, idx_pa + 0x100u);
            tcm_w64(ring_info_tcm + 0x18u, idx_pa + 0x200u);
            tcm_w64(ring_info_tcm + 0x20u, idx_pa + 0x300u);

            // Program the 5 common ring descriptors in TCM ringmem (16 bytes each: max_item, len_item, base_addr).
            const MsgRing* common[kCommonRingCount] = {&h2d_ctrl, &h2d_rxpost, &d2h_ctrl, &d2h_txcomp, &d2h_rxcomp};
            if (ringmem_tcm >= ram_base && ringmem_tcm + kCommonRingCount * 16u < ram_base + ram_size) {
                for (uint32_t i = 0; i < kCommonRingCount; ++i) {
                    const uint32_t off = ringmem_tcm + i * 16u;
                    tcm_w16(off + 0u, common[i]->max_items);
                    tcm_w16(off + 2u, common[i]->item_size);
                    tcm_w32(off + 4u, 0u);
                    tcm_w64(off + 8u, common[i]->pa);
                }
            }
        }

        // Program scratch buffer PA & notify firmware that host MsgBuf rings are ready.
        if (shared_tcm >= ram_base && shared_tcm + 0x40u < ram_base + ram_size) {
            tcm_w64(shared_tcm + 0x30u, scratch_pa);
            tcm_w32(shared_tcm + 0x00u, shared_flags | kSharedFlagHostReady | kSharedFlagDmaIdx);
        }

        rings_up = true;

        // Pre-post RX buffers and create default TX data flowring 0.
        const uint32_t to_post = max_rxbufpost < kNumRxBufs ? max_rxbufpost : kNumRxBufs;
        for (uint32_t i = 0; i < to_post; ++i) post_rx_buf(i);

        // Queue flowring creation control message for TX flowring 0.
        uint8_t* fslot = ring_slot(h2d_ctrl, h2d_ctrl.w_ptr);
        __builtin_memset(fslot, 0, h2d_ctrl.item_size);
        fslot[0] = kMsgTypeFlowCreate;
        abi::wr_le16(fslot + 10u, static_cast<uint16_t>(kRingH2dTxPost));
        abi::wr_le64(fslot + 24u, h2d_txpost.pa);
        abi::wr_le16(fslot + 32u, h2d_txpost.max_items);
        abi::wr_le16(fslot + 34u, h2d_txpost.item_size);
        h2d_ctrl.w_ptr = static_cast<uint16_t>((h2d_ctrl.w_ptr + 1u) % h2d_ctrl.max_items);
        *h2d_w_idx(kRingH2dCtrlSubmit) = abi::cpu_to_le16(h2d_ctrl.w_ptr);

        ring_h2d_doorbell(1u);
        return true;
    }

    // Submit synchronous control IOCTL/IOVAR over H2D control submit + D2H control complete.
    bool send_ioctl(uint32_t cmd, bool set, void* data, uint16_t len) {
        if (!rings_up || len > kCtrlBufSize) return false;
        if (data && len > 0u) __builtin_memcpy(reinterpret_cast<void*>(ctrl_va), data, len);

        const uint16_t tid = ioctl_trans_id++;
        uint8_t* slot = ring_slot(h2d_ctrl, h2d_ctrl.w_ptr);
        __builtin_memset(slot, 0, h2d_ctrl.item_size);
        slot[0] = kMsgTypeIoctlPtrReq;
        abi::wr_le32(slot + 8u, cmd);
        abi::wr_le16(slot + 12u, tid);
        abi::wr_le16(slot + 14u, set ? 2u : 0u);
        abi::wr_le16(slot + 16u, len);
        abi::wr_le16(slot + 18u, len);
        abi::wr_le64(slot + 24u, ctrl_pa);

        h2d_ctrl.w_ptr = static_cast<uint16_t>((h2d_ctrl.w_ptr + 1u) % h2d_ctrl.max_items);
        *h2d_w_idx(kRingH2dCtrlSubmit) = abi::cpu_to_le16(h2d_ctrl.w_ptr);
        ring_h2d_doorbell(1u);

        for (uint32_t t = 0; t < 50u; ++t) {
            nic_dma_rmb();
            const uint16_t fw_w = abi::le16_to_cpu(*d2h_w_idx(kRingD2hCtrlComplete));
            while (d2h_ctrl.r_ptr != fw_w) {
                const uint8_t* cslot = ring_slot(d2h_ctrl, d2h_ctrl.r_ptr);
                const uint8_t mtype = cslot[0];
                const uint16_t ctid = abi::rd_le16(cslot + 12u);
                const int16_t status = static_cast<int16_t>(abi::rd_le16(cslot + 14u));
                d2h_ctrl.r_ptr = static_cast<uint16_t>((d2h_ctrl.r_ptr + 1u) % d2h_ctrl.max_items);
                *d2h_r_idx(kRingD2hCtrlComplete) = abi::cpu_to_le16(d2h_ctrl.r_ptr);
                if (mtype == kMsgTypeIoctlResp && ctid == tid) {
                    if (status == 0 && !set && data && len > 0u) {
                        __builtin_memcpy(data, reinterpret_cast<const void*>(ctrl_va), len);
                    }
                    return status == 0;
                }
            }
            usr::sleep_ms(*ring, 2u);
        }
        return false;
    }

    bool send_iovar_blob(const char* name, const uint8_t* blob, size_t len) {
        if (!rings_up || !blob || len == 0u) return false;
        // Chunked download (1024-byte chunks) matching Broadcom clmload/txcapload format.
        constexpr size_t kChunkMax = 1024u;
        const size_t nlen = usr::cstr_len(name) + 1u;
        uint8_t req[1280]{};
        if (nlen + 12u + kChunkMax > sizeof(req)) return false;

        size_t pos = 0;
        while (pos < len) {
            const size_t chunk = (len - pos > kChunkMax) ? kChunkMax : (len - pos);
            uint16_t dl_flags = 0x0002u; // DL_TYPE_CLM / blob
            if (pos == 0u) dl_flags |= 0x0004u; // DL_BEGIN
            if (pos + chunk == len) dl_flags |= 0x0008u; // DL_END

            __builtin_memcpy(req, name, nlen);
            abi::wr_le16(req + nlen + 0u, dl_flags);
            abi::wr_le16(req + nlen + 2u, 2u); // type
            abi::wr_le32(req + nlen + 4u, static_cast<uint32_t>(chunk));
            abi::wr_le32(req + nlen + 8u, 0u);
            __builtin_memcpy(req + nlen + 12u, blob + pos, chunk);
            if (!send_ioctl(kWlcSetVar, true, req, static_cast<uint16_t>(nlen + 12u + chunk))) return false;
            pos += chunk;
        }
        return true;
    }

    void reclaim_tx() {
        if (!rings_up) return;
        nic_dma_rmb();
        const uint16_t fw_w = abi::le16_to_cpu(*d2h_w_idx(kRingD2hTxComplete));
        while (d2h_txcomp.r_ptr != fw_w) {
            const uint8_t* slot = ring_slot(d2h_txcomp, d2h_txcomp.r_ptr);
            if (slot[0] == kMsgTypeTxStatus) {
                const uint32_t req_id = abi::rd_le32(slot + 8u);
                if (req_id >= 1u && req_id <= kNumTxBufs) tx_in_use[req_id - 1u] = false;
            }
            d2h_txcomp.r_ptr = static_cast<uint16_t>((d2h_txcomp.r_ptr + 1u) % d2h_txcomp.max_items);
            *d2h_r_idx(kRingD2hTxComplete) = abi::cpu_to_le16(d2h_txcomp.r_ptr);
        }
    }

    void load_firmware_and_bring_up() {
        discover_apple_dt_tokens();
        usr::Vec<char> fw, nvram_raw, clm, txcap;
        char fw_name[128]{};

        if (!load_apple_fw_asset(".bin", fw, fw_name, sizeof(fw_name)) ||
            fw.size() < 1024u || fw.size() > ram_size - 4096u) {
            usr::KlogLine(*ring).s("brcmfmac-pcie: ").s(profile->name)
                .s(" detected (add /lib/firmware/brcm/").s(profile->fw_base).s(".bin)");
            return;
        }

        arm_hold_reset();
        // Clear shared-info pointer word at the end of TCM before firmware boots.
        tcm_w32(ram_base + ram_size - 4u, 0u);
        if (!tcm_write_bytes(ram_base, reinterpret_cast<const uint8_t*>(fw.data()), fw.size())) return;

        bool nvram_ok = false;
        if (load_apple_fw_asset(".txt", nvram_raw, nullptr, 0u) && nvram_raw.size() < 65536u) {
            usr::Vec<uint8_t> nv_blob;
            if (sanitize_nvram(nvram_raw, nv_blob) && nv_blob.size() < 65536u) {
                const uint32_t nv_addr = ram_base + ram_size - static_cast<uint32_t>(nv_blob.size());
                nvram_ok = tcm_write_bytes(nv_addr, nv_blob.data(), nv_blob.size());
            }
        }

        const uint32_t rstvec = abi::rd_le32(reinterpret_cast<const uint8_t*>(fw.data()));
        arm_release_reset(rstvec);

        // Wait for firmware to publish its shared-info TCM pointer at top of RAM.
        for (uint32_t t = 0; t < 200u; ++t) {
            const uint32_t ptr = tcm_r32(ram_base + ram_size - 4u);
            if (ptr >= ram_base && ptr < ram_base + ram_size - 64u) {
                shared_tcm = ptr;
                break;
            }
            usr::sleep_ms(*ring, 5u);
        }
        if (!shared_tcm) {
            usr::KlogLine(*ring).s("brcmfmac-pcie: ").s(profile->name).s(" firmware boot timeout");
            return;
        }

        shared_flags  = tcm_r32(shared_tcm + 0x00u);
        ring_info_tcm = tcm_r32(shared_tcm + 0x24u);
        const uint32_t max_rx = tcm_r32(shared_tcm + 0x2Cu);
        if (max_rx >= 8u && max_rx <= kNumRxBufs) max_rxbufpost = max_rx;

        fw_loaded = true;
        if (!init_msgbuf_rings()) {
            usr::KlogLine(*ring).s("brcmfmac-pcie: MsgBuf ring init failed");
            return;
        }

        // Optional CLM (.clmb or .clm_blob) and Apple txcap blobs downloaded via control channel.
        bool clm_ok = false, txcap_ok = false;
        if (load_apple_fw_asset(".clmb", clm, nullptr, 0u) ||
            load_apple_fw_asset(".clm_blob", clm, nullptr, 0u)) {
            clm_ok = send_iovar_blob("clmload", reinterpret_cast<const uint8_t*>(clm.data()), clm.size());
        }
        if (load_apple_fw_asset(".txcap_blob", txcap, nullptr, 0u)) {
            txcap_ok = send_iovar_blob("txcapload", reinterpret_cast<const uint8_t*>(txcap.data()), txcap.size());
        }

        // Query hardware MAC address via cur_etheraddr IOVAR.
        uint8_t mac_req[32]{};
        constexpr char kCurMac[] = "cur_etheraddr";
        __builtin_memcpy(mac_req, kCurMac, sizeof(kCurMac));
        if (send_ioctl(kWlcGetVar, false, mac_req, sizeof(mac_req)) && nic_mac_valid(mac_req)) {
            for (size_t i = 0; i < 6u; ++i) base.mac[i] = mac_req[i];
        }

        (void)send_ioctl(kWlcUp, true, nullptr, 0u);

        usr::KlogLine(*ring).s("brcmfmac-pcie: ").s(profile->name).s(" fw=").s(fw_name)
            .s(nvram_ok ? " nvram" : "").s(clm_ok ? " clm" : "").s(txcap_ok ? " txcap" : "")
            .s(" msgbuf ready");
    }
};

BrcmPcieWifi& pcie_self(NicDev* n) { return *reinterpret_cast<BrcmPcieWifi*>(n); }

void brcm_pcie_tx_frame(NicDev* nic, abi::IoRing&, const uint8_t* frame, size_t len) {
    auto& d = pcie_self(nic);
    if (!d.rings_up || !len || len > 1518u) return;
    d.reclaim_tx();

    uint32_t buf_idx = kNumTxBufs;
    for (uint32_t i = 0; i < kNumTxBufs; ++i) {
        if (!d.tx_in_use[i]) { buf_idx = i; break; }
    }
    if (buf_idx >= kNumTxBufs) return;

    uint8_t* dst = reinterpret_cast<uint8_t*>(d.tx_buf_va + static_cast<uintptr_t>(buf_idx) * kPktBufSize);
    const uint32_t padded = nic_copy_pad_tx(dst, frame, len);
    d.tx_in_use[buf_idx] = true;

    uint8_t* slot = d.ring_slot(d.h2d_txpost, d.h2d_txpost.w_ptr);
    __builtin_memset(slot, 0, d.h2d_txpost.item_size);
    slot[0] = kMsgTypeTxPost;
    abi::wr_le32(slot + 8u, buf_idx + 1u);
    abi::wr_le16(slot + 16u, static_cast<uint16_t>(padded));
    // Copy 14-byte Ethernet header inline at offset 20..33 per Broadcom MsgBuf TX post layout.
    __builtin_memcpy(slot + 20u, dst, 14u);
    abi::wr_le64(slot + 40u, d.tx_buf_pa + static_cast<uint64_t>(buf_idx) * kPktBufSize + 14u);

    d.h2d_txpost.w_ptr = static_cast<uint16_t>((d.h2d_txpost.w_ptr + 1u) % d.h2d_txpost.max_items);
    *d.h2d_w_idx(kRingH2dTxPost) = abi::cpu_to_le16(d.h2d_txpost.w_ptr);
    d.ring_h2d_doorbell(1u);
    ++d.tx_frames;
}

bool brcm_pcie_rx_pending(const NicDev* nic) {
    const auto& d = *reinterpret_cast<const BrcmPcieWifi*>(nic);
    if (!d.rings_up) return false;
    nic_dma_rmb();
    const uint16_t fw_w = abi::le16_to_cpu(*d.d2h_w_idx(kRingD2hRxComplete));
    return d.d2h_rxcomp.r_ptr != fw_w;
}

bool brcm_pcie_rx_pop(NicDev* nic, const volatile uint8_t** frame, uint32_t* len, uint32_t* token) {
    auto& d = pcie_self(nic);
    if (!d.rings_up) return false;
    nic_dma_rmb();
    const uint16_t fw_w = abi::le16_to_cpu(*d.d2h_w_idx(kRingD2hRxComplete));
    while (d.d2h_rxcomp.r_ptr != fw_w) {
        const uint8_t* slot = d.ring_slot(d.d2h_rxcomp, d.d2h_rxcomp.r_ptr);
        const uint8_t mtype = slot[0];
        const uint32_t req_id = abi::rd_le32(slot + 8u);
        const uint16_t data_len = abi::rd_le16(slot + 16u);
        const uint16_t data_off = abi::rd_le16(slot + 18u);
        d.d2h_rxcomp.r_ptr = static_cast<uint16_t>((d.d2h_rxcomp.r_ptr + 1u) % d.d2h_rxcomp.max_items);
        *d.d2h_r_idx(kRingD2hRxComplete) = abi::cpu_to_le16(d.d2h_rxcomp.r_ptr);

        if (mtype == kMsgTypeRxComplete && req_id >= 1u && req_id <= kNumRxBufs) {
            const uint32_t idx = req_id - 1u;
            if (data_len >= 14u && static_cast<uint32_t>(data_off) + data_len <= kPktBufSize) {
                *frame = reinterpret_cast<const volatile uint8_t*>(
                    d.rx_buf_va + static_cast<uintptr_t>(idx) * kPktBufSize + data_off);
                *len = data_len;
                *token = idx;
                ++d.rx_frames;
                return true;
            }
            d.post_rx_buf(idx);
            d.ring_h2d_doorbell(1u);
        }
    }
    return false;
}

void brcm_pcie_rx_repost(NicDev* nic, uint32_t token) {
    auto& d = pcie_self(nic);
    d.post_rx_buf(token);
    d.ring_h2d_doorbell(1u);
}

void brcm_pcie_ack_irq(NicDev* nic) {
    auto& d = pcie_self(nic);
    if (d.pcie_rev >= 64u) {
        const uint32_t st = d.pcie_r32(kPcie64IntStatus);
        if (st) d.pcie_w32(kPcie64IntStatus, st);
    } else {
        const uint32_t st = d.pcie_r32(kPcie2IntStatus);
        if (st) d.pcie_w32(kPcie2IntStatus, st);
    }
}

void brcm_pcie_stop(NicDev* nic, abi::IoRing&) {
    auto& d = pcie_self(nic);
    if (d.rings_up) (void)d.send_ioctl(kWlcDown, true, nullptr, 0u);
    if (d.pcie_rev >= 64u) d.pcie_w32(kPcie64IntMask, 0u);
    else d.pcie_w32(kPcie2IntMask, 0u);
    d.arm_hold_reset();
    d.rings_up = false;
}

bool brcm_pcie_wifi_status(NicDev* nic, WifiStatus* out) {
    auto& d = pcie_self(nic);
    *out = WifiStatus{};
    out->state     = !d.rings_up ? WifiState::kError : d.associated ? WifiState::kConnected : WifiState::kIdle;
    out->error     = d.rings_up ? nullptr : "firmware not loaded";
    out->radio_on  = d.radio_on;
    out->tx_frames = d.tx_frames;
    out->rx_frames = d.rx_frames;
    return true;
}

int32_t brcm_pcie_wifi_set_radio(NicDev* nic, abi::IoRing&, bool on) {
    auto& d = pcie_self(nic);
    d.radio_on = on;
    if (!d.rings_up) return abi::kErrIo;
    return d.send_ioctl(on ? kWlcUp : kWlcDown, true, nullptr, 0u) ? abi::kErrOk : abi::kErrIo;
}

int32_t brcm_pcie_wifi_leave(NicDev* nic, abi::IoRing&) {
    auto& d = pcie_self(nic);
    d.associated = false;
    if (!d.rings_up) return abi::kErrOk;
    return d.send_ioctl(kWlcDisassoc, true, nullptr, 0u) ? abi::kErrOk : abi::kErrIo;
}

constexpr WifiOps kBrcmPcieWifiOps = {
    .scan               = [](NicDev* n, abi::IoRing&) -> int32_t { return pcie_self(n).rings_up ? abi::kErrOk : abi::kErrIo; },
    .bss                = [](NicDev*, uint32_t, WifiBss*) -> bool { return false; },
    .join               = [](NicDev* n, abi::IoRing&, const uint8_t*, size_t, const char*, size_t) -> int32_t {
        return pcie_self(n).rings_up ? abi::kErrNotImpl : abi::kErrIo;
    },
    .join_wep           = nullptr,
    .leave              = brcm_pcie_wifi_leave,
    .set_radio          = brcm_pcie_wifi_set_radio,
    .set_freq           = nullptr,
    .set_auto_reconnect = nullptr,
    .status             = brcm_pcie_wifi_status,
    .tick               = nullptr,
};

} // namespace

bool brcmfmac_pci_claims(uint16_t vendor_id, uint16_t device_id) {
    return vendor_id == abi::kPciVendBroadcom && lookup_pcie_chip(device_id) != nullptr;
}

NicDev* probe_brcmfmac_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const PcieChipProfile* prof = lookup_pcie_chip(pinfo.device);
    if (pinfo.vendor != abi::kPciVendBroadcom || !prof) return nullptr;
    const uintptr_t bar0 = abi::pci_bar_va(pinfo, 0u);
    const uintptr_t bar2 = abi::pci_bar_va(pinfo, 2u);
    if (!bar0 || !bar2 || pinfo.bar[0].map_size < kBar0WinSize) return nullptr;

    NicProbe<BrcmPcieWifi> probe(ring);
    if (!probe.dev) return nullptr;
    BrcmPcieWifi& d = *probe.dev;
    d.ring      = &ring;
    d.bdf       = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    d.bar0      = bar0;
    d.bar0_size = pinfo.bar[0].map_size;
    d.bar2      = bar2;
    d.bar2_size = pinfo.bar[2].map_size;
    d.profile   = prof;

    d.discover_cores();
    usr::pci_dma_on(ring, pinfo);
    (void)usr::pci_clear_no_snoop(ring, d.bdf);

    d.base.name           = "brcmfmac-pcie";
    d.base.rx_ring_size   = kNumRxBufs;
    d.base.wifi           = &kBrcmPcieWifiOps;
    d.base.tx_frame       = brcm_pcie_tx_frame;
    d.base.tx_poll        = [](NicDev* n) { pcie_self(n).reclaim_tx(); };
    d.base.rx_has_pending = brcm_pcie_rx_pending;
    d.base.rx_pop         = brcm_pcie_rx_pop;
    d.base.rx_repost      = brcm_pcie_rx_repost;
    d.base.ack_irq        = brcm_pcie_ack_irq;
    d.base.link_up        = [](NicDev* n) { return pcie_self(n).rings_up && pcie_self(n).associated; };
    d.base.set_promisc    = [](NicDev*, abi::IoRing&, bool) -> int32_t { return abi::kErrOk; };
    d.base.stop           = brcm_pcie_stop;

    nic_set_fallback_mac(d.base.mac, static_cast<uint8_t>(prof->chip_num & 0xFFu));

    if (pinfo.irq && nic_claim_irq(&d.base, ring, pinfo.irq)) {
        if (d.pcie_rev >= 64u) d.pcie_w32(kPcie64IntMask, kPcieIrqFn0Mask);
        else d.pcie_w32(kPcie2IntMask, kPcieIrqFn0Mask);
    }

    d.load_firmware_and_bring_up();
    usr::KlogLine(ring).s("brcmfmac-pcie: ").s(prof->name).s(" chip=0x").x(d.chip_id, 4)
        .s(" rev=").u(d.chip_rev).s(" pcie_rev=").u(d.pcie_rev);
    return probe.done();
}

NicDev* probe_brcmfmac_sdio(abi::IoRing& ring, const abi::PlatformDevInfo& info) {
    if (!info.mmio_va || info.mmio_size < 0x100u) return nullptr;
    NicProbe<BrcmWifi> probe(ring);
    if (!probe.dev) return nullptr;
    BrcmWifi& d = *probe.dev;
    d.sd.regs = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(info.mmio_va));
    d.cur_win = 0xFFFFFFFFu;

    uint32_t ocr = 0;
    if (!d.sd.cmd(5u, 0u, kCmdResp48, &ocr) || ((ocr >> 28) & 7u) == 0u) return nullptr;
    for (uint32_t i = 0; i < 100u; ++i) {
        if (!d.sd.cmd(5u, 0x00300000u, kCmdResp48, &ocr)) return nullptr;
        if (ocr & (1u << 31)) break;
        usr::sleep_ms(ring, 5u);
    }
    if (!(ocr & (1u << 31))) return nullptr;

    uint32_t r0 = 0;
    if (!d.sd.cmd(3u, 0u, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck, &r0)) return nullptr;
    d.rca = r0 & 0xFFFF0000u;
    if (!d.sd.cmd(7u, d.rca, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck)) return nullptr;

    uint16_t vid = 0, pid = 0;
    if (!d.read_cis_ids(&vid, &pid) || vid != kBrcmSdioVid) return nullptr;
    d.chip_id = pid;

    (void)d.cmd52(true, 0u, 0x02u, 0x02u);
    for (uint32_t i = 0; i < 100u; ++i) {
        uint8_t ior = 0;
        if (d.cmd52(false, 0u, 0x03u, 0u, &ior) && (ior & 0x02u)) break;
        usr::sleep_ms(ring, 2u);
    }
    uint32_t cc_id = 0;
    if (d.bp_read32(kChipCommonBase, &cc_id)) d.chip_id = static_cast<uint16_t>(cc_id & 0xFFFFu);

    d.load_firmware(ring);

    d.base.name = "brcmfmac";
    d.base.rx_ring_size = 16u;
    d.base.tx_frame = brcm_sdio_tx_frame;
    d.base.rx_has_pending = brcm_sdio_rx_pending;
    d.base.rx_pop = brcm_sdio_rx_pop;
    d.base.rx_repost = [](NicDev*, uint32_t) {};
    d.base.ack_irq = [](NicDev*) {};
    d.base.link_up = [](NicDev* n) { return sdio_self(n).fw_loaded; };
    d.base.set_promisc = [](NicDev*, abi::IoRing&, bool) -> int32_t { return abi::kErrOk; };
    for (size_t i = 0; i < 6u; ++i) d.base.mac[i] = info.mac[i];
    if (!nic_mac_valid(d.base.mac)) nic_set_fallback_mac(d.base.mac, 0x45u);
    usr::KlogLine(ring).s("brcmfmac: Broadcom SDIO Wi-Fi chip=0x").x(d.chip_id, 4);
    return probe.done();
}

} // namespace net
