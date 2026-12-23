// vrtl: the VGA's modes with linear memory, their palettes and the fonts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vga.h"

#include "libc/string.h"

asm(".section .rodata\n"
    "vrtl_font8: .incbin \"assets/font8x8.psf\"\n"
    "vrtl_font16: .incbin \"assets/font8x16.psf\"\n"
    ".text\n");
extern "C" const uint8_t vrtl_font8[], vrtl_font16[];

namespace vrtl {

using namespace hw;

constexpr uint32_t kPsfHeader = 4;
const uint8_t* const g_font8 = vrtl_font8 + kPsfHeader;
const uint8_t* const g_font16 = vrtl_font16 + kPsfHeader;

namespace {

struct Mode {
    uint8_t number, misc, seq[kVgaSeqRegs], crtc[kVgaCrtcRegs], gc[kVgaGcRegs], attr[kVgaAttrRegs];
};

// The register values of the IBM VGA's BIOS
constexpr Mode kModes[] = {
    {0x01, 0x67, {3, 8, 3, 0, 2},
     {0x2D, 0x27, 0x28, 0x90, 0x2B, 0xA0, 0xBF, 0x1F, 0, 0x4F, 0x0D, 0x0E, 0, 0, 0, 0, 0x9C, 0x8E, 0x8F, 0x14, 0x1F, 0x96, 0xB9, 0xA3, 0xFF},
     {0, 0, 0, 0, 0, 0x10, 0x0E, 0, 0xFF},
     {0, 1, 2, 3, 4, 5, 0x14, 7, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x0C, 0, 0x0F, 8, 0}},
    {0x03, 0x67, {3, 0, 3, 0, 2},
     {0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0, 0x4F, 0x0D, 0x0E, 0, 0, 0, 0, 0x9C, 0x8E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3, 0xFF},
     {0, 0, 0, 0, 0, 0x10, 0x0E, 0, 0xFF},
     {0, 1, 2, 3, 4, 5, 0x14, 7, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x0C, 0, 0x0F, 8, 0}},
    {0x04, 0x63, {3, 9, 3, 0, 2},
     {0x2D, 0x27, 0x28, 0x90, 0x2B, 0x80, 0xBF, 0x1F, 0, 0xC1, 0, 0, 0, 0, 0, 0, 0x9C, 0x8E, 0x8F, 0x14, 0, 0x96, 0xB9, 0xA2, 0xFF},
     {0, 0, 0, 0, 0, 0x30, 0x0F, 0, 0xFF},
     {0, 0x13, 0x15, 0x17, 2, 4, 6, 7, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 1, 0, 3, 0, 0}},
    {0x06, 0x63, {3, 1, 1, 0, 6},
     {0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0, 0xC1, 0, 0, 0, 0, 0, 0, 0x9C, 0x8E, 0x8F, 0x28, 0, 0x96, 0xB9, 0xC2, 0xFF},
     {0, 0, 0, 0, 0, 0, 0x0D, 0, 0xFF},
     {0, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 1, 0, 1, 0, 0}},
    {0x13, 0x63, {3, 1, 0x0F, 0, 0x0E},
     {0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0, 0x41, 0, 0, 0, 0, 0, 0, 0x9C, 0x8E, 0x8F, 0x28, 0x40, 0x96, 0xB9, 0xA3, 0xFF},
     {0, 0, 0, 0, 0, 0x40, 5, 0x0F, 0xFF},
     {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0x41, 0, 0x0F, 0, 0}},
};

constexpr uint8_t kGreys[16] = {0, 5, 8, 11, 14, 17, 20, 24, 28, 32, 36, 40, 45, 50, 56, 63};
// Five steps for each of three saturations at three intensities
constexpr uint8_t kSteps[9][5] = {{0, 16, 31, 47, 63}, {31, 39, 47, 55, 63}, {45, 49, 54, 58, 63}, {0, 7, 14, 21, 28}, {14, 17, 21, 24, 28}, {20, 22, 24, 26, 28}, {0, 4, 8, 12, 16}, {8, 10, 12, 14, 16}, {11, 12, 13, 15, 16}};

} // namespace

Vga::Vga() { set_mode(3); }

bool Vga::set_mode(uint8_t mode) {
    const Mode* m = nullptr;
    const uint8_t number = mode == 0 || mode == 2 || mode == 5 ? static_cast<uint8_t>(mode == 5 ? 4 : mode + 1) : mode; // these are the same on a colour monitor
    for (const Mode& k : kModes)
        if (k.number == number) m = &k;
    if (!m) return false;
    misc_ = m->misc;
    memcpy(seq_, m->seq, sizeof(seq_)), memcpy(crtc_, m->crtc, sizeof(crtc_)), memcpy(gc_, m->gc, sizeof(gc_)), memcpy(attr_, m->attr, sizeof(attr_));
    attr_index_ = kVgaAttrOn, attr_data_ = false;
    dac_mask_ = 0xFF, dac_part_ = 0;

    // Bits rgbRGB of the EGA, a third and two thirds of the intensity; of the CGA modes bit 4 brightens all
    const bool cga = number == 4 || number == 6;
    memset(dac_, 0, sizeof(dac_));
    for (uint32_t i = 0; i < 64; ++i) {
        const uint32_t dim = cga ? (i & 0x10u ? 7u : 0u) : i >> 3;
        for (uint32_t c = 0; c < 3; ++c) dac_[i][c] = static_cast<uint8_t>((i >> (2u - c) & 1u) * 42u + (dim >> (2u - c) & 1u) * 21u);
        if (cga && (i & 0x17u) == 6u) dac_[i][1] = 21; // brown
    }
    if (number == 0x13) {
        for (uint32_t i = 0; i < 16; ++i)
            for (uint32_t c = 0; c < 3; ++c) {
                dac_[i][c] = static_cast<uint8_t>((i >> (2u - c) & 1u) * 42u + (i >> 3) * 21u);
                dac_[16 + i][c] = kGreys[i];
            }
        dac_[6][1] = 21;
        uint32_t at = 32;
        for (const auto& s : kSteps) // blue, magenta, red, yellow, green, cyan and back
            for (uint32_t hue = 0; hue < 24; ++hue, ++at) {
                const uint32_t step = hue & 3u;
                const uint8_t lo = s[0], hi = s[4], up = s[step], down = s[4 - step];
                const uint8_t rgb[6][3] = {{up, lo, hi}, {hi, lo, down}, {hi, up, lo}, {down, hi, lo}, {lo, hi, up}, {lo, down, hi}};
                memcpy(dac_[at], rgb[hue >> 2], 3);
            }
        memset(dac_[at], 0, (256 - at) * 3u);
    }
    memset(font_, 0, sizeof(font_));
    for (uint32_t c = 0; c < 256; ++c) memcpy(font_[c], g_font16 + c * 16u, 16);
    return true;
}

} // namespace vrtl
