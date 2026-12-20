// Shared NVIDIA legacy 3D state decode, texture flag decode, and state-hook helpers
// Shared by Fermi (nv-fermi/accel.cc) and Tesla (nv-tesla/accel3d.cc).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/fb_drv.h"
#include <stdint.h>

namespace fb::nv {

// Decodes legacy 3D blend state flags into NV50/GF100 GL blend factor enums.
inline void decode_blend_factors(uint32_t st, uint32_t& src, uint32_t& dst) {
    src = 0x4302, dst = 0x4303;
    if (st & abi::k3dStateBlendAdd) src = dst = 0x4001;
    else if (st & abi::k3dStateBlendMul2x) src = 0x4306, dst = 0x4300;
    else if (st & abi::k3dStateBlendMul) src = 0x4306, dst = 0x4000;
    else if (st & abi::k3dStateBlendSrcCol) src = 0x4307, dst = 0x4301;
    else if (st & abi::k3dStateBlendDstA) src = 0x4304, dst = 0x4305;
}

// Decodes legacy 3D depth-compare flags into NV50/GF100 GL compare enums.
inline uint32_t decode_depth_func(uint32_t st) {
    if (st & abi::k3dStateDepthAlways) return 0x207;
    if (st & abi::k3dStateDepthLeq) return 0x203;
    if (st & abi::k3dStateDepthGeq) return 0x206;
    if (st & abi::k3dStateDepthGt) return 0x204;
    if (st & abi::k3dStateDepthEq) return 0x202;
    if (st & abi::k3dStateDepthNeq) return 0x205;
    return 0x201;
}

template <class TexBind>
inline TexBind apply_tex_state(TexBind t, bool lin, bool cu, bool cv, bool mu, bool mv) {
    t.linear = lin;
    t.clamp_u = cu;
    t.clamp_v = cv;
    t.mirror_u = mu;
    t.mirror_v = mv;
    return t;
}

template <class TexBind>
inline TexBind apply_tex0_flags(TexBind t, uint32_t st) {
    return apply_tex_state(t, st & abi::k3dStateTexFilterLin, st & abi::k3dStateTexClampU, st & abi::k3dStateTexClampV,
                           st & abi::k3dStateTexMirrorU, st & abi::k3dStateTexMirrorV);
}

template <class TexBind>
inline TexBind apply_tex1_flags(TexBind t, uint32_t t1f) {
    return apply_tex_state(t, t1f & abi::kDualTex1FilterLin, t1f & abi::kDualTex1ClampU, t1f & abi::kDualTex1ClampV,
                           false, false);
}

struct NoFlush {
    void operator()() const {}
};

template <class Accel, class Flush = NoFlush>
inline void set_3d_state(Accel& a, uint32_t flags, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh,
                         Flush&& flush = NoFlush{}) {
    if (a.flags != flags || a.sc_x != sx || a.sc_y != sy || a.sc_w != sw || a.sc_h != sh) flush();
    a.flags = flags, a.sc_x = sx, a.sc_y = sy, a.sc_w = sw, a.sc_h = sh;
}

template <class Accel, class Flush = NoFlush>
inline void set_alpha_func(Accel& a, uint32_t func, uint8_t ref, Flush&& flush = NoFlush{}) {
    if (a.alpha_func != func || a.alpha_ref != ref) flush();
    a.alpha_func = func, a.alpha_ref = ref;
}

template <class Accel, class Flush = NoFlush>
inline void set_fog(Accel& a, bool enabled, uint32_t rgb, Flush&& flush = NoFlush{}) {
    if (a.fog != enabled || a.fog_rgb != rgb) flush();
    a.fog = enabled, a.fog_rgb = rgb;
}

template <class Accel, class Flush = NoFlush>
inline void set_stencil(Accel& a, uint32_t func, uint8_t ref, uint8_t mask, uint8_t wmask, uint32_t sfail,
                        uint32_t zfail, uint32_t zpass, Flush&& flush = NoFlush{}) {
    flush();
    a.st_func = func, a.st_ref = ref, a.st_mask = mask, a.st_wmask = wmask;
    a.st_sfail = sfail, a.st_zfail = zfail, a.st_zpass = zpass;
}

template <class Accel, class Flush = NoFlush>
inline void set_z_format(Accel& a, bool z24s8, Flush&& flush = NoFlush{}) {
    if (a.z24s8 != z24s8) flush();
    a.z24s8 = z24s8;
}

} // namespace fb::nv
