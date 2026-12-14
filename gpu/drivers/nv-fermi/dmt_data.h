// VESA DMT and EDID established timing tables (generated from Linux drm_edid.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: linux (Linux 7.2.10) drivers/gpu/drm/drm_edid.c: drm_dmt_modes (line 292), edid_est_modes (line 657), est3_modes (line 718)
// Regenerate with gpu/drivers/nv-fermi/gen/dmtgen.cc; do not edit.
//
// Copyright (c) 2006 Luc Verhaegen (quirks list)
// Copyright (c) 2007-2008 Intel Corporation
// Jesse Barnes <jesse.barnes@intel.com>
// Copyright 2010 Red Hat, Inc.
//
// DDC probing routines (drm_ddc_read & drm_do_probe_ddc_edid) originally from
// FB layer.
// Copyright (C) 2006 Dennis Munsie <dmunsie@cecropia.com>
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the "Software"),
// to deal in the Software without restriction, including without limitation
// the rights to use, copy, modify, merge, publish, distribute, sub license,
// and/or sell copies of the Software, and to permit persons to whom the
// Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice (including the
// next paragraph) shall be included in all copies or substantial portions
// of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
// THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
// DEALINGS IN THE SOFTWARE.
//

#pragma once

// Rows: clock kHz, hdisplay, hsync_start, hsync_end, htotal, vdisplay, vsync_start, vsync_end,
// vtotal, flags, reduced blanking. Requires DmtRow, Est3Row and the kMode* flags in scope.

