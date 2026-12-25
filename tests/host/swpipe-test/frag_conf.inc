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

// GL 4.6 section 17.3.6: signed normalized buffers clamp source, destination and the blend factors to [-1, 1]
static void test_conf_snorm_blend() {
    Scene sc(4, 4, PipeFmt::kR8G8B8A8Snorm);
    sc.shaders(vs_pass(0), fs_const(0.25f, 0.25f, 0.25f, -1.0f));
    sc.verts({-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1}, 1);
    sc.clear(0.25f, 0.25f, 0.25f, 0.25f);
    const int8_t d0 = static_cast<int8_t>(px(sc.st.color[0], 1, 1)[0]);
    pipe::Blend& b = sc.st.blend[0];
    b.enable = true;
    b.src_rgb = abi::PipeBlendFactor::kOne, b.dst_rgb = abi::PipeBlendFactor::kOneMinusSrcAlpha, b.eq_rgb = abi::PipeBlendEq::kAdd;
    b.src_a = abi::PipeBlendFactor::kOne, b.dst_a = abi::PipeBlendFactor::kZero, b.eq_a = abi::PipeBlendEq::kAdd;
    sc.draw(abi::PipePrim::kTriangles, 3);
    // 1 - (-1) = 2 clamps to 1: 0.25 + d
    const float e = 0.25f + d0 / 127.0f;
    const int8_t* p = reinterpret_cast<const int8_t*>(px(sc.st.color[0], 1, 1));
    CHECKM(p[0] == std::lround(e * 127) && p[3] == -127, "snorm blend %d %d, expect %ld -127", p[0], p[3], std::lround(e * 127));
}

// GL 4.6 section 8.14.1, equation 8.6: the sampler's and the shader's bias are clamped together to the limit
static void test_conf_lod_bias_limit() {
    vreset();
    TexEnv te;
    te.tb[0].tex = mktex(PipeFmt::kR8G8B8A8Unorm, abi::PipeTexTarget::k2D, 64, 64, 1, 7, [](uint32_t l, uint32_t, uint32_t, uint32_t, uint8_t* p) {
        p[0] = uint8_t(30 * l), p[1] = 0, p[2] = 0, p[3] = 255;
    });
    pipe::Sampler& sm = te.tb[0].samp;
    sm.min = sm.mag = abi::PipeFilter::kNearest, sm.mip = abi::PipeMipFilter::kNearest;
    sm.max_lod_bias = 2.0f;
    // lambda base 0 (one texel per pixel) and 4 (16 texels per pixel); sampler bias, shader bias, level
    static const float kCases[][4] = {{1.0f / 64, 1.0f, 2.0f, 2}, {1.0f / 64, 0.5f, 1.0f, 1}, {16.0f / 64, -1.0f, -3.0f, 2}, {16.0f / 64, 3.0f, -4.0f, 3}};
    for (const auto& k : kCases) {
        sm.lod_bias = k[1];
        te.init();
        const float d = k[0];
        float c[4][4] = {{0.25f, 0.25f}, {0.25f + d, 0.25f}, {0.25f, 0.25f + d}, {0.25f + d, 0.25f + d}}, o[4][4];
        const float b[4] = {k[2], k[2], k[2], k[2]};
        te.sample(Op::kTxb, TexTarget::k2D, c, o, b, true);
        CHECKM(std::lround(o[0][0] * 255 / 30) == std::lround(k[3]), "lambda base %g, biases %g + %g limited to 2: level %g, expected %g",
               k[0] == 1.0f / 64 ? 0.0 : 4.0, k[1], k[2], o[0][0] * 255 / 30, k[3]);
    }
}

// GL 4.6 compatibility section 17.3.2: the alpha test compares in m bits of at least the target's alpha bits; 8 at
// least, as common hardware, also for targets without alpha
static void test_conf_alpha_test_bits() {
    CHECK(sw::alpha_test_steps(PipeFmt::kB5G6R5Unorm) == 255.0f);
    CHECK(sw::alpha_test_steps(PipeFmt::kB5G5R5A1Unorm) == 255.0f);
    CHECK(sw::alpha_test_steps(PipeFmt::kR8G8B8A8Snorm) == -127.0f);
    CHECK(sw::alpha_test_steps(PipeFmt::kR16G16B16A16Unorm) == 65535.0f);
    CHECK(sw::alpha_test_steps(PipeFmt::kR32G32B32A32Float) == 0.0f);
}

static void test_frag_conformance() {
    test_conf_alpha_test_bits();
    test_conf_mip_nearest();
    test_conf_lod_bias_limit();
    test_conf_snorm_blend();
}
