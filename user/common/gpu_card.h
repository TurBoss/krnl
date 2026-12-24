// The card a GPU client uses: GPU_CARD from the environment, card 0 (the console card) without it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/fmt.h"
#include "env_text.h"
#include "read_all.h"

namespace usr {

inline uint32_t gpu_card(abi::IoRing& ring) {
    Vec<char> env;
    if (!read_all(ring, "/proc/env", env)) return 0;
    const char* v = env_value(env.data(), env.size() - 1u, "GPU_CARD", 8);
    uint32_t card = 0;
    for (const char* p = v; p && *p; ++p) {
        if (*p < '0' || *p > '9' || card > 9999u) return 0;
        card = card * 10u + static_cast<uint32_t>(*p - '0');
    }
    return card;
}

// "/dev/dri/card<N>" and "/dev/fb<N>/<node>"
struct GpuPaths {
    char drm[32];
    char fb[24];

    explicit GpuPaths(uint32_t card) {
        abi::fmt_append(drm, 0, "/dev/dri/card%u", static_cast<unsigned>(card));
        abi::fmt_append(fb, 0, "/dev/fb%u", static_cast<unsigned>(card));
    }
    // A node of the framebuffer directory, such as "ctl"
    const char* fb_node(char (&out)[40], const char* node) const {
        abi::fmt_append(out, 0, "%s/%s", fb, node);
        return out;
    }
};

} // namespace usr
