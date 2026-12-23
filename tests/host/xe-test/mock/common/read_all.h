// Host-test replacement for user/common/read_all.h: /proc/cmdline comes from xe_test, other nodes are absent
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"

namespace abi { struct IoRing; }

namespace usr {

inline const char* g_test_cmdline = "";

inline bool read_all(abi::IoRing&, const char* path, Vec<char>& out) {
    out.clear();
    if (__builtin_strcmp(path, "/proc/cmdline") != 0) return false;
    for (const char* c = g_test_cmdline; *c; ++c)
        if (!out.push(*c)) return false;
    return !out.empty() && out.push('\n') && out.push('\0');
}

} // namespace usr
