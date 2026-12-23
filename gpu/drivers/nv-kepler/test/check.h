// Host test: check counters shared by the Kepler test cases
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdio>

namespace kep_test {
inline int g_fail = 0, g_checks = 0;
}

#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        ++kep_test::g_checks;                                                                                          \
        if (!(c)) {                                                                                                    \
            ++kep_test::g_fail;                                                                                        \
            std::printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c);                                                   \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf("\n");                                                                                         \
        }                                                                                                              \
    } while (0)
