// Host test: per-fragment, texture and pixel conformance of the software pipe, expected values from the GL 4.6 text
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// GL 4.6 section 8.14.3, equation 8.14: NEAREST_MIPMAP_NEAREST selects ceil(lambda + 1/2) - 1, level 1 at lambda = 1.5,
// in the fast 2D path of implicit derivatives as in the others
static void test_conf_mip_nearest() {
    vreset();
    TexEnv te;
    te.tb[0].tex = mktex(PipeFmt::kR8G8B8A8Unorm, abi::PipeTexTarget::k2D, 16, 16, 1, 5, [](uint32_t l, uint32_t, uint32_t, uint32_t, uint8_t* p) {
        p[0] = uint8_t(50 * l), p[1] = 0, p[2] = 0, p[3] = 255;
    });
    pipe::Sampler& sm = te.tb[0].samp;
    sm.min = sm.mag = abi::PipeFilter::kNearest, sm.mip = abi::PipeMipFilter::kNearest;
    sm.wrap[0] = sm.wrap[1] = abi::PipeWrap::kRepeat;
    te.init();
    // derivatives (2, 2) texels per pixel in x: rho^2 = 8, lambda = 1.5
    const float d = 2.0f / 16;
    float c[4][4] = {{0.25f, 0.25f}, {0.25f + d, 0.25f + d}, {0.25f, 0.25f}, {0.25f + d, 0.25f + d}}, o[4][4];
    te.sample(Op::kTex, TexTarget::k2D, c, o, nullptr, true);
    CHECKM(std::lround(o[0][0] * 255 / 50) == 1, "implicit lambda 1.5: level %g", o[0][0] * 255 / 50);
    const float l15[4] = {1.5f, 1.5f, 1.5f, 1.5f};
    te.sample(Op::kTxl, TexTarget::k2D, c, o, l15);
    CHECKM(std::lround(o[0][0] * 255 / 50) == 1, "explicit lambda 1.5: level %g", o[0][0] * 255 / 50);
}

static void test_frag_conformance() {
    test_conf_mip_nearest();
}