inline constexpr DmtRow kDmtModes[] = {
    {31500, 640, 672, 736, 832, 350, 382, 385, 445, kModePHSync | kModeNVSync, false}, // 0x01 - 640x350@85Hz
    {31500, 640, 672, 736, 832, 400, 401, 404, 445, kModeNHSync | kModePVSync, false}, // 0x02 - 640x400@85Hz
    {35500, 720, 756, 828, 936, 400, 401, 404, 446, kModeNHSync | kModePVSync, false}, // 0x03 - 720x400@85Hz
    {25175, 640, 656, 752, 800, 480, 490, 492, 525, kModeNHSync | kModeNVSync, false}, // 0x04 - 640x480@60Hz
    {31500, 640, 664, 704, 832, 480, 489, 492, 520, kModeNHSync | kModeNVSync, false}, // 0x05 - 640x480@72Hz
    {31500, 640, 656, 720, 840, 480, 481, 484, 500, kModeNHSync | kModeNVSync, false}, // 0x06 - 640x480@75Hz
    {36000, 640, 696, 752, 832, 480, 481, 484, 509, kModeNHSync | kModeNVSync, false}, // 0x07 - 640x480@85Hz
    {36000, 800, 824, 896, 1024, 600, 601, 603, 625, kModePHSync | kModePVSync, false}, // 0x08 - 800x600@56Hz
    {40000, 800, 840, 968, 1056, 600, 601, 605, 628, kModePHSync | kModePVSync, false}, // 0x09 - 800x600@60Hz
    {50000, 800, 856, 976, 1040, 600, 637, 643, 666, kModePHSync | kModePVSync, false}, // 0x0a - 800x600@72Hz
    {49500, 800, 816, 896, 1056, 600, 601, 604, 625, kModePHSync | kModePVSync, false}, // 0x0b - 800x600@75Hz
    {56250, 800, 832, 896, 1048, 600, 601, 604, 631, kModePHSync | kModePVSync, false}, // 0x0c - 800x600@85Hz
    {73250, 800, 848, 880, 960, 600, 603, 607, 636, kModePHSync | kModeNVSync, true}, // 0x0d - 800x600@120Hz RB
    {33750, 848, 864, 976, 1088, 480, 486, 494, 517, kModePHSync | kModePVSync, false}, // 0x0e - 848x480@60Hz
    {44900, 1024, 1032, 1208, 1264, 768, 768, 776, 817, kModePHSync | kModePVSync | kModeInterlace, false}, // 0x0f - 1024x768@43Hz, interlace
    {65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806, kModeNHSync | kModeNVSync, false}, // 0x10 - 1024x768@60Hz
    {75000, 1024, 1048, 1184, 1328, 768, 771, 777, 806, kModeNHSync | kModeNVSync, false}, // 0x11 - 1024x768@70Hz
    {78750, 1024, 1040, 1136, 1312, 768, 769, 772, 800, kModePHSync | kModePVSync, false}, // 0x12 - 1024x768@75Hz
    {94500, 1024, 1072, 1168, 1376, 768, 769, 772, 808, kModePHSync | kModePVSync, false}, // 0x13 - 1024x768@85Hz
    {115500, 1024, 1072, 1104, 1184, 768, 771, 775, 813, kModePHSync | kModeNVSync, true}, // 0x14 - 1024x768@120Hz RB
    {108000, 1152, 1216, 1344, 1600, 864, 865, 868, 900, kModePHSync | kModePVSync, false}, // 0x15 - 1152x864@75Hz
    {74250, 1280, 1390, 1430, 1650, 720, 725, 730, 750, kModePHSync | kModePVSync, false}, // 0x55 - 1280x720@60Hz
    {68250, 1280, 1328, 1360, 1440, 768, 771, 778, 790, kModePHSync | kModeNVSync, true}, // 0x16 - 1280x768@60Hz RB
    {79500, 1280, 1344, 1472, 1664, 768, 771, 778, 798, kModeNHSync | kModePVSync, false}, // 0x17 - 1280x768@60Hz
    {102250, 1280, 1360, 1488, 1696, 768, 771, 778, 805, kModeNHSync | kModePVSync, false}, // 0x18 - 1280x768@75Hz
    {117500, 1280, 1360, 1496, 1712, 768, 771, 778, 809, kModeNHSync | kModePVSync, false}, // 0x19 - 1280x768@85Hz
    {140250, 1280, 1328, 1360, 1440, 768, 771, 778, 813, kModePHSync | kModeNVSync, true}, // 0x1a - 1280x768@120Hz RB
    {71000, 1280, 1328, 1360, 1440, 800, 803, 809, 823, kModePHSync | kModeNVSync, true}, // 0x1b - 1280x800@60Hz RB
    {83500, 1280, 1352, 1480, 1680, 800, 803, 809, 831, kModeNHSync | kModePVSync, false}, // 0x1c - 1280x800@60Hz
    {106500, 1280, 1360, 1488, 1696, 800, 803, 809, 838, kModeNHSync | kModePVSync, false}, // 0x1d - 1280x800@75Hz
    {122500, 1280, 1360, 1496, 1712, 800, 803, 809, 843, kModeNHSync | kModePVSync, false}, // 0x1e - 1280x800@85Hz
    {146250, 1280, 1328, 1360, 1440, 800, 803, 809, 847, kModePHSync | kModeNVSync, true}, // 0x1f - 1280x800@120Hz RB
    {108000, 1280, 1376, 1488, 1800, 960, 961, 964, 1000, kModePHSync | kModePVSync, false}, // 0x20 - 1280x960@60Hz
    {148500, 1280, 1344, 1504, 1728, 960, 961, 964, 1011, kModePHSync | kModePVSync, false}, // 0x21 - 1280x960@85Hz
    {175500, 1280, 1328, 1360, 1440, 960, 963, 967, 1017, kModePHSync | kModeNVSync, true}, // 0x22 - 1280x960@120Hz RB
    {108000, 1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066, kModePHSync | kModePVSync, false}, // 0x23 - 1280x1024@60Hz
    {135000, 1280, 1296, 1440, 1688, 1024, 1025, 1028, 1066, kModePHSync | kModePVSync, false}, // 0x24 - 1280x1024@75Hz
    {157500, 1280, 1344, 1504, 1728, 1024, 1025, 1028, 1072, kModePHSync | kModePVSync, false}, // 0x25 - 1280x1024@85Hz
    {187250, 1280, 1328, 1360, 1440, 1024, 1027, 1034, 1084, kModePHSync | kModeNVSync, true}, // 0x26 - 1280x1024@120Hz RB
    {85500, 1360, 1424, 1536, 1792, 768, 771, 777, 795, kModePHSync | kModePVSync, false}, // 0x27 - 1360x768@60Hz
    {148250, 1360, 1408, 1440, 1520, 768, 771, 776, 813, kModePHSync | kModeNVSync, true}, // 0x28 - 1360x768@120Hz RB
    {85500, 1366, 1436, 1579, 1792, 768, 771, 774, 798, kModePHSync | kModePVSync, false}, // 0x51 - 1366x768@60Hz
    {72000, 1366, 1380, 1436, 1500, 768, 769, 772, 800, kModePHSync | kModePVSync, false}, // 0x56 - 1366x768@60Hz
    {101000, 1400, 1448, 1480, 1560, 1050, 1053, 1057, 1080, kModePHSync | kModeNVSync, true}, // 0x29 - 1400x1050@60Hz RB
    {121750, 1400, 1488, 1632, 1864, 1050, 1053, 1057, 1089, kModeNHSync | kModePVSync, false}, // 0x2a - 1400x1050@60Hz
    {156000, 1400, 1504, 1648, 1896, 1050, 1053, 1057, 1099, kModeNHSync | kModePVSync, false}, // 0x2b - 1400x1050@75Hz
    {179500, 1400, 1504, 1656, 1912, 1050, 1053, 1057, 1105, kModeNHSync | kModePVSync, false}, // 0x2c - 1400x1050@85Hz
    {208000, 1400, 1448, 1480, 1560, 1050, 1053, 1057, 1112, kModePHSync | kModeNVSync, true}, // 0x2d - 1400x1050@120Hz RB
    {88750, 1440, 1488, 1520, 1600, 900, 903, 909, 926, kModePHSync | kModeNVSync, true}, // 0x2e - 1440x900@60Hz RB
    {106500, 1440, 1520, 1672, 1904, 900, 903, 909, 934, kModeNHSync | kModePVSync, false}, // 0x2f - 1440x900@60Hz
    {136750, 1440, 1536, 1688, 1936, 900, 903, 909, 942, kModeNHSync | kModePVSync, false}, // 0x30 - 1440x900@75Hz
    {157000, 1440, 1544, 1696, 1952, 900, 903, 909, 948, kModeNHSync | kModePVSync, false}, // 0x31 - 1440x900@85Hz
    {182750, 1440, 1488, 1520, 1600, 900, 903, 909, 953, kModePHSync | kModeNVSync, true}, // 0x32 - 1440x900@120Hz RB
    {108000, 1600, 1624, 1704, 1800, 900, 901, 904, 1000, kModePHSync | kModePVSync, false}, // 0x53 - 1600x900@60Hz
    {162000, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, kModePHSync | kModePVSync, false}, // 0x33 - 1600x1200@60Hz
    {175500, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, kModePHSync | kModePVSync, false}, // 0x34 - 1600x1200@65Hz
    {189000, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, kModePHSync | kModePVSync, false}, // 0x35 - 1600x1200@70Hz
    {202500, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, kModePHSync | kModePVSync, false}, // 0x36 - 1600x1200@75Hz
    {229500, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, kModePHSync | kModePVSync, false}, // 0x37 - 1600x1200@85Hz
    {268250, 1600, 1648, 1680, 1760, 1200, 1203, 1207, 1271, kModePHSync | kModeNVSync, true}, // 0x38 - 1600x1200@120Hz RB
    {119000, 1680, 1728, 1760, 1840, 1050, 1053, 1059, 1080, kModePHSync | kModeNVSync, true}, // 0x39 - 1680x1050@60Hz RB
    {146250, 1680, 1784, 1960, 2240, 1050, 1053, 1059, 1089, kModeNHSync | kModePVSync, false}, // 0x3a - 1680x1050@60Hz
    {187000, 1680, 1800, 1976, 2272, 1050, 1053, 1059, 1099, kModeNHSync | kModePVSync, false}, // 0x3b - 1680x1050@75Hz
    {214750, 1680, 1808, 1984, 2288, 1050, 1053, 1059, 1105, kModeNHSync | kModePVSync, false}, // 0x3c - 1680x1050@85Hz
    {245500, 1680, 1728, 1760, 1840, 1050, 1053, 1059, 1112, kModePHSync | kModeNVSync, true}, // 0x3d - 1680x1050@120Hz RB
    {204750, 1792, 1920, 2120, 2448, 1344, 1345, 1348, 1394, kModeNHSync | kModePVSync, false}, // 0x3e - 1792x1344@60Hz
    {261000, 1792, 1888, 2104, 2456, 1344, 1345, 1348, 1417, kModeNHSync | kModePVSync, false}, // 0x3f - 1792x1344@75Hz
    {333250, 1792, 1840, 1872, 1952, 1344, 1347, 1351, 1423, kModePHSync | kModeNVSync, true}, // 0x40 - 1792x1344@120Hz RB
    {218250, 1856, 1952, 2176, 2528, 1392, 1393, 1396, 1439, kModeNHSync | kModePVSync, false}, // 0x41 - 1856x1392@60Hz
    {288000, 1856, 1984, 2208, 2560, 1392, 1393, 1396, 1500, kModeNHSync | kModePVSync, false}, // 0x42 - 1856x1392@75Hz
    {356500, 1856, 1904, 1936, 2016, 1392, 1395, 1399, 1474, kModePHSync | kModeNVSync, true}, // 0x43 - 1856x1392@120Hz RB
    {148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, kModeNHSync | kModeNVSync, false}, // 0x52 - 1920x1080@60Hz
    {154000, 1920, 1968, 2000, 2080, 1200, 1203, 1209, 1235, kModePHSync | kModeNVSync, true}, // 0x44 - 1920x1200@60Hz RB
    {193250, 1920, 2056, 2256, 2592, 1200, 1203, 1209, 1245, kModeNHSync | kModePVSync, false}, // 0x45 - 1920x1200@60Hz
    {245250, 1920, 2056, 2264, 2608, 1200, 1203, 1209, 1255, kModeNHSync | kModePVSync, false}, // 0x46 - 1920x1200@75Hz
    {281250, 1920, 2064, 2272, 2624, 1200, 1203, 1209, 1262, kModeNHSync | kModePVSync, false}, // 0x47 - 1920x1200@85Hz
    {317000, 1920, 1968, 2000, 2080, 1200, 1203, 1209, 1271, kModePHSync | kModeNVSync, true}, // 0x48 - 1920x1200@120Hz RB
    {234000, 1920, 2048, 2256, 2600, 1440, 1441, 1444, 1500, kModeNHSync | kModePVSync, false}, // 0x49 - 1920x1440@60Hz
    {297000, 1920, 2064, 2288, 2640, 1440, 1441, 1444, 1500, kModeNHSync | kModePVSync, false}, // 0x4a - 1920x1440@75Hz
    {380500, 1920, 1968, 2000, 2080, 1440, 1443, 1447, 1525, kModePHSync | kModeNVSync, true}, // 0x4b - 1920x1440@120Hz RB
    {162000, 2048, 2074, 2154, 2250, 1152, 1153, 1156, 1200, kModePHSync | kModePVSync, false}, // 0x54 - 2048x1152@60Hz
    {268500, 2560, 2608, 2640, 2720, 1600, 1603, 1609, 1646, kModePHSync | kModeNVSync, true}, // 0x4c - 2560x1600@60Hz RB
    {348500, 2560, 2752, 3032, 3504, 1600, 1603, 1609, 1658, kModeNHSync | kModePVSync, false}, // 0x4d - 2560x1600@60Hz
    {443250, 2560, 2768, 3048, 3536, 1600, 1603, 1609, 1672, kModeNHSync | kModePVSync, false}, // 0x4e - 2560x1600@75Hz
    {505250, 2560, 2768, 3048, 3536, 1600, 1603, 1609, 1682, kModeNHSync | kModePVSync, false}, // 0x4f - 2560x1600@85Hz
    {552750, 2560, 2608, 2640, 2720, 1600, 1603, 1609, 1694, kModePHSync | kModeNVSync, true}, // 0x50 - 2560x1600@120Hz RB
    {556744, 4096, 4104, 4136, 4176, 2160, 2208, 2216, 2222, kModePHSync | kModeNVSync, true}, // 0x57 - 4096x2160@60Hz RB
    {556188, 4096, 4104, 4136, 4176, 2160, 2208, 2216, 2222, kModePHSync | kModeNVSync, true}, // 0x58 - 4096x2160@59.94Hz RB
};

