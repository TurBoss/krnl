// Device the shared Intel render code is built for: INTEL_GEN6 selects the Gen6 to Gen7.5 driver, INTEL_GEN8 the Gen8 to
// Gen11 one, otherwise Xe-LP
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The render_*.cc files here are compiled once per driver. Besides its engines (request_batch() and friends) a device
// header provides the memory accessors they use: fbdev(), pool_gtt(), pool_cpu(), mem_cpu(), mem_alloc(), sys_alloc() and
// mem_free(), pool_has(), gfx_ip() and what all its hardware has in common (kStencilW ..); HwCaps in render.h has the rest.

#pragma once

#ifdef INTEL_GEN6
#include "drivers/intel-gen6/gen6.h"
#define INTEL_NS gen6
#elif defined(INTEL_GEN8)
#include "drivers/intel-gen8/gen8.h"
#define INTEL_NS gen8
#else
#include "drivers/intel-xe/gt.h"
#define INTEL_NS xe
#endif
