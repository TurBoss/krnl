// I2C/SMBus hardware-monitoring chips and SPD detection (read-only probing), hwmon provider
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/i2c.h"
#include "../../gpu/core/vec.h"
#include "../../hwmon/core/hwmon.h"

namespace i2c {

enum class SensorKind : uint8_t { kLm75, kTmp75, kJc42, kTmp421, kEmc14xx, kSpd5118 };

// One detected chip; dev is what gets registered with the hwmon registry (dev.priv = this).
struct Sensor {
    hwmon::Device dev;
    Adapter*   ad = nullptr;
    uint16_t   addr = 0;
    SensorKind kind = SensorKind::kLm75;
    uint8_t    channels = 1;
    bool       signed11 = false; // EMC1428 family: sign-extended readings
};

// Decoded memory-module SPD (DDR3/DDR4 EEPROM or DDR5 SPD5118 hub NVM).
struct Dimm {
    uint32_t adapter = 0;
    uint16_t addr = 0;
    uint8_t  type = 0;       // SPD byte 2
    uint32_t size_mib = 0;
    uint32_t mts = 0;        // data rate
    bool     ecc = false;
    bool     crc_ok = false;
    char     module[12]{};   // UDIMM, RDIMM, SO-DIMM, ...
    char     part[32]{};
    uint16_t jedec_mfr = 0;  // continuation bank << 8 | code, 0 if unknown
};

// Probes the adapter with reads only (Linux *_detect logic); sensors are heap objects.
void sensors_detect(Adapter& ad, uint32_t index, gpu::Vec<Sensor*>& sensors, gpu::Vec<Dimm>& dimms);

// hwmon::DeviceOps of all I2C chips.
extern const hwmon::DeviceOps kSensorOps;

const char* spd_type_name(uint8_t type);

// SPD decoder (spd.cc); bytes holds the EEPROM image read so far.
bool spd_decode(const uint8_t* bytes, size_t len, Dimm& d);

} // namespace i2c
