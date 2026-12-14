// I2C temperature sensor chips as hwmon provider: LM75/TMP75, JC-42.4, TMP42x, EMC14xx, SPD5118
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "sensors/sensors.h"
#include "sensors/jc42_ids.h"

namespace i2c {
namespace {

void copy_name(char* dst, size_t cap, const char* src) {
    size_t i = 0;
    for (; src[i] && i + 1 < cap; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

int32_t rb(Adapter& ad, uint16_t a, uint8_t reg) { return smbus_read_byte_data(ad, a, reg); }
int32_t rw_be(Adapter& ad, uint16_t a, uint8_t reg) { return smbus_read_word_swapped(ad, a, reg); }

// Linux lm75_detect(): National LM75/LM75A only, by unused bits, register mirroring and cycling.
const char* lm75_detect(Adapter& ad, uint16_t a) {
    constexpr int32_t kLm75aId = 0xA1;
    const int32_t conf = rb(ad, a, 1);
    if (conf < 0 || (conf & 0xE0)) return nullptr;
    int32_t hyst, os;
    const bool lm75a = rb(ad, a, 7) == kLm75aId;
    if (lm75a) {
        if (rb(ad, a, 4) != 0xFF || rb(ad, a, 5) != 0xFF || rb(ad, a, 6) != 0xFF) return nullptr;
        hyst = rb(ad, a, 2);
        os = rb(ad, a, 3);
    } else {
        hyst = rb(ad, a, 2);
        for (uint8_t r = 4; r <= 7; ++r) if (rb(ad, a, r) != hyst) return nullptr;
        os = rb(ad, a, 3);
        for (uint8_t r = 4; r <= 7; ++r) if (rb(ad, a, r) != os) return nullptr;
    }
    if (hyst < 0 || os < 0 || (hyst == 0 && os == 0)) return nullptr;
    for (uint32_t i = 8; i <= 248; i += 40) {
        if (rb(ad, a, static_cast<uint8_t>(i + 1)) != conf || rb(ad, a, static_cast<uint8_t>(i + 2)) != hyst ||
            rb(ad, a, static_cast<uint8_t>(i + 3)) != os) {
            return nullptr;
        }
        if (lm75a && rb(ad, a, static_cast<uint8_t>(i + 7)) != kLm75aId) return nullptr;
    }
    return lm75a ? "lm75a" : "lm75";
}

bool sane_tmp_word(int32_t w) {
    const int16_t v = static_cast<int16_t>(w);
    return (w & 0x0F) == 0 && v >= -55 * 256 && v <= 127 * 256 + 255;
}

// TI TMP75/TMP105/TMP175 have no ID register (Linux does not auto-detect them). Weaker heuristic:
// 2-bit pointer (registers mirror every 4), 12-bit left-aligned words, T_LOW < T_HIGH, >= -55 C.
const char* tmp75_detect(Adapter& ad, uint16_t a) {
    const int32_t conf = rb(ad, a, 1);
    const int32_t temp = rw_be(ad, a, 0), tlow = rw_be(ad, a, 2), thigh = rw_be(ad, a, 3);
    if (conf < 0 || temp < 0 || tlow < 0 || thigh < 0) return nullptr;
    if (!sane_tmp_word(temp) || !sane_tmp_word(tlow) || !sane_tmp_word(thigh)) return nullptr;
    if (static_cast<int16_t>(tlow) >= static_cast<int16_t>(thigh)) return nullptr;
    if (rw_be(ad, a, 6) != tlow || rw_be(ad, a, 7) != thigh || rb(ad, a, 5) != conf) return nullptr;
    return "tmp75";
}

// Linux jc42_detect(): capability/config reserved bits and the generated manufacturer table.
const char* jc42_detect(Adapter& ad, uint16_t a) {
    const int32_t cap = rw_be(ad, a, 0), config = rw_be(ad, a, 1), manid = rw_be(ad, a, 6), devid = rw_be(ad, a, 7);
    if (cap < 0 || config < 0 || manid < 0 || devid < 0) return nullptr;
    if ((cap & 0xFF00) || (config & 0xF820)) return nullptr;
    if ((devid & 0xFF00) == 0x2200 && (cap & 0x0062) != 0x0062) return nullptr;
    for (const jc42::Chip& c : jc42::kChips) {
        if (manid == c.manid && (devid & c.mask) == c.devid) return c.name;
    }
    return nullptr;
}

// Linux tmp421_detect(); returns the channel count (0 if not a TMP42x/44x).
uint8_t tmp421_detect(Adapter& ad, uint16_t a, const char** name) {
    if (rb(ad, a, 0xFE) != 0x55) return 0;
    const int32_t rate = rb(ad, a, 0x0B), status = rb(ad, a, 0x08);
    if (rate < 0 || (rate & 0xF8) || status < 0 || (status & 0x7F)) return 0;
    switch (rb(ad, a, 0xFF)) {
    case 0x21: *name = "tmp421"; return 2;
    case 0x22: if (a == 0x2a) return 0; *name = "tmp422"; return 3;
    case 0x23: if (a != 0x4c && a != 0x4d) return 0; *name = "tmp423"; return 4;
    case 0x41: *name = "tmp441"; return 2;
    case 0x42: if (a != 0x4c && a != 0x4d) return 0; *name = "tmp442"; return 3;
    default:   return 0;
    }
}

// Linux emc1403_detect(); the last digit of the part number is the channel count.
uint8_t emc_detect(Adapter& ad, uint16_t a, const char** name, bool* signed11) {
    if (rb(ad, a, 0xFE) != 0x5D) return 0;
    uint8_t ch;
    switch (rb(ad, a, 0xFD)) {
    case 0x20: *name = "emc1402"; ch = 2; break;
    case 0x21: *name = "emc1403"; ch = 3; break;
    case 0x22: *name = "emc1422"; ch = 2; break;
    case 0x23: *name = "emc1423"; ch = 3; break;
    case 0x25: *name = "emc1404"; ch = 4; break;
    case 0x27: *name = "emc1424"; ch = 4; break;
    case 0x29: *name = "emc1428"; ch = 8; *signed11 = true; break;
    case 0x59: *name = "emc1438"; ch = 8; *signed11 = true; break;
    case 0x60: *name = "emc1442"; ch = 2; break;
    default:   return 0;
    }
    const int32_t rev = rb(ad, a, 0xFF);
    return (rev >= 1 && rev <= 4) ? ch : 0;
}

uint32_t parity8(uint32_t v) {
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return v & 1u;
}

// Linux spd5118_detect(): device type 0x5118, JEP106 vendor parity, capability and clear registers.
bool spd5118_detect(Adapter& ad, uint16_t a) {
    if (rw_be(ad, a, 0x00) != 0x5118) return false;
    const int32_t vendor = smbus_read_word_data(ad, a, 0x03);
    if (vendor < 0) return false;
    const uint32_t bank = vendor & 0xFF, id = (vendor >> 8) & 0xFF;
    if (!parity8(bank) || !parity8(id) || !(id & 0x7F) || (id & 0x7F) == 0x7F) return false;
    const int32_t cap = rb(ad, a, 0x05);
    if (cap < 0 || !(cap & 0x02) || (cap & 0xFC)) return false;
    if (rb(ad, a, 0x13) != 0 || rb(ad, a, 0x14) != 0) return false;
    const int32_t rev = rb(ad, a, 0x02);
    if (rev < 0 || (rev & 0xC1)) return false;
    const int32_t tcfg = rb(ad, a, 0x1A);
    return tcfg >= 0 && !(tcfg & ~0x01);
}

// DDR5 SPD NVM through the hub's legacy page register MR11 (only after a positive spd5118 ID).
bool spd5118_read_nvm(Adapter& ad, uint16_t a, uint8_t* out, size_t len) {
    const int32_t mode = rb(ad, a, 0x0B);
    if (mode < 0 || (mode & 0x08)) return false;   // 2-byte addressing mode not supported
    bool ok = true;
    for (size_t page = 0; ok && page * 128u < len; ++page) {
        ok = smbus_write_byte_data(ad, a, 0x0B, static_cast<uint8_t>((mode & ~0x07) | page)) == 0;
        const size_t n = (len - page * 128u > 128u) ? 128u : len - page * 128u;
        ok = ok && read_reg_block(ad, a, 0x80, out + page * 128u, n) == static_cast<int32_t>(n);
    }
    (void)smbus_write_byte_data(ad, a, 0x0B, static_cast<uint8_t>(mode));
    return ok;
}

void add_sensor(gpu::Vec<Sensor*>& v, Adapter& ad, uint32_t idx, uint16_t a, SensorKind k, uint8_t ch,
                const char* name, bool s11 = false) {
    auto* s = static_cast<Sensor*>(usr::malloc(sizeof(Sensor)));
    if (!s) return;
    *s = Sensor{};
    s->ad = &ad;
    s->addr = a;
    s->kind = k;
    s->channels = ch;
    s->signed11 = s11;
    s->dev.ops = &kSensorOps;
    s->dev.priv = s;
    s->dev.addr = a;
    copy_name(s->dev.chip, sizeof(s->dev.chip), name);
    char bus[24] = "i2c-";
    size_t n = 4;
    char tmp[12];
    int k2 = 0;
    do { tmp[k2++] = static_cast<char>('0' + idx % 10u); idx /= 10u; } while (idx && k2 < 11);
    while (k2 && n + 1 < sizeof(bus)) bus[n++] = tmp[--k2];
    bus[n] = '\0';
    copy_name(s->dev.bus, sizeof(s->dev.bus), bus);
    if (!v.push(s)) usr::free(s);
}

void detect_dimm(Adapter& ad, uint32_t idx, uint16_t a, gpu::Vec<Sensor*>& sensors, gpu::Vec<Dimm>& dimms) {
    gpu::Vec<uint8_t> spd;
    Dimm d;
    d.adapter = idx;
    d.addr = a;
    if (spd5118_detect(ad, a)) {
        add_sensor(sensors, ad, idx, a, SensorKind::kSpd5118, 1, "spd5118");
        if (spd.resize(640) && spd5118_read_nvm(ad, a, spd.data(), spd.size()) && spd_decode(spd.data(), spd.size(), d)) {
            dimms.push(d);
        }
        return;
    }
    // DDR3/DDR4 EEPROMs: page 0 holds type, organisation and timing; DDR4 page 1 needs a write.
    if (!spd.resize(256) || read_reg_block(ad, a, 0, spd.data(), 256) != 256) return;
    if (spd_decode(spd.data(), spd.size(), d)) dimms.push(d);
}

} // namespace

const char* spd_type_name(uint8_t type) {
    switch (type) {
    case 0x07: return "DDR";
    case 0x08: return "DDR2";
    case 0x0B: return "DDR3";
    case 0x0C: return "DDR4";
    case 0x0E: return "DDR4E";
    case 0x0F: return "LPDDR3";
    case 0x10: return "LPDDR4";
    case 0x12: return "DDR5";
    case 0x13: return "LPDDR5";
    default:   return "unknown";
    }
}

void sensors_detect(Adapter& ad, uint32_t idx, gpu::Vec<Sensor*>& sensors, gpu::Vec<Dimm>& dimms) {
    if (!has_func(ad, abi::kI2cFuncSmbusByteData | abi::kI2cFuncSmbusWordData)) return;
    for (uint16_t a = 0x18; a <= 0x57; ++a) {
        const bool jc42 = a >= 0x18 && a <= 0x1f;
        const bool emc = a == 0x18 || a == 0x1c || a == 0x29 || a == 0x4c || a == 0x4d;
        const bool tmp421 = a == 0x2a || (a >= 0x4c && a <= 0x4f);
        const bool lm75 = a >= 0x48 && a <= 0x4f;
        const bool spd = a >= 0x50;
        if (!(jc42 || emc || tmp421 || lm75 || spd) || !probe_address(ad, a)) continue;
        const char* name = nullptr;
        bool s11 = false;
        uint8_t ch = 0;
        if (emc && (ch = emc_detect(ad, a, &name, &s11)) != 0) {
            add_sensor(sensors, ad, idx, a, SensorKind::kEmc14xx, ch, name, s11);
        } else if (tmp421 && (ch = tmp421_detect(ad, a, &name)) != 0) {
            add_sensor(sensors, ad, idx, a, SensorKind::kTmp421, ch, name);
        } else if (jc42 && (name = jc42_detect(ad, a)) != nullptr) {
            add_sensor(sensors, ad, idx, a, SensorKind::kJc42, 1, name);
        } else if (lm75 && (name = lm75_detect(ad, a)) != nullptr) {
            add_sensor(sensors, ad, idx, a, SensorKind::kLm75, 1, name);
        } else if (lm75 && (name = tmp75_detect(ad, a)) != nullptr) {
            add_sensor(sensors, ad, idx, a, SensorKind::kTmp75, 1, name);
        } else if (spd) {
            detect_dimm(ad, idx, a, sensors, dimms);
        }
    }
}

namespace {

// One channel in millidegrees Celsius; hwmon::kFault for an open remote diode.
int32_t read_channel(Sensor& s, uint32_t ch, int32_t* milli) {
    Adapter& ad = *s.ad;
    const uint16_t a = s.addr;
    switch (s.kind) {
    case SensorKind::kLm75:
    case SensorKind::kTmp75: {
        const int32_t w = rw_be(ad, a, 0);
        if (w < 0) return w;
        *milli = (static_cast<int16_t>(w) * 1000) / 256;
        return hwmon::kOk;
    }
    case SensorKind::kJc42: {
        const int32_t w = rw_be(ad, a, 5);
        if (w < 0) return w;
        const int32_t v = (w & 0x1000) ? (w & 0x1FFF) - 0x2000 : (w & 0x0FFF);
        *milli = v * 125 / 2;
        return hwmon::kOk;
    }
    case SensorKind::kTmp421: {
        const int32_t cfg = rb(ad, a, 0x09);
        const int32_t hi = rb(ad, a, static_cast<uint8_t>(ch)), lo = rb(ad, a, static_cast<uint8_t>(0x10 + ch));
        if (cfg < 0 || hi < 0 || lo < 0) return cfg < 0 ? cfg : hi < 0 ? hi : lo;
        if (ch > 0 && (lo & 0x03)) return hwmon::kFault;
        const int32_t raw = ((hi << 8) | lo) & ~0xF;
        const int32_t t = (cfg & 0x04) ? raw - 64 * 256 : static_cast<int16_t>(raw);
        *milli = (t * 1000 + (t < 0 ? -128 : 128)) / 256;
        return hwmon::kOk;
    }
    case SensorKind::kEmc14xx: {
        static constexpr uint8_t kHigh[] = {0x00, 0x01, 0x23, 0x2a, 0x41, 0x43, 0x45, 0x47};
        static constexpr uint8_t kLow[] = {0x29, 0x10, 0x24, 0x2b, 0x42, 0x44, 0x46, 0x48};
        const int32_t hi = rb(ad, a, kHigh[ch]), lo = rb(ad, a, kLow[ch]);
        if (hi < 0 || lo < 0) return hi < 0 ? hi : lo;
        int32_t v = (hi << 3) | (lo >> 5);
        if (s.signed11 && (v & 0x400)) v -= 0x800;
        *milli = v * 125;
        return hwmon::kOk;
    }
    case SensorKind::kSpd5118: {
        const int32_t w = smbus_read_word_data(ad, a, 0x31);
        if (w < 0) return w;
        int32_t v = (w >> 2) & 0x7FF;
        if (v & 0x400) v -= 0x800;
        *milli = v * 250;
        return hwmon::kOk;
    }
    }
    return abi::kErrInval;
}

uint32_t op_channels(hwmon::Device& d) {
    return static_cast<Sensor*>(d.priv)->channels;
}

bool op_info(hwmon::Device& d, uint32_t ch, hwmon::ChannelInfo* out) {
    const Sensor& s = *static_cast<Sensor*>(d.priv);
    if (ch >= s.channels) return false;
    out->type = hwmon::Type::kTemp;
    out->index = static_cast<uint8_t>(ch + 1);
    if (s.kind == SensorKind::kTmp421 || s.kind == SensorKind::kEmc14xx) {
        if (ch == 0) {
            copy_name(out->label, sizeof(out->label), s.kind == SensorKind::kTmp421 ? "local" : "internal");
        } else {
            char l[16] = "remote ";
            l[7] = static_cast<char>('0' + ch);
            l[8] = '\0';
            copy_name(out->label, sizeof(out->label), l);
        }
    } else if (s.kind == SensorKind::kJc42 || s.kind == SensorKind::kSpd5118) {
        copy_name(out->label, sizeof(out->label), "DIMM");
    }
    return true;
}

int32_t op_read(hwmon::Device& d, uint32_t ch, int64_t* value) {
    Sensor& s = *static_cast<Sensor*>(d.priv);
    int32_t m = 0;
    const int32_t st = ch < s.channels ? read_channel(s, ch, &m) : abi::kErrInval;
    *value = m;
    return st;
}

} // namespace

const hwmon::DeviceOps kSensorOps = {op_channels, op_info, op_read};

} // namespace i2c
