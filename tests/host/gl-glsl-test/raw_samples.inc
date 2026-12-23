// Devices without samples for texels of some sizes: image commands stay on as long as no format of that size has samples
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
void test_raw_samples() {
    if (!g_fmt_caps) return;
    using F = abi::PipeFmt;
    auto size_of_fmt = [](uint32_t i) { return gpu::pipe::fmt_info(static_cast<F>(i)).compressed || fmt_is_ds(static_cast<F>(i)) ? 0u : texel_bytes(static_cast<F>(i)); };
    const char* const of_images[] = {"GL_ARB_copy_image", "GL_ARB_clear_texture", "GL_ARB_texture_view", "GL_ARB_shader_image_load_store"};
    g_small_dev = false;
    std::string all;
    for (uint32_t scene = 0; scene < 6; ++scene) {
        // 0: none lacks them, 1: 16 bytes, 2: the raw format of 16 bytes only, 3: 16 bytes but a format of a view class,
        // 4: 2 bytes, whose formats libGL then stores in wider ones: clears work, classes have mixed sizes, 5: 16 and 8 bytes
        g_cap_drop.assign(static_cast<size_t>(F::kCount), 0u);
        for (uint32_t i = 1; i < g_cap_drop.size(); ++i) {
            const uint32_t n = size_of_fmt(i);
            const bool keep16 = (scene == 2 && i != uint32_t(F::kR32G32B32A32Uint)) || (scene == 3 && i == uint32_t(F::kR32G32B32A32Float));
            if (scene == 4 ? n == 2 : scene && ((n == 16 && !keep16) || (scene == 5 && n == 8))) g_cap_drop[i] = abi::kFmtCapMultisample;
        }
        const bool on = scene < 2 || scene == 5;
        const int before = g_fail;
        ctx().image_caps = 0u; // found once for a context
        CHECK(glsl_init());
        {
            HwScope hw;
            for (const char* e : of_images) CHECK(listed_ext(e) == (on || (scene == 4 && !std::strcmp(e, "GL_ARB_clear_texture"))));
            const std::string list = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
            if (!scene) all = list;
            CHECK(!on || list == all);
            GLuint t[8], rb, v;
            glGenTextures(8, t), glGenTextures(1, &v), glGenRenderbuffers(1, &rb);
            const float c[4] = {0.5f, -2.0f, 8.0f, 0.25f};
            std::vector<uint32_t> img(64), back(64);
            for (uint32_t i = 0; i < 64; ++i) img[i] = i * 0x01020305u + 0x10203040u;
            if (!on) {
                glBindTexture(GL_TEXTURE_2D, t[0]), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4);
                glBindTexture(GL_TEXTURE_2D, t[1]), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4);
                CHECK_ERR(glCopyImageSubData(t[0], GL_TEXTURE_2D, 0, 0, 0, 0, t[1], GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1), GL_INVALID_OPERATION);
                CHECK_ERR(glClearTexImage(t[0], 0, GL_RGBA, GL_FLOAT, c), scene == 4 ? GL_NO_ERROR : GL_INVALID_OPERATION);
                CHECK_ERR(glTextureView(v, GL_TEXTURE_2D, t[0], GL_RGBA8, 0, 1, 0, 1), GL_INVALID_OPERATION);
            } else {
                // 16 bytes a texel without samples: clear, copy to other formats, within an image, to and from blocks
                auto get = [&](uint32_t i, GLenum f, GLenum ty) { glBindTexture(GL_TEXTURE_2D, t[i]), glGetTexImage(GL_TEXTURE_2D, 0, f, ty, back.data()); };
                for (uint32_t i : {0u, 1u}) glBindTexture(GL_TEXTURE_2D, t[i]), glTexStorage2D(GL_TEXTURE_2D, 1, i ? GL_RGBA32UI : GL_RGBA32F, 4, 4);
                glClearTexImage(t[0], 0, GL_RGBA, GL_FLOAT, c);
                glCopyImageSubData(t[0], GL_TEXTURE_2D, 0, 0, 0, 0, t[1], GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1);
                get(1, GL_RGBA_INTEGER, GL_UNSIGNED_INT);
                for (uint32_t i = 0; i < 16; ++i) CHECK(!memcmp(&back[i * 4], c, 16));
                glBindTexture(GL_TEXTURE_2D, t[1]), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA_INTEGER, GL_UNSIGNED_INT, img.data());
                glCopyImageSubData(t[1], GL_TEXTURE_2D, 0, 0, 0, 0, t[1], GL_TEXTURE_2D, 0, 1, 1, 0, 3, 3, 1);
                get(1, GL_RGBA_INTEGER, GL_UNSIGNED_INT);
                CHECK(!memcmp(&back[60], &img[40], 16) && !memcmp(&back[20], &img[0], 16) && !memcmp(back.data(), img.data(), 64));
                glBindTexture(GL_TEXTURE_2D, t[2]), glTexStorage2D(GL_TEXTURE_2D, 1, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 16, 16);
                glCopyImageSubData(t[1], GL_TEXTURE_2D, 0, 0, 0, 0, t[2], GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1);
                glCopyImageSubData(t[2], GL_TEXTURE_2D, 0, 0, 0, 0, t[0], GL_TEXTURE_2D, 0, 0, 0, 0, 16, 16, 1);
                CHECK_ERR(glTextureView(v, GL_TEXTURE_2D, t[0], GL_RGBA32I, 0, 1, 0, 1), GL_NO_ERROR);
                const std::vector<uint32_t> want = back;
                glBindTexture(GL_TEXTURE_2D, v), glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA_INTEGER, GL_INT, back.data());
                CHECK(back == want && take_err() == GL_NO_ERROR);
                // Samples: every size that has them can be cleared, copied and viewed, the others are refused when made
                auto ms = [&](uint32_t i, GLenum f, bool has) {
                    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[i]);
                    CHECK_ERR(glTexStorage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, f, 4, 4, GL_TRUE), has ? GL_NO_ERROR : GL_INVALID_OPERATION);
                };
                ms(3, GL_RGBA32F, !scene), ms(4, GL_RG32F, scene < 2), ms(5, GL_R32F, true), ms(6, GL_RGBA8, true);
                glBindRenderbuffer(GL_RENDERBUFFER, rb);
                CHECK_ERR(glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA32F, 4, 4), scene ? GL_INVALID_OPERATION : GL_NO_ERROR);
                const struct { uint32_t i; GLenum view; } has[] = {{3, GL_RGBA32UI}, {4, GL_RG32UI}, {5, GL_R32UI}, {6, GL_R32UI}};
                for (const auto& h : has) {
                    if (h.i == 3 ? scene : h.i == 4 && scene == 5) continue;
                    CHECK_ERR(glClearTexImage(t[h.i], 0, GL_RGBA, GL_FLOAT, c), GL_NO_ERROR);
                    GLuint w;
                    glGenTextures(1, &w);
                    CHECK_ERR(glTextureView(w, GL_TEXTURE_2D_MULTISAMPLE, t[h.i], h.view, 0, 1, 0, 1), GL_NO_ERROR);
                    CHECK_ERR(glCopyImageSubData(w, GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, t[h.i], GL_TEXTURE_2D_MULTISAMPLE, 0, 1, 1, 0, 3, 3, 1), GL_NO_ERROR);
                    glDeleteTextures(1, &w);
                }
                CHECK_ERR(glCopyImageSubData(t[6], GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, t[5], GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, 4, 4, 1), GL_NO_ERROR);
                if (scene) { // one sample, which GL_SAMPLES reports for these formats: rendering, queries, fetches, copies, clears
                    GLint n = 0;
                    glGetInternalformativ(GL_TEXTURE_2D_MULTISAMPLE, GL_RGBA32F, GL_SAMPLES, 1, &n);
                    CHECK(n == 1);
                    CHECK_ERR(glRenderbufferStorageMultisample(GL_RENDERBUFFER, 1, GL_RGBA32F, 4, 4), GL_NO_ERROR);
                    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &n);
                    CHECK(n == 1);
                    GLuint one[3], fb;
                    glGenTextures(3, one), glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb);
                    for (uint32_t i = 0; i < 3; ++i) {
                        const GLenum tgt = i == 2 ? GL_TEXTURE_2D_MULTISAMPLE_ARRAY : GL_TEXTURE_2D_MULTISAMPLE;
                        glBindTexture(tgt, one[i]);
                        if (i == 2) CHECK_ERR(glTexImage3DMultisample(tgt, 1, GL_RGBA32F, 4, 4, 3, GL_TRUE), GL_NO_ERROR);
                        else if (i) CHECK_ERR(glTexStorage2DMultisample(tgt, 1, GL_RGBA32F, 4, 4, GL_TRUE), GL_NO_ERROR);
                        else CHECK_ERR(glTexImage2DMultisample(tgt, 1, GL_RGBA32F, 4, 4, GL_TRUE), GL_NO_ERROR);
                        glGetTexLevelParameteriv(tgt, 0, GL_TEXTURE_SAMPLES, &n);
                        CHECK(n == 1);
                    }
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, one[0], 0);
                    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
                    glGetIntegerv(GL_SAMPLES, &n);
                    CHECK(n == 1);
                    glViewport(0, 0, 4, 4);
                    const char* const kFullVs = "#version 150\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0.5, 1); }";
                    const GLuint wr = program(kFullVs, "#version 150\nout vec4 o; void main() { o = vec4(gl_FragCoord.xy * 100.0, -3.0, 7.0); }");
                    const GLuint rd = program(kFullVs, "#version 150\nuniform sampler2DMS s; out vec4 o; void main() { o = texelFetch(s, ivec2(gl_FragCoord.xy), 0); }");
                    const GLuint ra = program(kFullVs, "#version 150\nuniform sampler2DMSArray s; out vec4 o; void main() { o = texelFetch(s, ivec3(gl_FragCoord.xy, 2), 0)"
                                                       " + vec4(textureSize(s).xyzx); }");
                    GLuint vao;
                    glGenVertexArrays(1, &vao), glBindVertexArray(vao);
                    glUseProgram(wr), glDrawArrays(GL_TRIANGLES, 0, 3);
                    CHECK_ERR(glClearTexImage(one[1], 0, GL_RGBA, GL_FLOAT, c), GL_NO_ERROR);
                    CHECK_ERR(glCopyImageSubData(one[0], GL_TEXTURE_2D_MULTISAMPLE, 0, 1, 1, 0, one[1], GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, 2, 3, 1), GL_NO_ERROR);
                    CHECK_ERR(glCopyImageSubData(one[1], GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, one[2], GL_TEXTURE_2D_MULTISAMPLE_ARRAY, 0, 0, 0, 2, 4, 4, 1), GL_NO_ERROR);
                    CHECK_ERR(glCopyImageSubData(one[1], GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, t[0], GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1), GL_INVALID_OPERATION);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[0], 0);
                    std::vector<float> px(64);
                    for (uint32_t pass = 0; pass < 2; ++pass) {
                        glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, pass ? 0 : one[1]), glUseProgram(pass ? ra : rd), glDrawArrays(GL_TRIANGLES, 0, 3);
                        glReadPixels(0, 0, 4, 4, GL_RGBA, GL_FLOAT, px.data());
                        for (uint32_t i = 0; i < 16; ++i) {
                            const uint32_t x = i % 4, y = i / 4;
                            const bool in = x < 2 && y < 3;
                            const float want[4] = {in ? 150.0f + 100.0f * float(x) : c[0], in ? 150.0f + 100.0f * float(y) : c[1], in ? -3.0f : c[2], in ? 7.0f : c[3]};
                            const float add[4] = {4, 4, 3, 4};
                            for (uint32_t k = 0; k < 4; ++k) CHECK(px[i * 4 + k] == want[k] + (pass ? add[k] : 0.0f));
                        }
                    }
                    glUseProgram(0), glBindVertexArray(0), glBindFramebuffer(GL_FRAMEBUFFER, 0);
                    glDeleteProgram(wr), glDeleteProgram(rd), glDeleteProgram(ra), glDeleteVertexArrays(1, &vao);
                    glDeleteTextures(3, one), glDeleteFramebuffers(1, &fb);
                }
                // Between images with and without samples, blocks among them
                glBindTexture(GL_TEXTURE_2D, t[7]), glTexStorage2D(GL_TEXTURE_2D, 1, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 16, 16);
                if (scene < 2) {
                    CHECK_ERR(glCopyImageSubData(t[4], GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, t[7], GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1), GL_INVALID_OPERATION);
                    CHECK_ERR(glCopyImageSubData(t[7], GL_TEXTURE_2D, 0, 0, 0, 0, t[4], GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, 16, 16, 1), GL_INVALID_OPERATION);
                }
                if (!scene) {
                    CHECK_ERR(glCopyImageSubData(t[3], GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, t[2], GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1), GL_INVALID_OPERATION);
                    CHECK_ERR(glCopyImageSubData(t[3], GL_TEXTURE_2D_MULTISAMPLE, 0, 0, 0, 0, t[0], GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1), GL_INVALID_OPERATION);
                }
            }
            glBindTexture(GL_TEXTURE_2D, 0), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0), glBindRenderbuffer(GL_RENDERBUFFER, 0);
            glDeleteTextures(8, t), glDeleteTextures(1, &v), glDeleteRenderbuffers(1, &rb), flush_cs();
            CHECK(take_err() == GL_NO_ERROR && !g_bad_samples);
        }
        if (g_fail != before) std::printf("  in scene %u of test_raw_samples\n", scene);
        glsl_shutdown();
    }
    ctx().image_caps = 0u, g_cap_drop.clear();
}
