// Bus-neutral hardware-monitoring provider interface and the /dev/hwmon text format
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hwmon {

// Every provider process serves one text node /dev/hwmon/<source> (e.g. i2c, intel-temp);
// the sensors command lists that directory and reads all of them.
inline constexpr char kNodeDir[] = "/dev/hwmon";

// Channel types and base units as in Linux hwmon sysfs.
enum class Type : uint8_t { kTemp, kIn, kCurr, kPower, kEnergy, kFan, kHumidity, kCount };

struct TypeDesc {
    const char* name;     // channel prefix and type= value
    const char* unit;     // unit of the integer value= field
    uint32_t    scale;    // value units per display unit
    const char* display;  // display unit
};

inline constexpr TypeDesc kTypes[] = {
    {"temp", "mC", 1000, "C"},          {"in", "mV", 1000, "V"},     {"curr", "mA", 1000, "A"},
    {"power", "uW", 1000000, "W"},      {"energy", "uJ", 1000000, "J"}, {"fan", "rpm", 1, "RPM"},
    {"humidity", "m%", 1000, "%RH"},
};
static_assert(sizeof(kTypes) / sizeof(kTypes[0]) == static_cast<size_t>(Type::kCount));

inline constexpr uint32_t kNoAddr = ~0u;

// Read result: kOk with a value, kFault for a channel reporting a hardware fault (open diode),
// negative values are abi::ErrCode-style errors (bus timeout, NAK, ...).
enum ReadStatus : int32_t { kOk = 0, kFault = 1 };

struct ChannelInfo {
    Type    type = Type::kTemp;
    uint8_t index = 1;      // 1-based per type: temp1, temp2, in0 uses 0
    char    label[24]{};    // optional description, e.g. "local", "Package id 0", "Core 2"
};

struct Device;

// A sensor source: one chip, CPU package, or other monitor; implemented by any bus driver.
struct DeviceOps {
    uint32_t (*channels)(Device& d);
    bool     (*info)(Device& d, uint32_t ch, ChannelInfo* out);
    int32_t  (*read)(Device& d, uint32_t ch, int64_t* value);
};

struct Device {
    const DeviceOps* ops = nullptr;
    void*    priv = nullptr;
    char     chip[24]{};        // driver/chip name: "tmp421", "jc42", "intel-temp", "amd-temp"
    char     bus[24]{};         // "i2c-0", "cpu", "pci-00:18.3"
    uint32_t addr = kNoAddr;    // bus address (7-bit I2C address, core or node id)
    Device*  next = nullptr;    // registry link, owned by Registry
};

// Intrusive provider list: sources register their Device objects, no fixed capacity.
struct Registry {
    Device* head = nullptr;
    Device* tail = nullptr;

    void   add(Device& d);
    void   remove(Device& d);
    void   clear() { head = tail = nullptr; }
    size_t size() const;
};

void set_name(char* dst, size_t cap, const char* src);

using Sink = void (*)(void* ctx, const char* s, size_t n);

// One line per channel, space separated key=value fields:
//   chip=tmp421 bus=i2c-0 addr=0x4c ch=temp2 type=temp value=31500 unit=mC label=remote1
//   ... value=fault   or   ... error=-110
// label= is last and may contain spaces; addr= is omitted for kNoAddr.
void format(const Registry& r, Sink sink, void* ctx);
void format_device(Device& d, Sink sink, void* ctx);

// Serves a read of the text snapshot at off into dst (cap = request length). A short slice is
// NUL-terminated: the kernel completes a 0-byte SHM read reply as a full one, readers stop at NUL.
size_t read_slice(const char* text, size_t len, uint64_t off, char* dst, size_t cap);

// Parsed line for consumers such as the sensors command.
struct Reading {
    char     chip[24]{};
    char     bus[24]{};
    char     ch[16]{};
    char     label[24]{};
    uint32_t addr = kNoAddr;
    Type     type = Type::kTemp;
    bool     fault = false;
    int32_t  error = 0;
    int64_t  value = 0;
};

bool parse_line(const char* s, size_t n, Reading* out);

// "+31.500" style rendering of value in display units; returns characters written.
size_t format_value(Type t, int64_t value, char* out, size_t cap);

} // namespace hwmon
