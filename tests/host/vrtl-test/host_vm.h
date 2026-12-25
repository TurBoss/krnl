// Host tests of vrtl: a VM without a kernel, whose CPU never runs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "vrtl/x86/machine.h"

extern abi::x86::VmRegs g_regs; // of its CPU
