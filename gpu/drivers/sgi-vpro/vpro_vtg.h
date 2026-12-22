// SGI VPro (Odyssey) video formats: VTG1 frame/line tables, pixel clock PLLs and scalar records
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include <stdint.h>

namespace fb::vpro {

// Hardware maxima (modesetting reference sections 6, 9): kernel clear sizes, VPro_Chip.def
constexpr uint32_t kVtgFrameHw = 256, kVtgLineHw = 2048, kVtgMaxFields = 16;

// vtg_check / vtg_build results
constexpr int kVtgRange = -1;   // pixel clock out of range or no PLL setting
constexpr int kVtgInvalid = -2; // geometry outside the board rules
constexpr int kVtgNoMem = -3;
constexpr int kVtgTooBig = -4;  // tables exceed the hardware maxima

// Vertical sync shapes (MS section 7)
enum class VsyncStyle : uint8_t {
    Block,    // CSYNC low through the vertical sync
    BlockSer, // last vsync line rises at 1H - HSync
    Serrated, // every vsync line rises at 1H - HSync (stereo presets)
};

// FieldEye record: 1 left (STEREO low), 2 right (high), 3 both
constexpr uint32_t kEyeLeft = 1, kEyeRight = 2, kEyeBoth = 3;

// One field of a multi-field format: FieldColor 7, no line offset/skip
struct Field {
    uint32_t vs = 0, vbp = 0, vact = 0, vfp = 0; // lines
    VsyncStyle style = VsyncStyle::Block;
    uint32_t eye = kEyeBoth;
};

struct Timing {
    uint32_t hact = 0, hfp = 0, hs = 0, hbp = 0; // pixel clocks
    uint32_t vact = 0, vfp = 0, vs = 0, vbp = 0; // lines; single field formats
    uint32_t clock_hz = 0;                       // desired pixel clock
    uint32_t ttl_sync = 1;                       // TTL_Sync record: 1, or 3 for negative syncs (I)
    VsyncStyle style = VsyncStyle::Block;
    uint32_t gen_scan = 1;                       // GENScanFormat: 1, or 5 (stereo presets)
    bool stereo = false;                         // Enable_Stereo: DP_Cntrl 0x40
    bool builtin = false;                        // kernel built-in record: DAC_Cntrl 6, no genlock words
    const Field* field = nullptr;                // nfield > 1: the fields, else the members above
    uint32_t nfield = 0;
};

struct Vtg {
    gpu::Vec<uint16_t> frame;                    // FrameTab
    gpu::Vec<uint16_t> line;                     // LineSeqTab
    uint8_t ics[8] = {};                         // load argument 0x60..0x7c
    uint8_t ami[8] = {};                         // 0x80..0x9c
    uint32_t gen[12] = {};                       // 0x28..0x54: genlock PFD/PSD/HMASK/BP_CLAMP/GENLOCK
    uint32_t dcb = 0, ddc = 0, i2c = 0;          // 0xd0, 0xd4, 0xd8 clock dividers
    uint32_t dac = 0, dp = 0, sm = 0;            // 0xa0, 0xa4, 0xa8
    uint32_t vtg_control = 0, vtg_init = 0, vtg_chanen = 0; // 0x1c, 0x20, 0x24
    uint32_t width = 0, height = 0;              // 0xb0, 0xb4
    bool stereo = false;                         // a stereo format (DP_Cntrl 0x40)
    uint32_t ami_khz = 0;                        // AchievedFrequency (AMI result)
    uint32_t ics_khz = 0;                        // ICS result
};

// 0 or a kVtg* error; vtg_build resets v first and leaves the tables empty on failure.
int vtg_check(const Timing& t);
int vtg_build(const Timing& t, Vtg& v);

} // namespace fb::vpro
