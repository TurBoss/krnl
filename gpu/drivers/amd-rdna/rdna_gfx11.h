// GFX11 command processor and hub setup after the PSP RLC autoload
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

namespace fb::rdna {

struct Device;

// Indirect NBIO register write through RSMU_INDEX/DATA for registers
// beyond the MMIO BAR. reg is an absolute dword index.
void pcie_write(Device& d, uint32_t reg, uint32_t value);
uint32_t pcie_read(Device& d, uint32_t reg);

// Point the RS64 PFP, ME and MEC pipes at the loaded program, route the
// GC doorbells and give VMID 0 the VRAM system aperture of the MMHUB.
// Follows gfx_v11_0_hw_init for PSP loading with direct queues, no MES.
const char* gfx11_init(Device& d, bool fresh);

} // namespace fb::rdna
