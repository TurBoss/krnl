// Qualcomm Adreno 7xx chip identification: chip IDs, families, firmware names and per-chip parameters
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/chip.h"

namespace fb::adreno {
namespace {

// Chip IDs, firmware names, GMEM sizes and GMU parameters: Linux drm/msm adreno/a7xx_catalog.c;
// firmware files as linux-firmware ships them under qcom/; CCU counts: freedreno_devices.py num_ccu.
constexpr ChipInfo kChips[] = {
    {0x07030001u, "a730", Family::kGen1, "qcom/a730_sqe.fw", "qcom/gmu_gen70000.bin", 2u << 20, 0, 0x00020000u, false,
     false, 1u << 3, 16500000u, 4},
    {0x43050a01u, "a740", Family::kGen2, "qcom/a740_sqe.fw", "qcom/gmu_gen70200.bin", 3u << 20, 0x07020100u,
     0x00020202u, false, false, 1u << 3, 16500000u, 6},
    {0x43050c01u, "x1-85", Family::kGen2, "qcom/gen70500_sqe.fw", "qcom/gen70500_gmu.bin", 3u << 20, 0x07050001u,
     0x00020202u, true, false, 1u << 3, 16500000u, 6},
    {0x43051401u, "a750", Family::kGen3, "qcom/gen70900_sqe.fw", "qcom/gmu_gen70900.bin", 3u << 20, 0x07090100u,
     0x00020202u, true, true, 1u << 2, 10687500u, 6},
};

bool starts_with(const char* s, size_t len, const char* p, size_t& pos) {
    size_t i = 0;
    for (; p[i]; ++i)
        if (i >= len || s[i] != p[i]) return false;
    pos = i;
    return true;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

bool parse_compatible(const char* compat, size_t len, uint32_t& chip_id) {
    size_t pos = 0;
    if (!compat || !starts_with(compat, len, "qcom,adreno-", pos)) return false;
    while (len && compat[len - 1] == '\0') --len;
    const char* s = compat + pos;
    const size_t n = len - pos;
    size_t dot = n;
    for (size_t i = 0; i < n; ++i)
        if (s[i] == '.') dot = i;
    if (dot < n) {
        // "qcom,adreno-730.1": core, major and minor digits of the revision, then the patch level (adreno_device.c)
        uint32_t rev = 0, patch = 0;
        if (dot == 0 || dot + 1 == n) return false;
        for (size_t i = 0; i < dot; ++i) {
            if (s[i] < '0' || s[i] > '9' || rev > 99999u) return false;
            rev = rev * 10u + static_cast<uint32_t>(s[i] - '0');
        }
        for (size_t i = dot + 1; i < n; ++i) {
            if (s[i] < '0' || s[i] > '9' || patch > 25u) return false;
            patch = patch * 10u + static_cast<uint32_t>(s[i] - '0');
        }
        if (patch > 255u) return false;
        chip_id = ((rev / 100u) << 24) | (((rev / 10u) % 10u) << 16) | ((rev % 10u) << 8) | patch;
        return true;
    }
    if (n != 8) return false;
    uint32_t v = 0;
    for (size_t i = 0; i < 8; ++i) {
        const int d = hex_digit(s[i]);
        if (d < 0) return false;
        v = (v << 4) | static_cast<uint32_t>(d);
    }
    chip_id = v;
    return true;
}

const ChipInfo* find_chip(uint32_t chip_id) {
    for (const ChipInfo& c : kChips)
        if (c.chip_id == chip_id) return &c;
    return nullptr;
}

uint32_t gmu_chip_id(const ChipInfo& c) {
    if (c.gmu_chip_id) return c.gmu_chip_id;
    // a6xx_gmu.c a6xx_gmu_fw_start(): upper half as is, minor in bits 12..15, patch in bits 8..11
    return (c.chip_id & 0xffff0000u) | ((c.chip_id << 4) & 0xf000u) | ((c.chip_id << 8) & 0x0f00u);
}

} // namespace fb::adreno
