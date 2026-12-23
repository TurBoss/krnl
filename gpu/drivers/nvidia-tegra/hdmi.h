// NVIDIA Tegra20/30 HDMI encoder: TMDS setup, SOR power and state, AVI infoframe, hotplug GPIO
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/soc.h"
#include "drivers/common/mode.h"

namespace fb::tegra {

// Hotplug detect line on the GPIO controller (Ouya: PN7 = 111, active high, DT nvidia,hpd-gpio)
struct HpdGpio {
    uintptr_t base = 0; // GPIO controller VA, 0 without HPD line
    uint32_t pin = 0;
    bool active_low = false;
};

void hpd_init(const Soc& s, const HpdGpio& g);
bool hpd_asserted(const Soc& s, const HpdGpio& g);

// CEA-861 video identification code of a timing, 0 if it is none of the listed formats; aspect 1 = 4:3, 2 = 16:9
uint8_t cea_vic(const modes::ModeTiming& m, uint8_t* aspect);
// AVI infoframe as Linux drm_hdmi_avi_infoframe_from_display_mode + hdmi_avi_infoframe_pack: RGB, underscan,
// active aspect = picture; header (3 bytes), checksum and 13 data bytes
void avi_infoframe(const modes::ModeTiming& m, uint8_t out[17]);

// SOR side of Linux tegra_hdmi_encoder_enable for a DC head already running the mode; hdmi_hz is the HDMI module clock
void hdmi_enable(const Soc& s, uintptr_t hdmi, uint32_t head, const modes::ModeTiming& m, uint32_t hdmi_hz, bool hdmi_sink);
// AVI infoframe on after the DC committed HDMI_ENABLE
void hdmi_post_enable(uintptr_t hdmi, bool hdmi_sink);
void hdmi_disable(uintptr_t hdmi);
// SOR attached, powered up and fed from a DC head: head index or -1
int32_t hdmi_active_head(uintptr_t hdmi);

} // namespace fb::tegra
