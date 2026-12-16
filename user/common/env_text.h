// The environment as the kernel keeps it: NAME=value strings that end in NUL each
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "ring_client.h"

namespace usr {

// Value of a variable, null without it.
inline const char* env_value(const char* env, size_t len, const char* name, size_t name_len) {
    for (size_t at = 0; at < len; at += cstr_len(env + at) + 1u) {
        size_t i = 0;
        while (i < name_len && env[at + i] == name[i]) ++i;
        if (i == name_len && env[at + i] == '=') return env + at + i + 1u;
    }
    return nullptr;
}

// Takes a variable out, gives the new length.
inline size_t env_remove(char* env, size_t len, const char* name, size_t name_len) {
    while (const char* value = env_value(env, len, name, name_len)) {
        size_t to = static_cast<size_t>(value - env) - name_len - 1u;
        size_t from = static_cast<size_t>(value - env) + cstr_len(value) + 1u;
        while (from < len) env[to++] = env[from++];
        len = to;
    }
    return len;
}

} // namespace usr
