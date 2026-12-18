// Test shared library (loaded via dlopen) for dynamic linker verification
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

extern "C" {

int g_bar_ctor_ran = 0;

[[gnu::constructor]] static void bar_init() {
    g_bar_ctor_ran = 1;
}

int bar_mul(int a, int b) {
    return a * b + g_bar_ctor_ran;
}

} // extern "C"
