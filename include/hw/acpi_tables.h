// ACPI tables a machine describes itself with
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

struct [[gnu::packed]] AcpiRsdp {
    char signature[8]; // "RSD PTR "
    uint8_t checksum;  // of the first 20 bytes
    char oem[6];
    uint8_t revision;
    uint32_t rsdt;
    uint32_t length;
    uint64_t xsdt;
    uint8_t checksum_all;
    uint8_t reserved[3];
};

struct [[gnu::packed]] AcpiHeader {
    char signature[4];
    uint32_t length;
    uint8_t revision, checksum;
    char oem[6], oem_table[8];
    uint32_t oem_revision;
    char creator[4];
    uint32_t creator_revision;
};

struct [[gnu::packed]] AcpiAddress {
    uint8_t space, bits, offset, access; // space: 0 memory, 1 I/O ports
    uint64_t address;
};

struct [[gnu::packed]] AcpiFadt {
    AcpiHeader h; // "FACP"
    uint32_t firmware_ctrl, dsdt;
    uint8_t reserved0, profile;
    uint16_t sci_int;
    uint32_t smi_cmd;
    uint8_t acpi_enable, acpi_disable, s4bios_req, pstate_cnt;
    uint32_t pm1a_evt, pm1b_evt, pm1a_cnt, pm1b_cnt, pm2_cnt, pm_tmr, gpe0, gpe1;
    uint8_t pm1_evt_len, pm1_cnt_len, pm2_cnt_len, pm_tmr_len, gpe0_len, gpe1_len, gpe1_base, cst_cnt;
    uint16_t p_lvl2_lat, p_lvl3_lat, flush_size, flush_stride;
    uint8_t duty_offset, duty_width, day_alarm, month_alarm, century;
    uint16_t boot_flags; // kFadtBoot*
    uint8_t reserved1;
    uint32_t flags; // kFadt*
    AcpiAddress reset_reg;
    uint8_t reset_value;
    uint16_t arm_boot_flags;
    uint8_t minor;
    uint64_t x_firmware_ctrl, x_dsdt;
    AcpiAddress x_pm1a_evt, x_pm1b_evt, x_pm1a_cnt, x_pm1b_cnt, x_pm2_cnt, x_pm_tmr, x_gpe0, x_gpe1;
};
static_assert(sizeof(AcpiFadt) == 244);

inline constexpr uint16_t kFadtBootLegacy = 1u << 0, kFadtBoot8042 = 1u << 1;
inline constexpr uint32_t kFadtWbinvd = 1u << 0, kFadtPowerButtonNone = 1u << 4, kFadtSleepButtonNone = 1u << 5, kFadtTimer32 = 1u << 8, kFadtResetReg = 1u << 10;

struct [[gnu::packed]] AcpiFacs {
    char signature[4]; // "FACS"
    uint32_t length, hardware_signature, waking_vector, global_lock, flags;
    uint64_t x_waking_vector;
    uint8_t version, reserved[31];
};
static_assert(sizeof(AcpiFacs) == 64);

// "APIC", then its entries of a type and length each
struct [[gnu::packed]] AcpiMadt {
    AcpiHeader h;
    uint32_t lapic;
    uint32_t flags; // 1: the PC has 8259A too
};
struct [[gnu::packed]] MadtLapic {
    uint8_t type, length, processor, apic_id;
    uint32_t flags; // 1: enabled
    static constexpr uint8_t kType = 0;
};
struct [[gnu::packed]] MadtIoApic {
    uint8_t type, length, id, reserved;
    uint32_t address, first_gsi;
    static constexpr uint8_t kType = 1;
};
struct [[gnu::packed]] MadtOverride {
    uint8_t type, length, bus, irq;
    uint32_t gsi;
    uint16_t flags; // kMadt*
    static constexpr uint8_t kType = 2;
};
struct [[gnu::packed]] MadtLapicNmi {
    uint8_t type, length, processor;
    uint16_t flags;
    uint8_t lint;
    static constexpr uint8_t kType = 4;
};
inline constexpr uint16_t kMadtActiveHigh = 1, kMadtActiveLow = 3, kMadtEdge = 1u << 2, kMadtLevel = 3u << 2;

// Fixed hardware
inline constexpr uint32_t kAcpiTimerHz = 3579545;
inline constexpr uint16_t kAcpiCntSciEnable = 1u << 0, kAcpiCntSleep = 1u << 13;

} // namespace hw
