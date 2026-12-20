// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Shared legacy 3D state hook templates (alpha/fog/stencil/Z-format) for fixed-function & early shader GPUs.
#pragma once

#include <stdint.h>

#include "drivers/fb_drv.h"

namespace fb {

template <class Dev>
void legacy_3d_set_alpha_func(FbDev* self, uint32_t func, uint8_t ref8) {
    auto* d = reinterpret_cast<Dev*>(self);
    const uint32_t f = func & 7u;
    if constexpr (requires { d->state_dirty; }) {
        if (d->alpha_func == f && d->alpha_ref == ref8) return;
        d->state_dirty = true;
    }
    d->alpha_func = f;
    d->alpha_ref = ref8;
}

template <class Dev>
void legacy_3d_set_fog(FbDev* self, bool enabled, uint32_t rgb) {
    auto* d = reinterpret_cast<Dev*>(self);
    const uint32_t c = rgb & 0x00FFFFFFu;
    if constexpr (requires { d->state_dirty; }) {
        if (d->fog_enabled == enabled && d->fog_rgb == c) return;
        d->state_dirty = true;
    }
    d->fog_enabled = enabled;
    d->fog_rgb = c;
}

template <class Dev>
void legacy_3d_set_stencil(FbDev* self, uint32_t func, uint8_t ref, uint8_t mask, uint8_t writemask,
                           uint32_t sfail, uint32_t zfail, uint32_t zpass) {
    auto* d = reinterpret_cast<Dev*>(self);
    const uint32_t f = func & 7u;
    const uint32_t sf = sfail & 7u, zf = zfail & 7u, zp = zpass & 7u;
    if constexpr (requires { d->state_dirty; }) {
        if (d->stencil_func == f && d->stencil_ref == ref && d->stencil_mask == mask &&
            d->stencil_writemask == writemask && d->stencil_sfail == sf &&
            d->stencil_zfail == zf && d->stencil_zpass == zp) return;
        d->state_dirty = true;
    }
    d->stencil_func = f;
    d->stencil_ref = ref;
    d->stencil_mask = mask;
    d->stencil_writemask = writemask;
    d->stencil_sfail = sf;
    d->stencil_zfail = zf;
    d->stencil_zpass = zp;
}

template <class Dev>
void legacy_3d_set_z_format(FbDev* self, bool z24s8) {
    auto* d = reinterpret_cast<Dev*>(self);
    if constexpr (requires { d->z24s8; }) {
        if constexpr (requires { d->state_dirty; }) {
            if (d->z24s8 == z24s8) return;
            d->state_dirty = true;
        }
        d->z24s8 = z24s8;
    } else {
        if constexpr (requires { d->state_dirty; }) {
            if (d->z_is_24s8 == z24s8) return;
            d->state_dirty = true;
        }
        d->z_is_24s8 = z24s8;
    }
}

template <class Dev>
inline void legacy_3d_bind_hooks(FbDev& base) {
    base.hw_set_alpha_func = legacy_3d_set_alpha_func<Dev>;
    base.hw_set_fog        = legacy_3d_set_fog<Dev>;
    base.hw_set_stencil    = legacy_3d_set_stencil<Dev>;
    base.hw_set_z_format   = legacy_3d_set_z_format<Dev>;
}

} // namespace fb
