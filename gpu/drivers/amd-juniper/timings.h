// Juniper XT digital modes measured on subsystem 1787:2312.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "abi/drm.h"

namespace fb::juniper {

struct Clock {
    uint32_t ref, feedback, post, fraction, analog;
    bool divide_by_two = false;
    uint32_t source = 0;
};

struct Timing {
    const char* name;
    abi::DrmModeInfo mode;
    Clock pll;
    uint32_t phy_pll, phy_control;
    uint32_t phy_config = 0x1b;

    uint32_t hblank() const {
        const uint32_t back = mode.htotal - mode.hsync_start;
        return (back << 16) | (back + mode.width);
    }
    uint32_t vblank() const {
        const uint32_t back = mode.vtotal - mode.vsync_start;
        return (back << 16) | (back + mode.height);
    }
};

constexpr uint16_t kPositive = abi::kDrmModeFlagPHSync | abi::kDrmModeFlagPVSync;
constexpr uint16_t kNegPos = abi::kDrmModeFlagNHSync | abi::kDrmModeFlagPVSync;
constexpr uint16_t kNegative = abi::kDrmModeFlagNHSync | abi::kDrmModeFlagNVSync;
// The low pixel clocks use the PPLL output divider. The XGA fractional
// profile is the board's firmware setting. Others follow Radeon KMS.
inline constexpr Timing kTimings[] = {
    {"1080p", {1920,1080,60,148500,2008,2052,2200,0,1084,1089,1125,kPositive},
     {0x2002,0x00580010,8,0,0x091c1704}, 0x19081401,0x10101001},
    {"1680x1050", {1680,1050,60,146250,1784,1960,2240,0,1053,1059,1089,kNegPos},
     {0x2002,0x00410010,6,0,0x090cf704}, 0x19081401,0x10101001},
    {"1400x1050", {1400,1050,60,121750,1488,1632,1864,0,1053,1057,1089,kNegPos},
     {0x2007,0x00dd0010,7,0,0x090e3704}, 0x19401401,0x10101001},
    {"1600x900", {1600,900,60,108000,1624,1704,1800,0,901,904,1000,kPositive},
     {0x2002,0x00580010,11,0,0x091c1704}, 0x19401401,0x10101001},
    {"sxga", {1280,1024,60,108000,1328,1440,1688,0,1025,1028,1066,kPositive},
     {0x2002,0x00580010,11,0,0x091c1704}, 0x19401401,0x10101001},
    {"1440x900", {1440,900,60,106500,1520,1672,1904,0,903,909,934,kNegPos},
     {0x2002,0x00470010,9,0,0x090cf704}, 0x19401401,0x10101001},
    {"1280x960", {1280,960,60,108000,1376,1488,1800,0,961,964,1000,kPositive},
     {0x2002,0x00580010,11,0,0x091c1704}, 0x19401401,0x10101001},
    {"1366x768", {1366,768,60,85500,1436,1579,1792,0,771,774,798,kPositive},
     {0x2002,0x004c0010,12,0,0x090cf704}, 0x19401401,0x10101001},
    {"1360x768", {1360,768,60,85500,1424,1536,1792,0,771,777,795,kPositive},
     {0x2002,0x004c0010,12,0,0x090cf704}, 0x19401401,0x10101001},
    {"1280x800", {1280,800,60,83500,1352,1480,1680,0,803,809,831,kNegPos},
     {0x2006,0x00a70010,9,0,0x090c3704}, 0x19401401,0x10101001},
    {"1280x768", {1280,768,60,79500,1344,1472,1664,0,771,778,798,kNegPos},
     {0x2002,0x00350010,9,0,0x090cf704}, 0x19401401,0x10101001},
    {"720p", {1280,720,60,74250,1390,1430,1650,0,725,730,750,kPositive},
     {0x2002,0x00580010,16,0,0x091c1704}, 0x19401401,0x10101001},
    {"xga", {1024,768,60,65000,1048,1184,1344,0,771,777,806,kNegative},
     {0x2001,0x002c0016,18,0x2aaac,0x090cf704}, 0x19401401,0x10101001},
    {"svga", {800,600,60,40000,840,968,1056,0,601,605,628,kPositive},
     {0x2003,0x00500010,9,0,0x090cf704,true}, 0x19501401,0x10111001},
    {"vga", {640,480,60,25175,656,752,800,0,490,492,525,kNegative},
     {0x2006,0x00b30010,16,0,0x090c3704,true}, 0x3a503201,0x10011001,0x0080001b},
};

constexpr const Timing* timing(uint32_t width, uint32_t height) {
    for (const auto& t : kTimings)
        if (t.mode.width == width && t.mode.height == height) return &t;
    return nullptr;
}

} // namespace fb::juniper
