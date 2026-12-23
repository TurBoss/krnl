// Broadcom V3D memory of the driver: system pages in the GPU address space
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/bcm-v3d/device.h"

namespace fb::v3d {

// Pages the CPU maps write-combining (the V3D does not snoop the CPU caches) and the MMU maps at gpu
struct Bo {
    uint8_t* cpu = nullptr;
    uint32_t gpu = 0;
    uint32_t bytes = 0;
    uint32_t shm = 0;
    bool valid() const { return cpu != nullptr; }
};

bool bo_alloc(Device& d, uint32_t bytes, Bo& out, uint32_t align = pte::kPage);
// The GPU must be done with it
void bo_free(Device& d, Bo& bo);

} // namespace fb::v3d
