// Broadcom Wi-Fi chip behind SDIO function 1: backplane access, cores, clocks and firmware download
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/brcmfmac/sdio_chip.h"

#include "drivers/brcmfmac/firmware.h"

namespace net::brcm {
namespace {

using namespace usr;

constexpr uint16_t kVendorBroadcom = 0x02D0u;

// kSbChipClk, Linux brcmfmac/sdio.c:177-193
constexpr uint8_t kClkForceAlp = 1u << 0, kClkForceHt = 1u << 1, kClkAlpRequest = 1u << 3, kClkHtRequest = 1u << 4;
constexpr uint8_t kClkNoHwRequest = 1u << 5, kClkAlpOn = 1u << 6, kClkHtOn = 1u << 7;

constexpr uint8_t kSleepKso = 1u << 0;            // keep SDIO on, cores from revision 12 on (sdio.c:785)
constexpr uint8_t kDevCtlF2Watermark = 1u << 4, kMesBusyEnable = 1u << 7;
constexpr uint32_t kCardCtrl = 0xF1u;             // CCCR, vendor part: sdio.h:43
constexpr uint8_t kCardCtrlWlanReset = 1u << 1;

// ChipCommon and its PMU, brcm80211/include/chipcommon.h and include/linux/bcma/bcma_driver_chipcommon.h:327
constexpr uint32_t kCcPmuControl = 0x600u, kPmuResReload = 2u << 13;

// SOCRAM, brcmfmac/chip.c:100-170
constexpr uint32_t kRamCoreInfo = 0x00u, kRamBankIndex = 0x10u, kRamBankInfo = 0x40u, kRamBankPda = 0x44u;

// EROM descriptors, chip.c:25-75
constexpr uint32_t kDescTypeMask = 0xFu, kDescComponent = 1u, kDescMasterPort = 3u, kDescAddress = 5u, kDescEnd = 0xFu;
constexpr uint32_t kDescWide = 1u << 3; // one more word follows
constexpr uint32_t kSlaveRegisters = 0u, kSlaveSlaveWrap = 2u, kSlaveMasterWrap = 3u;
constexpr uint32_t kSize4K = 0u, kSize8K = 1u, kSizeDesc = 3u;
constexpr uint32_t kEromWords = 1024u;

constexpr uint32_t kMinFirmware = 1024u, kNvramRoom = 4096u, kMaxNvramText = 32768u;

constexpr SdioChipInfo kChips[] = {
    {.id = 0x4330u, .revisions = 0xFFFFu, .name = "BCM4330", .firmware = "brcmfmac4330-sdio", .ram_base = 0, .ram_size = 0, .cr4_wrap = 0,
     .ram_flag = kSbWordAccess, .f1_block = 64u, .watermark = 0x08u, .busy_words = 0, .idle_clock_off = true, .bank3_remap = false},
    // Its clock stays requested as long as the save and restore of the chip (sdio.c:3445) is not set up.
    {.id = 0x4345u, .revisions = 0xFFFFu, .name = "BCM43455", .firmware = "brcmfmac43455-sdio", .ram_base = 0x198000u, .ram_size = 0xC8000u,
     .cr4_wrap = 0x18102000u, .ram_flag = 0, .f1_block = 0, .watermark = 0x60u, .busy_words = 0x50u, .idle_clock_off = false,
     .bank3_remap = false},
    // Raspberry Pi 3B, Zero W and Zero 2 W; the revisions have firmware of their own (sdio.c:648-650)
    {.id = 43430u, .revisions = 1u << 0, .name = "BCM43430A0", .firmware = "brcmfmac43430a0-sdio", .ram_base = 0, .ram_size = 0,
     .cr4_wrap = 0, .ram_flag = kSbWordAccess, .f1_block = 64u, .watermark = 0x08u, .busy_words = 0, .idle_clock_off = false, .bank3_remap = true},
    {.id = 43430u, .revisions = 1u << 1, .name = "BCM43430", .firmware = "brcmfmac43430-sdio", .ram_base = 0, .ram_size = 0,
     .cr4_wrap = 0, .ram_flag = kSbWordAccess, .f1_block = 64u, .watermark = 0x08u, .busy_words = 0, .idle_clock_off = false, .bank3_remap = true},
    {.id = 43430u, .revisions = 0xFFFCu, .name = "BCM43430B0", .firmware = "brcmfmac43430b0-sdio", .ram_base = 0, .ram_size = 0,
     .cr4_wrap = 0, .ram_flag = kSbWordAccess, .f1_block = 64u, .watermark = 0x08u, .busy_words = 0, .idle_clock_off = false, .bank3_remap = true},
};

} // namespace

const SdioChipInfo* find_sdio_chip(uint16_t id, uint8_t revision) {
    for (const SdioChipInfo& c : kChips)
        if (c.id == id && (c.revisions >> (revision & 15u) & 1u)) return &c;
    return nullptr;
}

void SdioChip::spin_us(uint32_t us) {
    for (const uint64_t end = clock_us(ring_) + us; clock_us(ring_) < end;) {}
}

bool SdioChip::window(uint32_t addr) {
    const uint32_t win = addr & ~kSbOffsetMask;
    if (win == window_) return true;
    window_ = ~0u;
    if (!card_.write8(1, kSbWindowLow, static_cast<uint8_t>((win >> 8) & 0x80u)) ||
        !card_.write8(1, kSbWindowMid, static_cast<uint8_t>(win >> 16)) ||
        !card_.write8(1, kSbWindowHigh, static_cast<uint8_t>(win >> 24)))
        return false;
    window_ = win;
    return true;
}

bool SdioChip::read32(uint32_t addr, uint32_t* val) {
    uint8_t b[4]{};
    if (!window(addr) || !card_.read(1, (addr & kSbOffsetMask) | kSbWordAccess, true, b, 4u)) return false;
    *val = abi::rd_le32(b);
    return true;
}

bool SdioChip::write32(uint32_t addr, uint32_t val) {
    uint8_t b[4];
    abi::wr_le32(b, val);
    return window(addr) && card_.write(1, (addr & kSbOffsetMask) | kSbWordAccess, true, b, 4u);
}

bool SdioChip::write_ram(uint32_t addr, const uint8_t* data, size_t len) {
    while (len) {
        const uint32_t off = addr & kSbOffsetMask, room = kSbOffsetMask + 1u - off;
        const uint32_t n = len < room ? static_cast<uint32_t>(len) : room;
        if (!window(addr) || !card_.write(1, off | info_->ram_flag, true, data, n)) return false;
        addr += n;
        data += n;
        len -= n;
    }
    return true;
}

bool SdioChip::start(bool again) {
    window_ = ~0u;
    clock_on_ = false;
    if (!card_.start(ring_, again)) return fail("no SDIO card");
    uint16_t vendor = 0, device = 0;
    if (!card_.read_ids(&vendor, &device) || vendor != kVendorBroadcom) return fail("not a Broadcom card");
    if (!card_.enable(ring_, 1u << 1, 1u, 100u, 2u)) return fail("function 1 does not get ready");
    uint32_t id = 0;
    if (!read32(kChipCommonBase, &id)) return fail("no backplane access");
    id_ = static_cast<uint16_t>(id);
    rev_ = static_cast<uint8_t>(id >> 16 & 0xFu);
    info_ = find_sdio_chip(id_, rev_);
    if (!info_) return fail("unknown chip");
    if (info_->f1_block && !card_.set_block_size(1u, info_->f1_block)) return fail("block size of function 1");
    return true;
}

bool SdioChip::wait_clock(uint8_t mask, uint32_t tries) {
    for (uint32_t i = 0; i < tries; ++i) {
        uint8_t clk = 0;
        if (card_.read8(1, kSbChipClk, &clk) && (clk & mask) == mask) return true;
        if (i >= 16u || !info_->idle_clock_off) sleep_ms(ring_, 1u);
    }
    return false;
}

bool SdioChip::clock(bool on) {
    if (on == clock_on_ || (!on && !info_->idle_clock_off)) return true;
    if (!card_.write8(1, kSbChipClk, on ? kClkHtRequest : 0u)) return false;
    clock_on_ = on;
    if (on && !wait_clock(kClkAlpOn | kClkHtOn, 1000u)) {
        clock_on_ = false;
        return fail("no HT clock");
    }
    return true;
}

// The PLL stays off until the chip runs on its crystal, brcmf_sdio_buscoreprep (sdio.c:3847).
bool SdioChip::prepare() {
    constexpr uint8_t first = kClkNoHwRequest | kClkAlpRequest;
    uint8_t clk = 0;
    if (!card_.write8(1, kSbChipClk, first) || !card_.read8(1, kSbChipClk, &clk) || (clk & ~(kClkAlpOn | kClkHtOn)) != first)
        return fail("clock register does not hold its value");
    for (uint32_t i = 0; !(clk & (kClkAlpOn | kClkHtOn)); ++i) {
        if (i == 1000u) return fail("no ALP clock");
        sleep_ms(ring_, 1u);
        if (!card_.read8(1, kSbChipClk, &clk)) return fail("clock register");
    }
    if (!card_.write8(1, kSbChipClk, kClkNoHwRequest | kClkForceAlp)) return fail("clock register");
    spin_us(65u);
    return card_.write8(1, kSbPullUp, 0u) || fail("pull-ups");
}

const SdioChip::Core* SdioChip::core(uint16_t id) const {
    for (const Core& c : cores_)
        if (c.id == id) return &c;
    return nullptr;
}

// Enumeration ROM: two component words, then ports and addresses up to the next component.
bool SdioChip::scan_cores() {
    cores_.clear();
    uint32_t at = 0;
    if (!read32(kChipCommonBase + kChipCommonEromPtr, &at) || !at || at == ~0u) return fail("no EROM");
    bool ok = true;
    const auto next = [&] {
        uint32_t v = kDescEnd;
        ok = ok && read32(at, &v);
        at += 4u;
        return ok ? v : kDescEnd;
    };
    Core cur{};
    bool open = false, master = false;
    for (uint32_t words = 0; ok && words < kEromWords; ++words) {
        const uint32_t v = next();
        const uint32_t type = (v & kDescTypeMask & ~kDescWide) == kDescAddress ? kDescAddress : v & kDescTypeMask;
        if (type == kDescComponent || type == kDescEnd) {
            if (open && !cores_.push(cur)) return fail("out of memory");
            open = false;
            if (type == kDescEnd) break;
            const uint32_t b = next();
            if ((b & kDescTypeMask) != kDescComponent) return fail("damaged EROM");
            cur = Core{static_cast<uint16_t>(v >> 8 & 0xFFFu), static_cast<uint8_t>(b >> 24), 0, 0};
            const bool wrapped = (b >> 14 & 0x1Fu) || (b >> 19 & 0x1Fu);
            open = wrapped || cur.id == kCorePmu || cur.id == kCoreGci;
            master = false;
        } else if (type == kDescMasterPort) {
            master = true;
        } else if (type == kDescAddress) {
            if (v & kDescWide) (void)next();
            const uint32_t size = v >> 4 & 3u, kind = v >> 6 & 3u;
            if (size == kSizeDesc && (next() & kDescWide)) (void)next();
            if (size != kSize4K && size != kSize8K) continue;
            if (!cur.base && kind == kSlaveRegisters) cur.base = v & 0xFFFFF000u;
            if (!cur.wrap && kind == (master ? kSlaveMasterWrap : kSlaveSlaveWrap)) cur.wrap = v & 0xFFFFF000u;
        }
    }
    const Core* sd = core(kCoreSdio);
    if (!ok || !sd || !sd->base) return fail("no SDIO core in the EROM");
    sdio_base_ = sd->base;
    sdio_rev_ = sd->rev;
    return true;
}

// chip.c:350-382
bool SdioChip::disable_core(const Core& c, uint32_t prereset, uint32_t reset) {
    uint32_t v = 0;
    if (!read32(c.wrap + kAiResetCtrl, &v)) return false;
    if (!(v & kAircReset)) {
        if (!write32(c.wrap + kAiIoCtrl, prereset | kSicfFgc | kSicfClockEn) || !read32(c.wrap + kAiIoCtrl, &v) ||
            !write32(c.wrap + kAiResetCtrl, kAircReset))
            return false;
        spin_us(20u);
        for (uint32_t i = 0; i < 30u; ++i) {
            if (!read32(c.wrap + kAiResetCtrl, &v)) return false;
            if (v == kAircReset) break;
            spin_us(10u);
        }
    }
    return write32(c.wrap + kAiIoCtrl, reset | kSicfFgc | kSicfClockEn) && read32(c.wrap + kAiIoCtrl, &v);
}

// chip.c:434-493
bool SdioChip::reset_core(const Core& c, uint32_t prereset, uint32_t reset, uint32_t postreset) {
    if (!disable_core(c, prereset, reset)) return false;
    uint32_t v = 0;
    for (uint32_t i = 0;; ++i) {
        if (!read32(c.wrap + kAiResetCtrl, &v)) return false;
        if (!(v & kAircReset)) break;
        if (i > 50u || !write32(c.wrap + kAiResetCtrl, 0u)) return false;
        spin_us(60u);
    }
    return write32(c.wrap + kAiIoCtrl, postreset | kSicfClockEn) && read32(c.wrap + kAiIoCtrl, &v);
}

// chip.c:593-636
bool SdioChip::socram_size(const Core& ram, uint32_t* bytes) {
    uint32_t info = 0, size = 0;
    if (!read32(ram.base + kRamCoreInfo, &info)) return false;
    uint32_t banks = info >> 4 & 0xFu;
    if (ram.rev <= 7u || ram.rev == 12u) {
        const uint32_t bank = info & 0xFu, last = info >> 20 & 0xFu;
        if (last && banks) --banks;
        size = banks << (bank + 14u);
        if (last) size += 1u << (last - 1u + 14u);
    } else {
        if (ram.rev >= 23u) banks |= info >> 4 & 0x10u;
        for (uint32_t i = 0; i < banks; ++i) {
            uint32_t v = 0;
            if (!write32(ram.base + kRamBankIndex, i) || !read32(ram.base + kRamBankInfo, &v)) return false;
            size += ((v & 0x7Fu) + 1u) * 8192u;
        }
    }
    *bytes = size;
    return size > kNvramRoom;
}

// Stops the processor and leaves its memory accessible.
bool SdioChip::halt() {
    if (info_->cr4_wrap) {
        ram_base_ = info_->ram_base;
        ram_size_ = info_->ram_size;
        const uint32_t wrap = info_->cr4_wrap;
        return (write32(wrap + kAiIoCtrl, kSicfCpuHalt | kSicfFgc | kSicfClockEn) && write32(wrap + kAiResetCtrl, kAircReset) &&
                write32(wrap + kAiResetCtrl, 0u) && write32(wrap + kAiIoCtrl, kSicfCpuHalt | kSicfClockEn)) || fail("cannot stop the Cortex-R4");
    }
    // brcmf_chip_cm3_set_passive, chip.c:1281; the PHY of the 802.11 core gets its reset and clock bits
    const Core *cpu = core(kCoreArmCm3), *mac = core(kCore80211), *ram = core(kCoreSocRam);
    if (!cpu || !mac || !ram || !cpu->wrap || !mac->wrap || !ram->wrap || !ram->base) return fail("no Cortex-M3, 802.11 or SOCRAM core");
    if (!disable_core(*cpu, 0, 0) || !reset_core(*mac, 0xCu, 0x4u, 0x4u) || !reset_core(*ram, 0, 0, 0)) return fail("cannot stop the Cortex-M3");
    if (info_->bank3_remap && (!write32(ram->base + kRamBankIndex, 3u) || !write32(ram->base + kRamBankPda, 0u))) return fail("bank 3 of the SOCRAM");
    ram_base_ = 0;
    return socram_size(*ram, &ram_size_) || fail("size of the memory");
}

bool SdioChip::run(uint32_t first_word) {
    if (info_->cr4_wrap) {
        return write32(0u, first_word) && write32(info_->cr4_wrap + kAiIoCtrl, kSicfClockEn) && write32(info_->cr4_wrap + kAiResetCtrl, 0u);
    }
    const Core* cpu = core(kCoreArmCm3); // starts from address 0
    return sd_write(kSdIntStatus, ~0u) && reset_core(*cpu, 0, 0, 0);
}

// brcmf_sdio_firmware_callback, sdio.c:4210
bool SdioChip::enable_frames() {
    if (!clock(true)) return false;
    uint8_t clk = 0;
    if (!card_.read8(1, kSbChipClk, &clk) || !card_.write8(1, kSbChipClk, clk | kClkForceHt)) return fail("clock register");
    if (!sd_write(kSdToSbMailboxData, kSdpcmVersion << 16) || !card_.set_block_size(2u, 512u)) return fail("function 2 setup");
    if (!card_.enable(ring_, 1u << 1 | 1u << 2, 2u, 600u, 5u)) return fail("the firmware does not start");
    bool ok = sd_write(kSdHostIntMask, kHostIntMask) && card_.write8(1, kSbWatermark, info_->watermark);
    if (info_->busy_words) {
        uint8_t ctl = 0;
        ok = ok && card_.read8(1, kSbDeviceCtl, &ctl) && card_.write8(1, kSbDeviceCtl, ctl | kDevCtlF2Watermark) &&
             card_.write8(1, kSbMesBusyCtrl, info_->busy_words | kMesBusyEnable);
    }
    ok = ok && card_.write8(1, kSbChipClk, clk) && card_.write8(0, sdio::kIntEnable, 1u << 0 | 1u << 1 | 1u << 2);
    return ok || fail("function 2 setup");
}

bool SdioChip::find_file(const char* board, const char* ext, Vec<char>& out) {
    Vec<char> name;
    const auto look = [&](const char* b) {
        name.clear();
        return name.append(info_->firmware, cstr_len(info_->firmware)) && (!b || (name.push('.') && name.append(b, cstr_len(b)))) &&
               name.append(ext, cstr_len(ext) + 1u) && read_fw_file(ring_, name.data(), out);
    };
    return (board && board[0] && look(board)) || look(nullptr);
}

FirmwareResult SdioChip::load(const char* board) {
    error_ = nullptr;
    clock_on_ = false;
    fw_bytes_ = 0;
    Vec<char> fw, text;
    if (!find_file(board, ".bin", fw)) return FirmwareResult::kNoFile;
    if (fw.size() < kMinFirmware) return fail("the firmware file is too short"), FirmwareResult::kFailed;

    const bool cm3 = !info_->cr4_wrap;
    if (cm3) {
        if (!prepare()) return FirmwareResult::kFailed;
    } else {
        (void)card_.write8(1, kSbChipClk, kClkHtRequest);
        (void)wait_clock(kClkHtOn, 50u);
    }
    if (!scan_cores()) return FirmwareResult::kFailed;
    if (sdio_rev_ >= 12u) {
        uint8_t sleep = 0;
        if (card_.read8(1, kSbSleepCsr, &sleep) && !(sleep & kSleepKso)) (void)card_.write8(1, kSbSleepCsr, sleep | kSleepKso);
    }
    if (!halt()) return FirmwareResult::kFailed;
    if (cm3) {
        // A card reset resets the backplane and reloads the PMU, too (sdio.c:4051-4072). The strength of the pads stays as
        // it is: sdio.c:3834 addresses its register, but reads and writes the address instead of the data register.
        uint8_t ctl = 0;
        uint32_t v = 0;
        const bool ok = card_.read8(0, kCardCtrl, &ctl) && card_.write8(0, kCardCtrl, ctl | kCardCtrlWlanReset) &&
                        read32(kChipCommonBase + kCcPmuControl, &v) && write32(kChipCommonBase + kCcPmuControl, v | kPmuResReload) &&
                        card_.write8(1, kSbChipClk, kClkAlpRequest) && wait_clock(kClkAlpOn, 1000u);
        if (!ok) return fail("chip setup"), FirmwareResult::kFailed;
    }
    if (fw.size() > ram_size_ - kNvramRoom) return fail("the firmware does not fit"), FirmwareResult::kFailed;
    const auto* image = reinterpret_cast<const uint8_t*>(fw.data());
    if (!write_ram(ram_base_, image, fw.size())) return fail("firmware download"), FirmwareResult::kFailed;

    have_nvram_ = false;
    Vec<uint8_t> nvram;
    if (find_file(board, ".txt", text) && text.size() < kMaxNvramText && sanitize_nvram(text, nvram) && nvram.size() < ram_size_ - fw.size()) {
        const uint32_t end = ram_base_ + ram_size_;
        have_nvram_ = write_ram(end - static_cast<uint32_t>(nvram.size()), nvram.data(), nvram.size());
        uint32_t token = 0;
        if (!have_nvram_ || !read32(end - 4u, &token) || token != abi::rd_le32(nvram.data() + nvram.size() - 4u))
            return fail("the memory does not hold what was written"), FirmwareResult::kFailed;
    }
    if (!run(abi::rd_le32(image))) return fail("cannot start the processor"), FirmwareResult::kFailed;
    if (cm3 && !card_.write8(1, kSbChipClk, 0u)) return fail("clock register"), FirmwareResult::kFailed;
    if (!enable_frames()) return FirmwareResult::kFailed;
    fw_bytes_ = static_cast<uint32_t>(fw.size());
    return FirmwareResult::kRunning;
}

} // namespace net::brcm