// Established timings I/II, indexed by bit (byte 0x23 bits 0-7, 0x24 bits 0-7, 0x25 bit 7).
inline constexpr DmtRow kEstModes[] = {
    {40000, 800, 840, 968, 1056, 600, 601, 605, 628, kModePHSync | kModePVSync, false}, // 800x600@60Hz
    {36000, 800, 824, 896, 1024, 600, 601, 603, 625, kModePHSync | kModePVSync, false}, // 800x600@56Hz
    {31500, 640, 656, 720, 840, 480, 481, 484, 500, kModeNHSync | kModeNVSync, false}, // 640x480@75Hz
    {31500, 640, 664, 704, 832, 480, 489, 492, 520, kModeNHSync | kModeNVSync, false}, // 640x480@72Hz
    {30240, 640, 704, 768, 864, 480, 483, 486, 525, kModeNHSync | kModeNVSync, false}, // 640x480@67Hz
    {25175, 640, 656, 752, 800, 480, 490, 492, 525, kModeNHSync | kModeNVSync, false}, // 640x480@60Hz
    {35500, 720, 738, 846, 900, 400, 421, 423, 449, kModeNHSync | kModeNVSync, false}, // 720x400@88Hz
    {28320, 720, 738, 846, 900, 400, 412, 414, 449, kModeNHSync | kModePVSync, false}, // 720x400@70Hz
    {135000, 1280, 1296, 1440, 1688, 1024, 1025, 1028, 1066, kModePHSync | kModePVSync, false}, // 1280x1024@75Hz
    {78750, 1024, 1040, 1136, 1312, 768, 769, 772, 800, kModePHSync | kModePVSync, false}, // 1024x768@75Hz
    {75000, 1024, 1048, 1184, 1328, 768, 771, 777, 806, kModeNHSync | kModeNVSync, false}, // 1024x768@70Hz
    {65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806, kModeNHSync | kModeNVSync, false}, // 1024x768@60Hz
    {44900, 1024, 1032, 1208, 1264, 768, 768, 776, 817, kModePHSync | kModePVSync | kModeInterlace, false}, // 1024x768@43Hz
    {57284, 832, 864, 928, 1152, 624, 625, 628, 667, kModeNHSync | kModeNVSync, false}, // 832x624@75Hz
    {49500, 800, 816, 896, 1056, 600, 601, 604, 625, kModePHSync | kModePVSync, false}, // 800x600@75Hz
    {50000, 800, 856, 976, 1040, 600, 637, 643, 666, kModePHSync | kModePVSync, false}, // 800x600@72Hz
    {108000, 1152, 1216, 1344, 1600, 864, 865, 868, 900, kModePHSync | kModePVSync, false}, // 1152x864@75Hz
};

