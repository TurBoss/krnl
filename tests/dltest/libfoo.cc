// Test shared library (DT_NEEDED dependency) for dynamic linker verification
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdint.h>

extern "C" {

int g_foo_ctor_ran = 0;
int g_foo_value = 41;
__thread int t_foo_tls = 7;
#if defined(__i860__)
int foo_gd_inc(int delta);
#endif

[[gnu::constructor]] static void foo_init() {
    g_foo_ctor_ran = 1;
    g_foo_value += 1;
}

int foo_add(int a, int b) {
    return a + b + g_foo_value;
}

int foo_tls_inc(int delta) {
    t_foo_tls += delta;
#if defined(__i860__)
    if (foo_gd_inc(delta) != t_foo_tls) return -1;
#endif
    return t_foo_tls;
}

} // extern "C"
