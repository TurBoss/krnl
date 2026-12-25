// Scenes the pvr-sgx tests run on every core
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "rig.h"

namespace rig {

struct Scene { const char* name; void (*run)(Rig&); };
const std::vector<Scene>& scenes();

void words540();  // words.cc
void checks540(); // sgx540.cc
void attach540(); // attach.cc

} // namespace rig
