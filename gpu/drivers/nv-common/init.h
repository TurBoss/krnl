// NVIDIA Tesla/Fermi VBIOS init script interpreter, devinit POST and GPIO reset
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/bios.h"

namespace fb::nv {

struct InitArgs {
    const DcbOutput* outp = nullptr;
    int or_id = -1, link = 0, head = -1;
};

// Runs one script; false when it aborted (unknown opcode, nesting or step limit).
bool bios_init_run(Gpu& g, const Bios& b, uint16_t offset, const InitArgs& a);

// nv50_devinit_preinit(): the board still needs its devinit scripts (VGA CR00 and CR1A both zero).
[[nodiscard]] bool devinit_needed(const Gpu& g);
// nvbios_post() then nv50_devinit_init(): init tables, the unknown script and every output's first IED script.
bool devinit_post(Gpu& g, const Bios& b, const gpu::Vec<DcbOutput>& outs);

// nv50_gpio_reset(): DCB GPIO lines to their default state, all functions or only `func`.
void gpio_reset(Gpu& g, const Bios& b, uint8_t func);

// gt215_devinit_mmio(): RAM_RESTRICT registers of absent memory partitions are skipped.
uint32_t init_mmio_gt215(Gpu& g, uint32_t reg);

} // namespace fb::nv
