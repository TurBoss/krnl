// AMD k10temp decode logic: Tctl/Tdie/Tccd and HTC limits (Linux k10temp.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "cpu/cpu_model.h"

namespace hwmon::k10temp {

// Northbridge function 3 / function 2 registers.
inline constexpr uint16_t kRegHtc         = 0x64;  // F3x64 hardware thermal control
inline constexpr uint16_t kRegReportedTemp = 0xA4; // F3xA4 reported temperature control
inline constexpr uint16_t kRegNbCaps      = 0xE8;  // F3xE8 northbridge capabilities
inline constexpr uint16_t kRegDct0CfgHigh = 0x94;  // F2x94 DRAM controller configuration high
// Fam15h M60h/M70h D0F0xBC indirect copies of F3x64 / F3xA4.
inline constexpr uint32_t kNbF0Htc        = 0xD8200C64u;
inline constexpr uint32_t kNbF0ReportedTemp = 0xD8200CA4u;
// Zen SMN thermal block.
inline constexpr uint32_t kSmnReportedTemp = 0x00059800u;

inline constexpr uint32_t kCurTempRangeSel = 1u << 19;
inline constexpr uint32_t kCurTempTjSel    = 3u << 16;
inline constexpr uint32_t kCcdTempValid    = 1u << 11;
inline constexpr uint32_t kHtcEnable       = 1u << 0;
inline constexpr uint32_t kNbCapHtc        = 1u << 10;
inline constexpr uint32_t kMaxCcds         = 12;

enum class Path : uint8_t { kPciF3, kNbF0, kSmn };

struct Config {
    Path     path = Path::kPciF3;
    bool     is_zen = false;
    bool     has_htc = false;       // read_htcreg exists (pre-Zen)
    bool     disp_negative = false; // AMD 3255: report temperatures below 0
    bool     show_tdie = false;     // Tctl offset table matched
    int32_t  temp_offset = 0;       // Tdie = Tctl - temp_offset (mC)
    uint32_t temp_adjust_mask = 0;  // Zen: range select bit means Tctl - 49 C
    uint32_t ccd_offset = 0;        // SMN offset of Tccd1 from kSmnReportedTemp, 0 = none
    uint32_t ccd_limit = 0;         // CCD registers to probe
};

// k10temp_probe() model selection.
Config configure(const cpu::CpuModel& m);

// has_erratum_319(): Fam10h socket F/AM2+ sensors are unreliable; dram_cfg_high is F2x94.
bool has_erratum_319(const cpu::CpuModel& m, uint32_t dram_cfg_high);

// get_raw_temp(): CurTmp [31:21] in 0.125 C, minus 49 C for range select or Tj select 11b.
inline int32_t raw_temp(uint32_t reg, uint32_t adjust_mask) {
    int32_t t = static_cast<int32_t>(reg >> 21) * 125;
    if ((reg & adjust_mask) != 0 || (reg & kCurTempTjSel) == kCurTempTjSel) t -= 49000;
    return t;
}

inline int32_t tctl(const Config& c, uint32_t reg) {
    const int32_t t = raw_temp(reg, c.temp_adjust_mask);
    return (t < 0 && !c.disp_negative) ? 0 : t;
}

inline int32_t tdie(const Config& c, uint32_t reg) {
    const int32_t t = raw_temp(reg, c.temp_adjust_mask) - c.temp_offset;
    return (t < 0 && !c.disp_negative) ? 0 : t;
}

// Tccd: [10:0] in 0.125 C - 49 C, valid [11]; an all-ones read is a bus error (amd_smn_read()).
inline bool ccd_valid(uint32_t reg) { return reg != 0xFFFFFFFFu && (reg & kCcdTempValid) != 0; }
inline int32_t ccd_temp(uint32_t reg) { return static_cast<int32_t>(reg & 0x7FFu) * 125 - 49000; }

// HTC limits from F3x64: crit = HtcTmpLmt [22:16] * 0.5 C + 52 C, hysteresis [27:24].
inline bool crit_visible(const Config& c, uint32_t nb_caps, uint32_t htc) {
    return c.has_htc && (nb_caps & kNbCapHtc) != 0 && (htc & kHtcEnable) != 0;
}
inline int32_t crit(uint32_t htc) { return static_cast<int32_t>((htc >> 16) & 0x7Fu) * 500 + 52000; }
inline int32_t crit_hyst(uint32_t htc) {
    return (static_cast<int32_t>((htc >> 16) & 0x7Fu) - static_cast<int32_t>((htc >> 24) & 0xFu)) * 500 + 52000;
}
inline constexpr int32_t kMaxTemp = 70000; // temp1_max on pre-Zen

// PCI ID match for devmgr and the driver.
bool match_pci(uint16_t vendor, uint16_t device);

} // namespace hwmon::k10temp
