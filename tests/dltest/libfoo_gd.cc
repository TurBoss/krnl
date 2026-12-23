// Thread-local variable of libfoo.so in the general dynamic model (__tls_get_addr), built without -ftls-model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

extern "C" {

__thread int t_foo_gd = 7;

int foo_gd_inc(int delta) {
    t_foo_gd += delta;
    return t_foo_gd;
}

} // extern "C"
