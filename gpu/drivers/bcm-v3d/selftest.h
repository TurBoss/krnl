// Broadcom V3D bring-up check: an empty frame bins and renders a clear colour into memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/bcm-v3d/job.h"

namespace fb::v3d {

bool selftest(Device& d, Queue& q);

} // namespace fb::v3d
