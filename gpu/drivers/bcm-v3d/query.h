// Broadcom V3D queries: occlusion counters of the tile buffer, fences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/fb_drv.h"

namespace fb::v3d {

bool query_end(FbDev* self, gpu::pipe::Query* q);
void attach_queries(FbDev& fb);

} // namespace fb::v3d