// Established timings III descriptor (tag 0xf7): width, height, refresh, reduced blanking.
inline constexpr Est3Row kEst3Modes[] = {
    {640, 350, 85, false},
    {640, 400, 85, false},
    {720, 400, 85, false},
    {640, 480, 85, false},
    {848, 480, 60, false},
    {800, 600, 85, false},
    {1024, 768, 85, false},
    {1152, 864, 75, false},
    {1280, 768, 60, true},
    {1280, 768, 60, false},
    {1280, 768, 75, false},
    {1280, 768, 85, false},
    {1280, 960, 60, false},
    {1280, 960, 85, false},
    {1280, 1024, 60, false},
    {1280, 1024, 85, false},
    {1360, 768, 60, false},
    {1440, 900, 60, true},
    {1440, 900, 60, false},
    {1440, 900, 75, false},
    {1440, 900, 85, false},
    {1400, 1050, 60, true},
    {1400, 1050, 60, false},
    {1400, 1050, 75, false},
    {1400, 1050, 85, false},
    {1680, 1050, 60, true},
    {1680, 1050, 60, false},
    {1680, 1050, 75, false},
    {1680, 1050, 85, false},
    {1600, 1200, 60, false},
    {1600, 1200, 65, false},
    {1600, 1200, 70, false},
    {1600, 1200, 75, false},
    {1600, 1200, 85, false},
    {1792, 1344, 60, false},
    {1792, 1344, 75, false},
    {1856, 1392, 60, false},
    {1856, 1392, 75, false},
    {1920, 1200, 60, true},
    {1920, 1200, 60, false},
    {1920, 1200, 75, false},
    {1920, 1200, 85, false},
    {1920, 1440, 60, false},
    {1920, 1440, 75, false},
};
