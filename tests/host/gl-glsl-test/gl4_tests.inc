// OpenGL 4.x extensions: included by gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
bool listed_ext(const char* name) {
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i)
        if (!strcmp(reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))), name)) return true;
    return false;
}
// Runs as on a pipe driver: images of framebuffer objects are rendered into directly
struct HwScope {
    uint32_t caps = ctx().caps;
    HwScope() {
        ctx().caps |= abi::kDrmCapPipeHw, ctx().extensions.release(), state_changed(kSgAll);
        storage_limits(const_cast<gpu::shader::glsl::Options&>(glsl_options())); // images need formats in their own size
    }
    ~HwScope() { ctx().caps = caps, ctx().extensions.release(), state_changed(kSgAll); }
};
#define CHECK_ERR(call, want)                                                          \
    do {                                                                               \
        call;                                                                          \
        const GLenum e_ = take_err();                                                  \
        if (e_ != GLenum(want)) std::printf("  %s: error %04x want %04x\n", #call, e_, unsigned(want)); \
        CHECK(e_ == GLenum(want));                                                     \
    } while (0)

void test_ifmt_queries() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_internalformat_query") && listed_ext("GL_ARB_internalformat_query2"));
    auto q = [](GLenum tgt, GLenum f, GLenum p) {
        GLint v = -7;
        GLint64 w = -7;
        glGetInternalformativ(tgt, f, p, 1, &v);
        glGetInternalformati64v(tgt, f, p, 1, &w);
        if (take_err() != GL_NO_ERROR) std::printf("  query %04x %04x %04x fails\n", tgt, f, p), ++g_fail;
        CHECK(v == w || p == GL_MAX_COMBINED_DIMENSIONS);
        return w;
    };
    GLint maxs = 0, v[8], n;
    glGetIntegerv(GL_MAX_SAMPLES, &maxs);
    n = static_cast<GLint>(q(GL_RENDERBUFFER, GL_RGBA8, GL_NUM_SAMPLE_COUNTS));
    glGetInternalformativ(GL_RENDERBUFFER, GL_RGBA8, GL_SAMPLES, 8, v);
    CHECK(n >= 1 && n <= 8 && v[0] == maxs);
    for (int i = 1; i < n; ++i) CHECK(v[i] < v[i - 1]);
    v[0] = v[1] = 77;
    glGetInternalformativ(GL_RENDERBUFFER, GL_RGBA8, GL_SAMPLES, 0, v);
    glGetInternalformativ(GL_TEXTURE_2D, GL_RGBA8, GL_SAMPLES, 2, v);
    CHECK(v[0] == 77 && v[1] == 77 && take_err() == GL_NO_ERROR);
    CHECK_ERR(glGetInternalformativ(GL_TEXTURE_CUBE_MAP_POSITIVE_X, GL_RGBA8, GL_SAMPLES, 1, v), GL_INVALID_ENUM);
    CHECK_ERR(glGetInternalformativ(GL_TEXTURE_2D, GL_RGBA8, GL_TEXTURE_MIN_FILTER, 1, v), GL_INVALID_ENUM);
    CHECK_ERR(glGetInternalformativ(GL_TEXTURE_2D, GL_RGBA8, GL_INTERNALFORMAT_SUPPORTED, -1, v), GL_INVALID_VALUE);
    CHECK(q(GL_TEXTURE_2D, GL_RGBA8, GL_INTERNALFORMAT_SUPPORTED) == GL_TRUE);
    CHECK(q(GL_TEXTURE_2D, GL_TEXTURE_2D, GL_INTERNALFORMAT_SUPPORTED) == GL_FALSE);
    CHECK(q(GL_TEXTURE_2D, GL_RGBA16F, GL_INTERNALFORMAT_PREFERRED) == GL_RGBA16F);
    CHECK(q(GL_TEXTURE_2D, GL_RGB10_A2, GL_INTERNALFORMAT_GREEN_SIZE) == 10 && q(GL_TEXTURE_2D, GL_RGB10_A2, GL_INTERNALFORMAT_ALPHA_SIZE) == 2);
    CHECK(q(GL_TEXTURE_2D, GL_R32I, GL_INTERNALFORMAT_RED_TYPE) == GL_INT && q(GL_TEXTURE_2D, GL_R32I, GL_INTERNALFORMAT_GREEN_SIZE) == 0);
    CHECK(q(GL_TEXTURE_2D, GL_DEPTH24_STENCIL8, GL_INTERNALFORMAT_DEPTH_SIZE) == 24 && q(GL_TEXTURE_2D, GL_DEPTH24_STENCIL8, GL_INTERNALFORMAT_STENCIL_SIZE) == 8);
    GLint mt = 0, mc = 0, ml = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &mt), glGetIntegerv(GL_MAX_CUBE_MAP_TEXTURE_SIZE, &mc), glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &ml);
    CHECK(q(GL_TEXTURE_2D, GL_RGBA8, GL_MAX_WIDTH) == mt && q(GL_TEXTURE_2D, GL_RGBA8, GL_MAX_DEPTH) == 0);
    CHECK(q(GL_TEXTURE_CUBE_MAP, GL_RGBA8, GL_MAX_COMBINED_DIMENSIONS) == GLint64{mc} * mc * 6);
    CHECK(q(GL_TEXTURE_2D_ARRAY, GL_RGBA8, GL_MAX_LAYERS) == ml && q(GL_TEXTURE_2D_ARRAY, GL_RGBA8, GL_MAX_COMBINED_DIMENSIONS) == GLint64{mt} * mt * ml);
    CHECK(q(GL_TEXTURE_2D, GL_RGBA8, GL_COLOR_RENDERABLE) == GL_TRUE && q(GL_TEXTURE_2D, GL_DEPTH_COMPONENT24, GL_COLOR_RENDERABLE) == GL_FALSE);
    CHECK(q(GL_TEXTURE_2D, GL_RGBA8UI, GL_FRAMEBUFFER_BLEND) == GL_NONE && q(GL_TEXTURE_2D, GL_RGBA8, GL_FRAMEBUFFER_BLEND) == GL_FULL_SUPPORT);
    CHECK(q(GL_TEXTURE_2D, GL_RGBA8UI, GL_TEXTURE_IMAGE_FORMAT) == GL_RGBA_INTEGER && q(GL_TEXTURE_2D, GL_RGBA8UI, GL_READ_PIXELS_TYPE) == GL_UNSIGNED_BYTE);
    CHECK(q(GL_TEXTURE_2D, GL_SRGB8_ALPHA8, GL_COLOR_ENCODING) == GL_SRGB && q(GL_TEXTURE_2D, GL_RGBA8, GL_COLOR_ENCODING) == GL_LINEAR);
    CHECK(q(GL_TEXTURE_2D, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_TEXTURE_COMPRESSED) == GL_TRUE);
    CHECK(q(GL_TEXTURE_2D, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_TEXTURE_COMPRESSED_BLOCK_SIZE) == 16 && q(GL_TEXTURE_2D, GL_RGBA8, GL_TEXTURE_COMPRESSED_BLOCK_SIZE) == 0);
    CHECK(q(GL_TEXTURE_BUFFER, GL_R32F, GL_INTERNALFORMAT_SUPPORTED) == GL_TRUE && q(GL_TEXTURE_BUFFER, GL_DEPTH_COMPONENT24, GL_INTERNALFORMAT_SUPPORTED) == GL_FALSE);
    CHECK(q(GL_TEXTURE_2D, GL_RGBA32UI, GL_FILTER) == GL_NONE && q(GL_TEXTURE_2D, GL_RGBA32F, GL_FILTER) == GL_FULL_SUPPORT);
}

void test_clear_texture() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_clear_texture") == g_fmt_caps);
    if (!g_fmt_caps) return;
    GLuint t[4];
    glGenTextures(4, t);
    const uint8_t c[4] = {10, 20, 30, 40};
    uint8_t px[8 * 8 * 6 * 4];
    CHECK_ERR(glClearTexImage(0, 0, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    CHECK_ERR(glClearTexImage(t[0], 0, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    glBindTexture(GL_TEXTURE_2D, t[0]);
    CHECK_ERR(glClearTexImage(t[0], 0, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glClearTexImage(t[0], 0, GL_RGBA, GL_UNSIGNED_BYTE, c);
    glClearTexImage(t[0], 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    glClearTexSubImage(t[0], 0, 2, 3, 0, 4, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK(take_err() == GL_NO_ERROR);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (int i = 0; i < 64; ++i) {
        const bool in = i % 8 >= 2 && i % 8 < 6 && i / 8 >= 3 && i / 8 < 5;
        const uint8_t z[4] = {};
        if (memcmp(px + i * 4, in ? z : c, 4)) std::printf("  texel %d: %u %u %u %u\n", i, px[i * 4], px[i * 4 + 1], px[i * 4 + 2], px[i * 4 + 3]);
        CHECK(!memcmp(px + i * 4, in ? z : c, 4));
    }
    glGetTexImage(GL_TEXTURE_2D, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(!memcmp(px + 60, c, 4));
    CHECK_ERR(glClearTexImage(t[0], 2, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    CHECK_ERR(glClearTexSubImage(t[0], 0, 5, 0, 0, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    CHECK_ERR(glClearTexSubImage(t[0], 0, -1, 0, 0, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    CHECK_ERR(glClearTexSubImage(t[0], 0, 0, 0, 1, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    CHECK_ERR(glClearTexImage(t[0], 0, GL_DEPTH_COMPONENT, GL_FLOAT, c), GL_INVALID_OPERATION);
    CHECK_ERR(glClearTexImage(t[0], 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    CHECK_ERR(glClearTexImage(t[0], 0, GL_RGBA, GL_TEXTURE_2D, c), GL_INVALID_ENUM);
    // Every storage size: one, two, four, eight and sixteen bytes; three components keep alpha 1
    struct F { GLenum ifmt, fmt, type; uint32_t v[4]; int n; };
    const float f1[4] = {0.5f, -2.0f, 8.0f, 0.25f};
    F fm[] = {{GL_R8, GL_RED, GL_UNSIGNED_BYTE, {0xc3}, 1}, {GL_RG8, GL_RG, GL_UNSIGNED_BYTE, {0xa1b2}, 2}, {GL_R16UI, GL_RED_INTEGER, GL_UNSIGNED_SHORT, {0x1234}, 2},
              {GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, {0x9abcdef1}, 4}, {GL_RGB9_E5, GL_RGB, GL_UNSIGNED_INT_5_9_9_9_REV, {0x64020100}, 4},
              {GL_RGBA16I, GL_RGBA_INTEGER, GL_SHORT, {0x80017fff, 0x00020003}, 8}, {GL_RGBA32F, GL_RGBA, GL_FLOAT, {}, 16}, {GL_RG32UI, GL_RG_INTEGER, GL_UNSIGNED_INT, {0xdeadbeef, 7}, 8},
              {GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, {0x80402010}, 4}, {GL_LUMINANCE8, GL_LUMINANCE, GL_UNSIGNED_BYTE, {0x5a}, 1}, {GL_RGB8, GL_RGBA, GL_UNSIGNED_BYTE, {0xff302010}, 4}};
    memcpy(fm[6].v, f1, 16);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (const F& f : fm) {
        glBindTexture(GL_TEXTURE_2D, t[1]);
        glTexImage2D(GL_TEXTURE_2D, 0, GLint(f.ifmt), 5, 3, 0, f.fmt, f.type, nullptr);
        glClearTexImage(t[1], 0, f.fmt, f.type, nullptr);
        glClearTexSubImage(t[1], 0, 1, 1, 0, 4, 2, 1, f.fmt, f.type, f.v);
        glGetTexImage(GL_TEXTURE_2D, 0, f.fmt, f.type, px);
        CHECK(take_err() == GL_NO_ERROR);
        const uint8_t z[16] = {};
        if (memcmp(px + 14 * f.n, f.v, size_t(f.n))) std::printf("  format %04x: %02x %02x %02x %02x\n", f.ifmt, px[14 * f.n], px[14 * f.n + 1], px[14 * f.n + 2], px[14 * f.n + 3]);
        CHECK(!memcmp(px + 14 * f.n, f.v, size_t(f.n)) && !memcmp(px + 6 * f.n, f.v, size_t(f.n)));
        CHECK(!memcmp(px, z, f.ifmt == GL_RGB8 ? 3u : size_t(f.n)) && !memcmp(px + 5 * f.n, z, f.ifmt == GL_RGB8 ? 3u : size_t(f.n)));
    }
    // Depth and stencil together
    const uint32_t ds = 0x80000042u;
    uint32_t dpx[16];
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, 4, 4, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr);
    glClearTexImage(t[1], 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, &ds);
    CHECK(take_err() == GL_NO_ERROR);
    glClearTexSubImage(t[1], 0, 0, 0, 0, 2, 2, 1, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, dpx);
    CHECK(dpx[0] == 0u && dpx[5] == 0u && dpx[2] == ds && dpx[15] == ds);
    const float one = 1.0f;
    CHECK_ERR(glClearTexImage(t[1], 0, GL_DEPTH_COMPONENT, GL_FLOAT, &one), GL_INVALID_OPERATION);
    // Faces of a cube map and layers of arrays
    glBindTexture(GL_TEXTURE_CUBE_MAP, t[2]);
    for (GLenum f = 0; f < 5; ++f) glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK_ERR(glClearTexImage(t[2], 0, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    CHECK_ERR(glClearTexSubImage(t[2], 0, 0, 0, 3, 4, 4, 2, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_NO_ERROR);
    glTexImage2D(GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glClearTexSubImage(t[2], 0, 1, 1, 4, 1, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK(take_err() == GL_NO_ERROR);
    glGetTexImage(GL_TEXTURE_CUBE_MAP_NEGATIVE_Y, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(!memcmp(px, c, 4) && !memcmp(px + 20, c, 4));
    glGetTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_Z, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(!memcmp(px, c, 4) && !px[20] && !px[23]);
    glBindTexture(GL_TEXTURE_1D_ARRAY, t[3]);
    glTexImage2D(GL_TEXTURE_1D_ARRAY, 0, GL_RGBA8, 4, 5, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glClearTexImage(t[3], 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glClearTexSubImage(t[3], 0, 1, 2, 0, 2, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    CHECK(take_err() == GL_NO_ERROR);
    glGetTexImage(GL_TEXTURE_1D_ARRAY, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(!memcmp(px + (2 * 4 + 1) * 4, c, 4) && !memcmp(px + (3 * 4 + 2) * 4, c, 4) && !px[(1 * 4 + 1) * 4] && !px[(2 * 4) * 4] && !px[(4 * 4 + 1) * 4]);
    CHECK_ERR(glClearTexSubImage(t[3], 0, 0, 4, 0, 1, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    // Compressed images do not clear
    glBindTexture(GL_TEXTURE_2D, t[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK_ERR(glClearTexImage(t[1], 0, GL_RGBA, GL_UNSIGNED_BYTE, c), GL_INVALID_OPERATION);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_2D, 0), glBindTexture(GL_TEXTURE_CUBE_MAP, 0), glBindTexture(GL_TEXTURE_1D_ARRAY, 0);
    glDeleteTextures(4, t);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_get_sub_image() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_get_texture_sub_image"));
    GLuint t[4], pbo;
    glGenTextures(4, t), glGenBuffers(1, &pbo);
    std::vector<uint8_t> img(8 * 8 * 4 * 4), px(4096, 0xee);
    for (size_t i = 0; i < img.size(); ++i) img[i] = static_cast<uint8_t>(i * 7 + i / 256);
    CHECK_ERR(glGetTextureSubImage(0, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 4096, px.data()), GL_INVALID_OPERATION);
    glBindTexture(GL_TEXTURE_3D, t[0]);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 8, 8, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.data());
    glGetTextureSubImage(t[0], 0, 2, 1, 1, 3, 4, 2, GL_RGBA, GL_UNSIGNED_BYTE, 3 * 4 * 2 * 4, px.data());
    CHECK(take_err() == GL_NO_ERROR);
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 4; ++y) CHECK(!memcmp(&px[size_t((z * 4 + y) * 12)], &img[size_t((((z + 1) * 8 + y + 1) * 8 + 2) * 4)], 12));
    CHECK_ERR(glGetTextureSubImage(t[0], 0, 2, 1, 1, 3, 4, 2, GL_RGBA, GL_UNSIGNED_BYTE, 95, px.data()), GL_INVALID_OPERATION);
    CHECK_ERR(glGetTextureSubImage(t[0], 0, 6, 1, 1, 3, 4, 2, GL_RGBA, GL_UNSIGNED_BYTE, 4096, px.data()), GL_INVALID_VALUE);
    CHECK_ERR(glGetTextureSubImage(t[0], 0, 0, 0, 3, 3, 4, 2, GL_RGBA, GL_UNSIGNED_BYTE, 4096, px.data()), GL_INVALID_VALUE);
    CHECK_ERR(glGetTextureSubImage(t[0], -1, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 4096, px.data()), GL_INVALID_VALUE);
    CHECK_ERR(glGetTextureSubImage(t[0], 1, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 4096, px.data()), GL_INVALID_VALUE);
    CHECK_ERR(glGetTextureSubImage(t[0], 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_TEXTURE_2D, 4096, px.data()), GL_INVALID_ENUM);
    CHECK_ERR(glGetTextureSubImage(t[0], 0, 0, 0, 0, 1, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, 4096, px.data()), GL_INVALID_OPERATION);
    CHECK_ERR(glGetTextureSubImage(t[0], 0, 0, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 0, px.data()), GL_NO_ERROR);
    // Pack state, and a pixel pack buffer
    glPixelStorei(GL_PACK_ROW_LENGTH, 5), glPixelStorei(GL_PACK_IMAGE_HEIGHT, 3), glPixelStorei(GL_PACK_SKIP_PIXELS, 1), glPixelStorei(GL_PACK_SKIP_IMAGES, 1);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
    std::vector<uint8_t> fill(1024, 0x11);
    glBufferData(GL_PIXEL_PACK_BUFFER, 1024, fill.data(), GL_STREAM_READ);
    glGetTextureSubImage(t[0], 0, 4, 4, 2, 2, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, 1024 - 16, reinterpret_cast<void*>(16));
    CHECK(take_err() == GL_NO_ERROR);
    glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, 1024, px.data());
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 2; ++y) CHECK(!memcmp(&px[size_t(16 + (((z + 1) * 3 + y) * 5 + 1) * 4)], &img[size_t((((z + 2) * 8 + y + 4) * 8 + 4) * 4)], 8));
    CHECK(px[16 + 3 * 5 * 4 + 3] == 0x11 && px[16] == 0x11);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0), glPixelStorei(GL_PACK_IMAGE_HEIGHT, 0), glPixelStorei(GL_PACK_SKIP_PIXELS, 0), glPixelStorei(GL_PACK_SKIP_IMAGES, 0);
    CHECK_ERR(glGetTextureSubImage(t[0], 0, 0, 0, 0, 8, 8, 4, GL_RGBA, GL_UNSIGNED_BYTE, 4096, reinterpret_cast<void*>(16)), GL_INVALID_OPERATION);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    // Faces of cube maps, rows of 1D arrays
    glBindTexture(GL_TEXTURE_CUBE_MAP, t[1]);
    for (GLenum f = 0; f < 6; ++f) {
        if (f == 5) CHECK_ERR(glGetTextureSubImage(t[1], 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 4096, px.data()), GL_INVALID_OPERATION);
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, &img[f * 64]);
    }
    glGetTextureSubImage(t[1], 0, 1, 2, 2, 2, 2, 3, GL_RGBA, GL_UNSIGNED_BYTE, 4096, px.data());
    CHECK(take_err() == GL_NO_ERROR);
    for (int z = 0; z < 3; ++z) CHECK(!memcmp(&px[size_t(z * 16 + 8)], &img[size_t((z + 2) * 64 + (3 * 4 + 1) * 4)], 8));
    glBindTexture(GL_TEXTURE_1D_ARRAY, t[2]);
    glTexImage2D(GL_TEXTURE_1D_ARRAY, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.data());
    glGetTextureSubImage(t[2], 0, 3, 2, 0, 2, 5, 1, GL_RGBA, GL_UNSIGNED_BYTE, 4096, px.data());
    CHECK(take_err() == GL_NO_ERROR);
    for (int y = 0; y < 5; ++y) CHECK(!memcmp(&px[size_t(y * 8)], &img[size_t(((y + 2) * 8 + 3) * 4)], 8));
    // Compressed: blocks, and decoded texels
    glBindTexture(GL_TEXTURE_2D_ARRAY, t[3]);
    glCompressedTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 12, 8, 2, 0, 16 * 6 * 2, img.data());
    glGetCompressedTextureSubImage(t[3], 0, 4, 0, 1, 8, 8, 1, 64, px.data());
    CHECK(take_err() == GL_NO_ERROR);
    for (int y = 0; y < 2; ++y) CHECK(!memcmp(&px[size_t(y * 32)], &img[size_t((6 + y * 3 + 1) * 16)], 32));
    CHECK_ERR(glGetCompressedTextureSubImage(t[3], 0, 4, 0, 1, 8, 8, 1, 63, px.data()), GL_INVALID_OPERATION);
    CHECK_ERR(glGetCompressedTextureSubImage(t[3], 0, 2, 0, 1, 8, 8, 1, 4096, px.data()), GL_INVALID_VALUE);
    CHECK_ERR(glGetCompressedTextureSubImage(t[3], 0, 4, 0, 1, 6, 8, 1, 4096, px.data()), GL_INVALID_VALUE);
    CHECK_ERR(glGetCompressedTextureSubImage(t[0], 0, 4, 0, 1, 4, 4, 1, 4096, px.data()), GL_INVALID_OPERATION);
    std::vector<uint8_t> all(12 * 8 * 2 * 4);
    glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_UNSIGNED_BYTE, all.data());
    glGetTextureSubImage(t[3], 0, 3, 2, 0, 6, 5, 2, GL_RGBA, GL_UNSIGNED_BYTE, 4096, px.data());
    CHECK(take_err() == GL_NO_ERROR);
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 5; ++y) CHECK(!memcmp(&px[size_t((z * 5 + y) * 24)], &all[size_t(((z * 8 + y + 2) * 12 + 3) * 4)], 24));
    glBindTexture(GL_TEXTURE_3D, 0), glBindTexture(GL_TEXTURE_CUBE_MAP, 0), glBindTexture(GL_TEXTURE_1D_ARRAY, 0), glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glDeleteTextures(4, t), glDeleteBuffers(1, &pbo);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_copy_image() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_copy_image") == g_fmt_caps);
    if (!g_fmt_caps) return;
    GLuint t[6], rb[2], fb;
    glGenTextures(6, t), glGenRenderbuffers(2, rb), glGenFramebuffers(1, &fb);
    auto make = [&](int i, GLenum tgt, GLenum ifmt, int w, int h, int d, GLenum f, GLenum ty, const void* p) {
        glBindTexture(tgt, t[i]);
        glTexParameteri(tgt, GL_TEXTURE_MAX_LEVEL, 0);
        if (tgt == GL_TEXTURE_2D) glTexImage2D(tgt, 0, GLint(ifmt), w, h, 0, f, ty, p);
        else glTexImage3D(tgt, 0, GLint(ifmt), w, h, d, 0, f, ty, p);
        glBindTexture(tgt, 0);
        CHECK(take_err() == GL_NO_ERROR);
    };
    std::vector<uint32_t> img(16 * 16 * 4), back(16 * 16 * 4);
    for (size_t i = 0; i < img.size(); ++i) img[i] = static_cast<uint32_t>(i * 0x01020305u + 0x10203040u);
    auto read = [&](int i, GLenum tgt, GLenum f, GLenum ty) {
        glBindTexture(tgt, t[i]);
        glGetTexImage(tgt, 0, f, ty, back.data());
        glBindTexture(tgt, 0);
        CHECK(take_err() == GL_NO_ERROR);
    };
    // Bits of RGBA8 as R32UI and back
    make(0, GL_TEXTURE_2D, GL_RGBA8, 16, 16, 1, GL_RGBA, GL_UNSIGNED_BYTE, img.data());
    make(1, GL_TEXTURE_2D, GL_R32UI, 16, 16, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
    make(2, GL_TEXTURE_2D_ARRAY, GL_RGBA8, 16, 16, 4, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    make(3, GL_TEXTURE_2D, GL_RG16F, 16, 16, 1, GL_RG, GL_HALF_FLOAT, nullptr);
    glCopyImageSubData(t[0], GL_TEXTURE_2D, 0, 0, 0, 0, t[1], GL_TEXTURE_2D, 0, 0, 0, 0, 16, 16, 1);
    CHECK(take_err() == GL_NO_ERROR);
    read(1, GL_TEXTURE_2D, GL_RED_INTEGER, GL_UNSIGNED_INT);
    CHECK(!memcmp(back.data(), img.data(), 1024));
    glCopyImageSubData(t[1], GL_TEXTURE_2D, 0, 4, 5, 0, t[2], GL_TEXTURE_2D_ARRAY, 0, 1, 2, 3, 3, 2, 1);
    CHECK(take_err() == GL_NO_ERROR);
    read(2, GL_TEXTURE_2D_ARRAY, GL_RGBA, GL_UNSIGNED_BYTE);
    CHECK(back[(3 * 16 + 2) * 16 + 1] == img[5 * 16 + 4] && back[(3 * 16 + 3) * 16 + 3] == img[6 * 16 + 6]);
    glCopyImageSubData(t[1], GL_TEXTURE_2D, 0, 0, 0, 0, t[3], GL_TEXTURE_2D, 0, 0, 0, 0, 16, 16, 1);
    read(3, GL_TEXTURE_2D, GL_RG, GL_HALF_FLOAT);
    CHECK(back[0] == img[0] && back[100] == img[100]);
    // Within one image, regions overlapping
    glCopyImageSubData(t[0], GL_TEXTURE_2D, 0, 0, 0, 0, t[0], GL_TEXTURE_2D, 0, 1, 1, 0, 15, 15, 1);
    read(0, GL_TEXTURE_2D, GL_RGBA, GL_UNSIGNED_BYTE);
    CHECK(back[0] == img[0] && back[17] == img[0] && back[255] == img[14 * 16 + 14]);
    // Renderbuffers store more components than their format has
    glBindRenderbuffer(GL_RENDERBUFFER, rb[0]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_R32UI, 16, 16);
    glBindRenderbuffer(GL_RENDERBUFFER, rb[1]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 16, 16);
    glCopyImageSubData(t[1], GL_TEXTURE_2D, 0, 0, 0, 0, rb[0], GL_RENDERBUFFER, 0, 0, 0, 0, 16, 16, 1);
    glCopyImageSubData(rb[0], GL_RENDERBUFFER, 0, 0, 0, 0, rb[1], GL_RENDERBUFFER, 0, 0, 0, 0, 16, 16, 1);
    CHECK(take_err() == GL_NO_ERROR);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[1]);
    glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
    CHECK(!memcmp(back.data(), img.data(), 1024));
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
    glReadPixels(0, 0, 16, 16, GL_RED_INTEGER, GL_UNSIGNED_INT, back.data());
    CHECK(!memcmp(back.data(), img.data(), 1024) && take_err() == GL_NO_ERROR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    // Compressed blocks as texels of 128 bits, and between compressed images
    make(4, GL_TEXTURE_2D, GL_RGBA32UI, 4, 4, 1, GL_RGBA_INTEGER, GL_UNSIGNED_INT, img.data());
    glBindTexture(GL_TEXTURE_2D, t[5]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 14, 16, 0, 256, img.data() + 64);
    CHECK_ERR(glCopyImageSubData(t[4], GL_TEXTURE_2D, 0, 1, 0, 0, t[5], GL_TEXTURE_2D, 0, 4, 4, 0, 3, 2, 1), GL_NO_ERROR);
    glGetCompressedTexImage(GL_TEXTURE_2D, 0, back.data());
    CHECK(!memcmp(&back[(4 + 1) * 4], &img[4], 48) && !memcmp(&back[(8 + 1) * 4], &img[20], 48) && !memcmp(back.data(), &img[64], 80));
    CHECK_ERR(glCopyImageSubData(t[5], GL_TEXTURE_2D, 0, 8, 4, 0, t[4], GL_TEXTURE_2D, 0, 0, 3, 0, 6, 4, 1), GL_NO_ERROR);
    read(4, GL_TEXTURE_2D, GL_RGBA_INTEGER, GL_UNSIGNED_INT);
    CHECK(!memcmp(&back[12 * 4], &img[8], 32) && !memcmp(&back[14 * 4], &img[14 * 4], 32));
    glCopyImageSubData(t[5], GL_TEXTURE_2D, 0, 0, 4, 0, t[5], GL_TEXTURE_2D, 0, 4, 8, 0, 8, 8, 1);
    CHECK(take_err() == GL_NO_ERROR);
    // Depth
    const float z = 0.625f;
    for (int i : {0, 1}) make(i, GL_TEXTURE_2D, GL_DEPTH_COMPONENT24, 4, 4, 1, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glClearTexImage(t[0], 0, GL_DEPTH_COMPONENT, GL_FLOAT, &z);
    glCopyImageSubData(t[0], GL_TEXTURE_2D, 0, 0, 0, 0, t[1], GL_TEXTURE_2D, 0, 1, 1, 0, 2, 2, 1);
    read(1, GL_TEXTURE_2D, GL_DEPTH_COMPONENT, GL_FLOAT);
    float zb[16];
    memcpy(zb, back.data(), 64);
    CHECK(feq(zb[5], z) && feq(zb[10], z) && zb[0] == 0.0f);
    // Errors
#define COPY(a, at, b, bt, sx, sy, dx, w, h) glCopyImageSubData(a, at, 0, sx, sy, 0, b, bt, 0, dx, 0, 0, w, h, 1)
    CHECK_ERR(COPY(0, GL_TEXTURE_2D, t[1], GL_TEXTURE_2D, 0, 0, 0, 1, 1), GL_INVALID_VALUE);
    CHECK_ERR(COPY(t[0], GL_TEXTURE_2D, 9999, GL_TEXTURE_2D, 0, 0, 0, 1, 1), GL_INVALID_VALUE);
    CHECK_ERR(COPY(t[0], GL_TEXTURE_BUFFER, t[1], GL_TEXTURE_2D, 0, 0, 0, 1, 1), GL_INVALID_ENUM);
    CHECK_ERR(COPY(t[0], GL_TEXTURE_3D, t[1], GL_TEXTURE_2D, 0, 0, 0, 1, 1), GL_INVALID_ENUM);
    CHECK_ERR(COPY(t[0], GL_TEXTURE_2D, t[1], GL_TEXTURE_2D, 3, 0, 0, 2, 1), GL_INVALID_VALUE);
    CHECK_ERR(COPY(t[0], GL_TEXTURE_2D, t[1], GL_TEXTURE_2D, 0, 0, 3, 2, 1), GL_INVALID_VALUE);
    CHECK_ERR(COPY(t[0], GL_TEXTURE_2D, t[1], GL_TEXTURE_2D, 0, 0, 0, -1, 1), GL_INVALID_VALUE);
    CHECK_ERR(COPY(t[0], GL_TEXTURE_2D, t[3], GL_TEXTURE_2D, 0, 0, 0, 1, 1), GL_INVALID_OPERATION);
    CHECK_ERR(COPY(t[5], GL_TEXTURE_2D, t[4], GL_TEXTURE_2D, 2, 0, 0, 4, 4), GL_INVALID_VALUE);
    CHECK_ERR(COPY(t[5], GL_TEXTURE_2D, t[3], GL_TEXTURE_2D, 0, 0, 0, 4, 4), GL_INVALID_OPERATION);
    CHECK_ERR(glCopyImageSubData(t[0], GL_TEXTURE_2D, 2, 0, 0, 0, t[1], GL_TEXTURE_2D, 0, 0, 0, 0, 1, 1, 1), GL_INVALID_VALUE);
    CHECK_ERR(glCopyImageSubData(rb[0], GL_RENDERBUFFER, 1, 0, 0, 0, t[1], GL_TEXTURE_2D, 0, 0, 0, 0, 1, 1, 1), GL_INVALID_VALUE);
    glBindTexture(GL_TEXTURE_2D, t[0]), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 3);
    CHECK_ERR(COPY(t[0], GL_TEXTURE_2D, t[1], GL_TEXTURE_2D, 0, 0, 0, 1, 1), GL_INVALID_OPERATION);
#undef COPY
    glBindTexture(GL_TEXTURE_2D, 0), glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glDeleteTextures(6, t), glDeleteRenderbuffers(2, rb), glDeleteFramebuffers(1, &fb);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_invalidate() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_invalidate_subdata"));
    GLuint b, t, fb;
    glGenBuffers(1, &b), glGenTextures(1, &t), glGenFramebuffers(1, &fb);
    CHECK_ERR(glInvalidateBufferData(b), GL_INVALID_VALUE);
    glBindBuffer(GL_ARRAY_BUFFER, b);
    glBufferData(GL_ARRAY_BUFFER, 64, nullptr, GL_STATIC_DRAW);
    CHECK_ERR(glInvalidateBufferData(b), GL_NO_ERROR);
    CHECK_ERR(glInvalidateBufferSubData(b, 32, 32), GL_NO_ERROR);
    CHECK_ERR(glInvalidateBufferSubData(b, 33, 32), GL_INVALID_VALUE);
    CHECK_ERR(glInvalidateBufferSubData(b, -1, 2), GL_INVALID_VALUE);
    (void)glMapBufferRange(GL_ARRAY_BUFFER, 16, 16, GL_MAP_READ_BIT);
    CHECK_ERR(glInvalidateBufferSubData(b, 0, 17), GL_INVALID_OPERATION);
    CHECK_ERR(glInvalidateBufferSubData(b, 32, 8), GL_NO_ERROR);
    CHECK_ERR(glInvalidateBufferData(b), GL_INVALID_OPERATION);
    glUnmapBuffer(GL_ARRAY_BUFFER);
    CHECK_ERR(glInvalidateTexImage(t, 0), GL_INVALID_VALUE);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK_ERR(glInvalidateTexImage(t, 0), GL_NO_ERROR);
    CHECK_ERR(glInvalidateTexImage(t, -1), GL_INVALID_VALUE);
    CHECK_ERR(glInvalidateTexImage(t, 31), GL_INVALID_VALUE);
    CHECK_ERR(glInvalidateTexSubImage(t, 0, 0, 0, 0, 4, 4, 1), GL_NO_ERROR);
    CHECK_ERR(glInvalidateTexSubImage(t, 0, 1, 0, 0, 4, 4, 1), GL_INVALID_VALUE);
    CHECK_ERR(glInvalidateTexSubImage(t, 0, 0, 0, 0, 4, 4, 2), GL_INVALID_VALUE);
    const GLenum win[2] = {GL_COLOR, GL_DEPTH}, att[2] = {GL_COLOR_ATTACHMENT0, GL_DEPTH_STENCIL_ATTACHMENT}, far = GL_COLOR_ATTACHMENT0 + 31;
    CHECK_ERR(glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, win), GL_NO_ERROR);
    CHECK_ERR(glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, att), GL_INVALID_ENUM);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    CHECK_ERR(glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, att), GL_NO_ERROR);
    CHECK_ERR(glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 2, win), GL_INVALID_ENUM);
    CHECK_ERR(glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &far), GL_INVALID_OPERATION);
    CHECK_ERR(glInvalidateFramebuffer(GL_RENDERBUFFER, 1, att), GL_INVALID_ENUM);
    CHECK_ERR(glInvalidateFramebuffer(GL_FRAMEBUFFER, -1, att), GL_INVALID_VALUE);
    CHECK_ERR(glInvalidateSubFramebuffer(GL_FRAMEBUFFER, 1, att, 0, 0, -1, 1), GL_INVALID_VALUE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glBindTexture(GL_TEXTURE_2D, 0), glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDeleteFramebuffers(1, &fb), glDeleteTextures(1, &t), glDeleteBuffers(1, &b);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_texture_view() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_texture_view") == g_fmt_caps);
    if (!g_fmt_caps) return;
    GLuint t[4], v[8], fb;
    glGenTextures(4, t), glGenTextures(8, v), glGenFramebuffers(1, &fb);
    std::vector<uint32_t> img(16 * 16 * 12), back(16 * 16 * 12);
    for (size_t i = 0; i < img.size(); ++i) img[i] = static_cast<uint32_t>(i * 0x01020305u + 0x10203040u);
    glBindTexture(GL_TEXTURE_2D_ARRAY, t[0]);
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_2D, t[0], GL_RGBA8, 0, 1, 0, 1), GL_INVALID_OPERATION);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, 5, GL_RGBA8, 16, 16, 8);
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 16, 16, 8, GL_RGBA, GL_UNSIGNED_BYTE, img.data());
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 1, 0, 0, 0, 8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, img.data());
    auto par = [](GLenum tgt, GLenum p) { GLint x = -1; glGetTexParameteriv(tgt, p, &x); return x; };
    CHECK(par(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_IMMUTABLE_LEVELS) == 5 && par(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_VIEW_NUM_LAYERS) == 8);
    CHECK(par(GL_TEXTURE_2D, GL_TEXTURE_VIEW_NUM_LEVELS) == 0 && par(GL_TEXTURE_2D, GL_TEXTURE_IMMUTABLE_LEVELS) == 0);
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_2D, 0, GL_RGBA8, 0, 1, 0, 1), GL_INVALID_VALUE);
    CHECK_ERR(glTextureView(0, GL_TEXTURE_2D, t[0], GL_RGBA8, 0, 1, 0, 1), GL_INVALID_VALUE);
    CHECK_ERR(glTextureView(~t[0], GL_TEXTURE_2D, t[0], GL_RGBA8, 0, 1, 0, 1), GL_INVALID_OPERATION);
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_2D, t[0], GL_RGBA16F, 0, 1, 0, 1), GL_INVALID_OPERATION);
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_3D, t[0], GL_RGBA8, 0, 1, 0, 1), GL_INVALID_OPERATION);
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_2D, t[0], GL_RGBA8, 5, 1, 0, 1), GL_INVALID_VALUE);
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_2D, t[0], GL_RGBA8, 0, 1, 8, 1), GL_INVALID_VALUE);
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_2D, t[0], GL_RGBA8, 0, 1, 0, 2), GL_INVALID_VALUE);
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_CUBE_MAP, t[0], GL_RGBA8, 0, 1, 4, 6), GL_INVALID_VALUE);
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_2D, t[0], GL_RGBA8, 0, 0, 0, 1), GL_INVALID_OPERATION);
    // A layer and level with the same format, then one with other bits, which moves the storage to another order
    CHECK_ERR(glTextureView(v[0], GL_TEXTURE_2D, t[0], GL_RGBA8, 1, 9, 3, 1), GL_NO_ERROR);
    glBindTexture(GL_TEXTURE_2D, v[0]);
    CHECK(par(GL_TEXTURE_2D, GL_TEXTURE_VIEW_MIN_LEVEL) == 1 && par(GL_TEXTURE_2D, GL_TEXTURE_VIEW_NUM_LEVELS) == 4);
    CHECK(par(GL_TEXTURE_2D, GL_TEXTURE_VIEW_MIN_LAYER) == 3 && par(GL_TEXTURE_2D, GL_TEXTURE_IMMUTABLE_LEVELS) == 5);
    for (int pass = 0; pass < 2; ++pass) {
        glBindTexture(GL_TEXTURE_2D, v[0]);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
        CHECK(!memcmp(back.data(), &img[3 * 64], 256));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &img[1000 + pass]);
        glBindTexture(GL_TEXTURE_2D_ARRAY, t[0]);
        glGetTexImage(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
        CHECK(back[3 * 64 + 18] == img[1000 + pass] && back[3 * 64 + 19] == img[3 * 64 + 19] && back[2 * 64 + 18] == img[2 * 64 + 18]);
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 1, 2, 2, 3, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &img[3 * 64 + 18]);
        CHECK(take_err() == GL_NO_ERROR);
        if (pass) break;
        CHECK_ERR(glTextureView(v[1], GL_TEXTURE_2D_ARRAY, t[0], GL_R32UI, 0, 5, 2, 4), GL_NO_ERROR);
        glBindTexture(GL_TEXTURE_2D_ARRAY, v[1]);
        glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, back.data());
        CHECK(!memcmp(back.data(), &img[2 * 256], 4 * 1024) && take_err() == GL_NO_ERROR);
        glGetTexImage(GL_TEXTURE_2D_ARRAY, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, back.data());
        CHECK(!memcmp(back.data(), &img[2 * 64], 1024));
    }
    // Rendering, clears, copies and reads through views
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, v[0], 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
    CHECK(!memcmp(back.data(), &img[3 * 64], 256));
    glClearColor(1.0f, 0.0f, 0.2f, 0.4f), glClear(GL_COLOR_BUFFER_BIT);
    const GLuint red = 0x66330000u | 0xffu;
    glBindTexture(GL_TEXTURE_2D_ARRAY, v[1]);
    glGetTexImage(GL_TEXTURE_2D_ARRAY, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, back.data());
    if (back[64] != red) std::printf("  cleared %08x\n", back[64]);
    CHECK(back[64] == red && back[127] == red && back[0] == img[2 * 64] && back[128] == img[4 * 64]);
    const GLuint iv[4] = {0x04030201u, 0, 0, 0};
    if (gs_ok()) { // all layers of a view, and no others
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, v[1], 2);
        CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glClearBufferuiv(GL_COLOR, 0, iv);
        glBindTexture(GL_TEXTURE_2D_ARRAY, t[0]);
        glGetTexImage(GL_TEXTURE_2D_ARRAY, 2, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
        for (uint32_t l = 0; l < 8; ++l) CHECK(back[l * 16 + 5] == (l >= 2 && l < 6 ? iv[0] : 0u));
    }
    const char* vs = "#version 130\nout vec2 tc; void main() { vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1); tc = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
    const GLuint p = program(vs, "#version 130\nuniform sampler2D s; in vec2 tc; out vec4 o; void main() { o = texture(s, tc); }\n");
    const GLuint pc = program(vs, "#version 130\nuniform samplerCube s; uniform vec3 d; out vec4 o; void main() { o = texture(s, d); }\n");
    // Sampling: an sRGB view of one layer, a cube of six of them
    CHECK_ERR(glTextureView(v[2], GL_TEXTURE_2D, t[0], GL_SRGB8_ALPHA8, 0, 1, 1, 1), GL_NO_ERROR);
    CHECK_ERR(glTextureView(v[3], GL_TEXTURE_CUBE_MAP, t[0], GL_RGBA8, 0, 1, 2, 6), GL_NO_ERROR);
    GLuint rt;
    glGenTextures(1, &rt);
    glBindTexture(GL_TEXTURE_2D, rt);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt, 0);
    glViewport(0, 0, 16, 16);
    for (int i : {2, 3}) {
        const GLenum tgt = i == 2 ? GL_TEXTURE_2D : GL_TEXTURE_CUBE_MAP;
        glBindTexture(tgt, v[i]);
        glTexParameteri(tgt, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(tgt, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glUseProgram(i == 2 ? p : pc);
        if (i == 3) glUniform3f(glGetUniformLocation(pc, "d"), 0.06f, 0.06f, 1.0f); // +Z: s, t just past the centre
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
        const uint32_t want = i == 2 ? img[256 + 37] : img[(2 + 4) * 256 + 7 * 16 + 8], got = back[37];
        auto lin = [](uint32_t c) { const float f = float(c) / 255.0f; return uint32_t((f <= 0.04045f ? f / 12.92f : std::pow((f + 0.055f) / 1.055f, 2.4f)) * 255.0f + 0.5f); };
        const uint32_t w2 = i == 2 ? lin(want & 255) | lin(want >> 8 & 255) << 8 | lin(want >> 16 & 255) << 16 | (want & 0xff000000u) : want;
        if (!near(got, w2)) std::printf("  view %d sampled %08x want %08x\n", i, got, w2);
        CHECK(near(got, w2));
    }
    CHECK(take_err() == GL_NO_ERROR);
    // Mipmaps of a view leave the other layers alone; the storage outlives its first texture
    glBindTexture(GL_TEXTURE_2D, v[0]);
    glClearTexImage(v[0], 0, GL_RGBA, GL_UNSIGNED_BYTE, &img[7]);
    glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0), glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glDeleteTextures(1, &t[0]);
    glBindTexture(GL_TEXTURE_2D_ARRAY, v[1]);
    glGetTexImage(GL_TEXTURE_2D_ARRAY, 3, GL_RED_INTEGER, GL_UNSIGNED_INT, back.data());
    CHECK(near(back[4], img[7]) && near(back[7], img[7]) && back[0] == 0u && back[8] == 0u && take_err() == GL_NO_ERROR);
    // Views of views add up; copies through them
    CHECK_ERR(glTextureView(v[4], GL_TEXTURE_2D, v[1], GL_RGBA8_SNORM, 1, 2, 2, 1), GL_NO_ERROR);
    glBindTexture(GL_TEXTURE_2D, v[4]);
    CHECK(par(GL_TEXTURE_2D, GL_TEXTURE_VIEW_MIN_LAYER) == 4 && par(GL_TEXTURE_2D, GL_TEXTURE_VIEW_MIN_LEVEL) == 1);
    glCopyImageSubData(v[1], GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, v[4], GL_TEXTURE_2D, 0, 0, 0, 0, 8, 8, 1);
    glBindTexture(GL_TEXTURE_2D_ARRAY, v[1]);
    glGetTexImage(GL_TEXTURE_2D_ARRAY, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, back.data());
    CHECK(back[2 * 64 + 9] == img[2 * 256 + 17] && take_err() == GL_NO_ERROR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, v[0], 1);
    glClearColor(0.0f, 1.0f, 0.0f, 1.0f), glClear(GL_COLOR_BUFFER_BIT);
    glBindTexture(GL_TEXTURE_2D, v[2]);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 5, 6, 0, 0, 2, 2);
    glGetTextureSubImage(v[2], 0, 4, 6, 0, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 8, back.data());
    if (back[1] != 0xff00ff00u) std::printf("  copied %08x\n", back[1]);
    CHECK(back[1] == 0xff00ff00u && take_err() == GL_NO_ERROR);
    // Compressed faces of a cube map seen as an array with the sRGB format
    glBindTexture(GL_TEXTURE_CUBE_MAP, t[1]);
    glTexStorage2D(GL_TEXTURE_CUBE_MAP, 2, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 8, 8);
    for (GLenum f = 0; f < 6; ++f) glCompressedTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, 0, 0, 8, 8, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 64, &img[f * 16]);
    CHECK_ERR(glTextureView(v[5], GL_TEXTURE_2D_ARRAY, t[1], GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT, 0, 2, 1, 4), GL_NO_ERROR);
    glBindTexture(GL_TEXTURE_2D_ARRAY, v[5]);
    glGetCompressedTexImage(GL_TEXTURE_2D_ARRAY, 0, back.data());
    CHECK(!memcmp(back.data(), &img[16], 256) && take_err() == GL_NO_ERROR);
    glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 4, 4, 1, 4, 4, 1, GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT, 16, &img[500]);
    glGetCompressedTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_Y, 0, back.data());
    CHECK(!memcmp(&back[12], &img[500], 16) && !memcmp(back.data(), &img[32], 48));
    CHECK_ERR(glTextureView(v[6], GL_TEXTURE_2D, t[1], GL_RGBA32UI, 0, 1, 0, 1), GL_INVALID_OPERATION);
    // Depth: the same format only
    glBindTexture(GL_TEXTURE_2D, t[2]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT24, 4, 4);
    CHECK_ERR(glTextureView(v[6], GL_TEXTURE_2D, t[2], GL_R32F, 0, 1, 0, 1), GL_INVALID_OPERATION);
    CHECK_ERR(glTextureView(v[6], GL_TEXTURE_2D_ARRAY, t[2], GL_DEPTH_COMPONENT24, 0, 1, 0, 1), GL_NO_ERROR);
    const float z = 0.5f;
    glClearTexImage(v[6], 0, GL_DEPTH_COMPONENT, GL_FLOAT, &z);
    float zb[16];
    glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, zb);
    CHECK(feq(zb[0], z) && feq(zb[15], z) && take_err() == GL_NO_ERROR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glUseProgram(0), glViewport(0, 0, kW, kH);
    glBindTexture(GL_TEXTURE_2D, 0), glBindTexture(GL_TEXTURE_2D_ARRAY, 0), glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    glDeleteTextures(4, t), glDeleteTextures(8, v), glDeleteTextures(1, &rt), glDeleteFramebuffers(1, &fb), glDeleteProgram(p), glDeleteProgram(pc);
    CHECK(take_err() == GL_NO_ERROR);
}

// A device whose formats lack capabilities: the queries, framebuffer status and sample counts agree with them
void test_fmt_caps() {
    if (!g_fmt_caps) return;
    using F = abi::PipeFmt;
    auto drop = [](F f, uint32_t c) { g_cap_drop[static_cast<uint32_t>(f)] |= c; };
    g_cap_drop.assign(static_cast<size_t>(F::kCount), 0u);
    for (F f : {F::kR8G8B8A8Snorm, F::kR8G8Snorm, F::kR8Snorm, F::kR16G16B16A16Snorm, F::kR16G16B16A16Float}) drop(f, abi::kFmtCapRender | abi::kFmtCapBlend);
    for (F f : {F::kR16G16B16A16Unorm, F::kR16G16Unorm}) drop(f, abi::kFmtCapBlend);
    drop(F::kZ16Unorm, ~0u); // libGL keeps it as Z24S8
    for (F f : {F::kR32G32B32A32Float, F::kR32G32Float, F::kR32Float, F::kZ32FloatS8X24Uint}) drop(f, abi::kFmtCapFilter | abi::kFmtCapMultisample);
    g_small_dev = false;
    CHECK(glsl_init());
    {
        HwScope hw;
        auto q = [](GLenum tgt, GLenum f, GLenum p) {
            GLint v = -7;
            glGetInternalformativ(tgt, f, p, 1, &v);
            CHECK(take_err() == GL_NO_ERROR);
            return v;
        };
        GLint maxs = 0;
        glGetIntegerv(GL_MAX_SAMPLES, &maxs);
        struct Row {
            GLenum f;
            bool draw, draw_rb, blend, blend_rb, filter, ms;
        };
        // 16 bit signed R and RG keep their own capabilities as textures, renderbuffers have all components
        const Row rows[] = {
            {GL_RGBA8, true, true, true, true, true, true},
            {GL_RGBA8_SNORM, false, false, false, false, true, true},
            {GL_R8_SNORM, false, false, false, false, true, true},
            {GL_RGBA16_SNORM, false, false, false, false, true, true},
            {GL_R16_SNORM, true, false, true, false, true, true},
            {GL_RGBA16, true, true, false, false, true, true},
            {GL_RG16, true, true, false, false, true, true},
            {GL_R16, true, true, true, false, true, true},
            {GL_RGBA16F, true, true, false, false, true, true}, // GL 3.0 requires it
            {GL_RGBA32F, true, true, true, true, false, false},
            {GL_R32F, true, true, true, true, false, false},
            {GL_RGBA8UI, true, true, false, false, false, true},
            {GL_RGB9_E5, false, false, false, false, true, false},
        };
        for (const Row& r : rows) {
            const bool before = g_fail;
            CHECK(q(GL_TEXTURE_2D, r.f, GL_FRAMEBUFFER_RENDERABLE) == (r.draw ? GL_FULL_SUPPORT : GL_NONE));
            CHECK(q(GL_TEXTURE_2D, r.f, GL_COLOR_RENDERABLE) == r.draw && q(GL_RENDERBUFFER, r.f, GL_COLOR_RENDERABLE) == r.draw_rb);
            CHECK(q(GL_TEXTURE_2D, r.f, GL_READ_PIXELS) == (r.draw ? GL_FULL_SUPPORT : GL_NONE));
            CHECK(q(GL_TEXTURE_2D, r.f, GL_FRAMEBUFFER_BLEND) == (r.blend ? GL_FULL_SUPPORT : GL_NONE));
            CHECK(q(GL_RENDERBUFFER, r.f, GL_FRAMEBUFFER_BLEND) == (r.blend_rb ? GL_FULL_SUPPORT : GL_NONE));
            CHECK(q(GL_TEXTURE_2D, r.f, GL_FILTER) == (r.filter ? GL_FULL_SUPPORT : GL_NONE));
            CHECK(q(GL_RENDERBUFFER, r.f, GL_SAMPLES) == (!r.draw_rb ? -7 : r.ms ? maxs : 1));
            GLuint t, fb, rb;
            glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t);
            glTexStorage2D(GL_TEXTURE_2D, 1, r.f, 4, 4);
            glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GLenum(r.draw ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT));
            CHECK(take_err() == GL_NO_ERROR);
            glGenRenderbuffers(1, &rb), glBindRenderbuffer(GL_RENDERBUFFER, rb);
            glRenderbufferStorage(GL_RENDERBUFFER, r.f, 4, 4);
            if (r.f != GL_RGB9_E5) CHECK(take_err() == GL_NO_ERROR);
            else take_err();
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GLenum(r.draw_rb ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT));
            if (r.draw_rb) CHECK_ERR(glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, r.f, 4, 4), r.ms ? GL_NO_ERROR : GL_INVALID_OPERATION);
            if (r.draw) {
                GLuint m;
                glGenTextures(1, &m), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, m);
                CHECK_ERR(glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, r.f, 4, 4, GL_TRUE), r.ms ? GL_NO_ERROR : GL_INVALID_OPERATION);
                glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0), glDeleteTextures(1, &m);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, 0), glBindRenderbuffer(GL_RENDERBUFFER, 0), glBindTexture(GL_TEXTURE_2D, 0);
            glDeleteFramebuffers(1, &fb), glDeleteRenderbuffers(1, &rb), glDeleteTextures(1, &t);
            if (!before && g_fail) std::printf("  format %04x\n", r.f);
        }
        CHECK(q(GL_TEXTURE_2D, GL_DEPTH_COMPONENT32F, GL_FILTER) == GL_NONE && q(GL_TEXTURE_2D, GL_DEPTH_COMPONENT24, GL_FILTER) == GL_FULL_SUPPORT);
        CHECK(q(GL_TEXTURE_2D, GL_DEPTH_COMPONENT32F, GL_DEPTH_RENDERABLE) == GL_TRUE);
        for (GLenum f : {GLenum(GL_DEPTH_COMPONENT16), GLenum(GL_DEPTH_COMPONENT24), GLenum(GL_DEPTH24_STENCIL8)}) {
            CHECK(q(GL_TEXTURE_2D, f, GL_FRAMEBUFFER_RENDERABLE) == GL_FULL_SUPPORT && q(GL_RENDERBUFFER, f, GL_SAMPLES) == maxs);
            GLuint t, fb;
            glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t), glTexStorage2D(GL_TEXTURE_2D, 1, f, 4, 4);
            glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glDrawBuffer(GL_NONE), glReadBuffer(GL_NONE);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, t, 0);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && take_err() == GL_NO_ERROR);
            glBindFramebuffer(GL_FRAMEBUFFER, 0), glBindTexture(GL_TEXTURE_2D, 0), glDeleteFramebuffers(1, &fb), glDeleteTextures(1, &t);
        }
        // Mipmaps of formats the pipe cannot blit with a filter: the averages of the texels
        const GLenum mip[] = {GL_RGBA8_SNORM, GL_RGBA32F, GL_RGBA16F, GL_RGBA16};
        for (GLenum f : mip) {
            GLuint t;
            const float px[16] = {0, 0.25f, 0.5f, 1, 1, 0.25f, 0.5f, 1, 0, 0.75f, 0.5f, 1, 1, 0.75f, 0.5f, 1};
            float out[4] = {};
            CHECK(q(GL_TEXTURE_2D, f, GL_MANUAL_GENERATE_MIPMAP) == GL_FULL_SUPPORT);
            glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t);
            glTexStorage2D(GL_TEXTURE_2D, 2, f, 2, 2);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_FLOAT, px);
            glGenerateMipmap(GL_TEXTURE_2D);
            glGetTexImage(GL_TEXTURE_2D, 1, GL_RGBA, GL_FLOAT, out);
            for (int c = 0; c < 4; ++c) CHECK(std::fabs(out[c] - (c == 3 ? 1.0f : 0.5f)) < 0.01f);
            glBindTexture(GL_TEXTURE_2D, 0), glDeleteTextures(1, &t);
            CHECK(take_err() == GL_NO_ERROR);
        }
    }
    g_cap_drop.clear();
    glsl_shutdown();
}

// Compiles src; the info log if it fails, else ""
std::string compile_log(GLenum stage, const char* src) {
    const GLuint s = glCreateShader(stage);
    glShaderSource(s, 1, &src, nullptr), glCompileShader(s);
    GLint ok = 0;
    char log[512] = "";
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok), glGetShaderInfoLog(s, sizeof(log), nullptr, log), glDeleteShader(s);
    return ok ? "" : log[0] ? log : "?";
}

void test_420pack() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_shading_language_420pack") && listed_ext("GL_ARB_conservative_depth") && listed_ext("GL_AMD_conservative_depth"));
#define V420 "#version 130\n#extension GL_ARB_shading_language_420pack : require\n"
    // Values of initializer lists, scalar swizzles, lengths and bindings reach the colour
    const char* vs = V420 "in vec4 p; void main() { gl_Position = p; }";
    const char* fs = V420 "layout(binding = 5) uniform sampler2D a[2]; uniform sampler2D b;\n"
                          "struct S { float f; vec2 v[2]; };\n"
                          "float two() { return 2; }\n"
                          "void main() {\n"
                          "  S s = {0.25, {vec2(0.5, 1), {0, 1}}}; mat2 m = {{1, 0}, {0, 1}}; float x = s.f; const float k = texture(a[1], vec2(0)).r;\n"
                          "  gl_FragColor = vec4(x.xx.y, s.v[0].x, float(m.length() + s.v[1].length()) * 0.25 * m[1].y, k * two() + texture(b, vec2(0)).a);\n"
                          "}";
    const GLuint p = program(vs, fs, "p");
    GLint u[2] = {};
    glGetUniformiv(p, glGetUniformLocation(p, "a[0]"), u), glGetUniformiv(p, glGetUniformLocation(p, "a[1]"), u + 1);
    CHECK(u[0] == 5 && u[1] == 6);
    glGetUniformiv(p, glGetUniformLocation(p, "b"), u);
    CHECK(u[0] == 0);
    GLuint t, fb, rt;
    const float px[4] = {0.25f, 0, 0, 0}, pos[12] = {-1, -1, 0, 3, -1, 0, -1, 3, 0};
    glGenTextures(1, &t), glActiveTexture(GL_TEXTURE6), glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 1, 1, 0, GL_RGBA, GL_FLOAT, px);
    glActiveTexture(GL_TEXTURE0), glGenTextures(1, &rt), glBindTexture(GL_TEXTURE_2D, rt);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 2, 2, 0, GL_RGBA, GL_FLOAT, nullptr), glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt, 0), glViewport(0, 0, 2, 2);
    glUseProgram(p), glEnableVertexAttribArray(0), glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, pos);
    glDrawArrays(GL_TRIANGLES, 0, 3); CHECK(take_err() == GL_NO_ERROR);
    float out[4] = {};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, out);
    CHECK(feq(out[0], 0.25f) && feq(out[1], 0.5f) && feq(out[2], 1.0f) && out[3] >= 0.5f);
    // Samplers of two types on one unit
    const GLuint c = program(vs, "#version 130\nuniform sampler2D a; uniform samplerCube b; void main() { gl_FragColor = texture(a, vec2(0)) + texture(b, vec3(1)); }", "p");
    GLint ok = 1;
    glUseProgram(c), glValidateProgram(c), glGetProgramiv(c, GL_VALIDATE_STATUS, &ok);
    CHECK(!ok);
    CHECK_ERR(glDrawArrays(GL_TRIANGLES, 0, 3), GL_INVALID_OPERATION);
    CHECK_ERR(glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 2), GL_INVALID_OPERATION);
    CHECK_ERR(glBegin(GL_TRIANGLES), GL_INVALID_OPERATION);
    glUniform1i(glGetUniformLocation(c, "b"), 1), glValidateProgram(c), glGetProgramiv(c, GL_VALIDATE_STATUS, &ok);
    CHECK(ok);
    CHECK_ERR(glDrawArrays(GL_TRIANGLES, 0, 3), GL_NO_ERROR);
    glUseProgram(0), glDisableVertexAttribArray(0), glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, kW, kH);
    glDeleteProgram(p), glDeleteProgram(c), glDeleteTextures(1, &t), glDeleteTextures(1, &rt), glDeleteFramebuffers(1, &fb);
    if (integer_ok()) { // block bindings
        const GLuint b = program("#version 140\n#extension GL_ARB_shading_language_420pack : require\n"
                                 "layout(std140) layout(binding = 3) uniform A { vec4 x; } i[2]; layout(binding = 7) uniform B { vec4 y; }; in vec4 p; void main() { gl_Position = p + i[0].x + i[1].x + y; }",
                                 "#version 140\nout vec4 c; void main() { c = vec4(1); }", "p");
        const char* const names[] = {"A[0]", "A[1]", "B"};
        const GLint want[] = {3, 4, 7};
        for (int k = 0; k < 3; ++k) {
            GLint v = -1;
            glGetActiveUniformBlockiv(b, glGetUniformBlockIndex(b, names[k]), GL_UNIFORM_BLOCK_BINDING, &v);
            CHECK(v == want[k]);
        }
        glDeleteProgram(b);
    }
    // Errors, and line numbers behind continuations
    CHECK(compile_log(GL_FRAGMENT_SHADER, V420 "/* *\\\n/ uni\\\nform float a\\\nb;\nvoid main() { gl_FragColor = vec4(ab + zz); }").find("0:7") != std::string::npos);
    const char* bad[] = {
        "layout(binding = 1) uniform vec4 a; void main() {}",
        "layout(binding = 4000) uniform sampler2D a; void main() {}",
        "layout(binding = -1) uniform sampler2D a; void main() {}",
        "void main() { vec2 a = {1, 2, 3}; }",
        "void main() { const float a = gl_FragCoord.x; a = 1; }",
        "const float a = gl_FragCoord.x; void main() {}",
        "void main() { gl_FragDepth = 1; } out float gl_FragDepth;",
    };
    for (const char* s : bad) CHECK(!compile_log(GL_FRAGMENT_SHADER, (std::string(V420) + s).c_str()).empty());
    CHECK(!compile_log(GL_FRAGMENT_SHADER, "#version 130\nlayout(binding = 1) uniform sampler2D a; void main() {}").empty());
    CHECK(!compile_log(GL_FRAGMENT_SHADER, "#version 130\nvoid main() { vec2 a = {1, 2}; }").empty());
#define VCD "#version 130\n#extension GL_ARB_conservative_depth : require\n"
    CHECK(compile_log(GL_FRAGMENT_SHADER, VCD "layout(depth_less) out float gl_FragDepth; void main() { gl_FragDepth = 0; }").empty());
    CHECK(!compile_log(GL_FRAGMENT_SHADER, VCD "layout(depth_less) out float a; void main() { a = 0; }").empty());
    CHECK(!compile_log(GL_FRAGMENT_SHADER, VCD "layout(depth_less) out float gl_FragDepth; layout(depth_any) out float gl_FragDepth; void main() {}").empty());
    CHECK(!compile_log(GL_FRAGMENT_SHADER, "#version 130\nlayout(depth_less) out float gl_FragDepth; void main() {}").empty());
    CHECK(take_err() == GL_NO_ERROR);
}

void test_sso() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_separate_shader_objects"));
#define VSSO "#version 130\n#extension GL_ARB_separate_shader_objects : require\n#extension GL_ARB_explicit_attrib_location : require\n"
    const char* vs = VSSO "layout(location = 0) in vec4 p; uniform float u; layout(location = 3) out vec4 a; out vec2 b; out float unread; void main() { gl_Position = p; a = vec4(u, 0, 0, 1); b = vec2(0.25, 0.5); unread = u; }";
    const char* fs = VSSO "out vec4 c; in vec2 b; layout(location = 3) in vec4 other; uniform float u; void main() { c = vec4(other.x, b, u); }";
    const GLuint v = glCreateShaderProgramv(GL_VERTEX_SHADER, 1, &vs), f = glCreateShaderProgramv(GL_FRAGMENT_SHADER, 1, &fs);
    GLint n = 0;
    glGetProgramiv(v, GL_LINK_STATUS, &n); CHECK(n);
    glGetProgramiv(f, GL_LINK_STATUS, &n); CHECK(n);
    glGetProgramiv(f, GL_PROGRAM_SEPARABLE, &n); CHECK(n);
    CHECK(take_err() == GL_NO_ERROR);
    GLuint pl, fb, rt;
    glGenProgramPipelines(1, &pl);
    CHECK(!glIsProgramPipeline(pl));
    glBindProgramPipeline(pl);
    CHECK(glIsProgramPipeline(pl));
    glGetIntegerv(GL_PROGRAM_PIPELINE_BINDING, &n); CHECK(GLuint(n) == pl);
    glUseProgramStages(pl, GL_VERTEX_SHADER_BIT, v), glUseProgramStages(pl, GL_FRAGMENT_SHADER_BIT, f);
    glValidateProgramPipeline(pl), glGetProgramPipelineiv(pl, GL_VALIDATE_STATUS, &n); CHECK(n);
    // The programs keep uniforms of the same name apart
    CHECK_ERR(glUniform1f(0, 1), GL_INVALID_OPERATION); // no active program
    glActiveShaderProgram(pl, v), glUniform1f(glGetUniformLocation(v, "u"), 0.75f);
    glProgramUniform1f(f, glGetUniformLocation(f, "u"), 0.125f);
    glGenTextures(1, &rt), glBindTexture(GL_TEXTURE_2D, rt);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 2, 2, 0, GL_RGBA, GL_FLOAT, nullptr), glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt, 0), glViewport(0, 0, 2, 2);
    const float pos[12] = {-1, -1, 0, 3, -1, 0, -1, 3, 0};
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, pos);
    auto drawn = [&](float r, float g, float b, float a) {
        float out[4] = {};
        glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, out);
        const bool ok = feq(out[0], r) && feq(out[1], g) && feq(out[2], b) && feq(out[3], a) && take_err() == GL_NO_ERROR;
        if (!ok) std::printf("  drew %g %g %g %g\n", double(out[0]), double(out[1]), double(out[2]), double(out[3]));
        return ok;
    };
    CHECK(drawn(0.75f, 0.25f, 0.5f, 0.125f));
    glUniform1f(glGetUniformLocation(v, "u"), 0.5f); // after the stages were joined
    CHECK(drawn(0.5f, 0.25f, 0.5f, 0.125f));
    // glUseProgram overrides the pipeline until it ends
    const GLuint whole = program("#version 130\nin vec4 p; void main() { gl_Position = p; }", "#version 130\nout vec4 c; void main() { c = vec4(1); }", "p");
    glUseProgram(whole); CHECK(drawn(1, 1, 1, 1));
    glUseProgram(0); CHECK(drawn(0.5f, 0.25f, 0.5f, 0.125f));
    CHECK_ERR(glUseProgramStages(pl, GL_VERTEX_SHADER_BIT, whole), GL_INVALID_OPERATION); // not separable
    CHECK_ERR(glUseProgramStages(pl, 0x80000000u, v), GL_INVALID_VALUE);
    CHECK_ERR(glUseProgramStages(pl + 77, GL_VERTEX_SHADER_BIT, v), GL_INVALID_OPERATION);
    CHECK_ERR(glBindProgramPipeline(pl + 77), GL_INVALID_OPERATION);
    CHECK_ERR(glProgramParameteri(v, GL_PROGRAM_SEPARABLE, 2), GL_INVALID_VALUE);
    CHECK_ERR(glProgramParameteri(v, GL_LINK_STATUS, 1), GL_INVALID_ENUM);
    CHECK_ERR(glGetProgramPipelineiv(pl, GL_LINK_STATUS, &n), GL_INVALID_ENUM);
    CHECK_ERR(glCreateShaderProgramv(GL_RGBA, 1, &vs), GL_INVALID_ENUM);
    CHECK_ERR(glCreateShaderProgramv(GL_VERTEX_SHADER, -1, &vs), GL_INVALID_VALUE);
    // A program of two stages must be active for both
    glProgramParameteri(whole, GL_PROGRAM_SEPARABLE, GL_TRUE), glLinkProgram(whole);
    glUseProgramStages(pl, GL_VERTEX_SHADER_BIT, whole);
    glValidateProgramPipeline(pl), glGetProgramPipelineiv(pl, GL_VALIDATE_STATUS, &n); CHECK(!n);
    CHECK_ERR(glDrawArrays(GL_TRIANGLES, 0, 3), GL_INVALID_OPERATION);
    glUseProgramStages(pl, GL_ALL_SHADER_BITS, whole); CHECK(drawn(1, 1, 1, 1));
    // Deleted programs live on in the pipeline
    glUseProgramStages(pl, GL_VERTEX_SHADER_BIT, v), glUseProgramStages(pl, GL_FRAGMENT_SHADER_BIT, f);
    glDeleteProgram(f); CHECK(glIsProgram(f));
    CHECK(drawn(0.5f, 0.25f, 0.5f, 0.125f));
    glDeleteProgramPipelines(1, &pl);
    CHECK(!glIsProgram(f) && glIsProgram(v));
    glGetIntegerv(GL_PROGRAM_PIPELINE_BINDING, &n); CHECK(!n);
    glDisableVertexAttribArray(0), glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, kW, kH);
    glDeleteProgram(v), glDeleteProgram(whole), glDeleteTextures(1, &rt), glDeleteFramebuffers(1, &fb);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_enhanced() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_enhanced_layouts") == (listed_ext("GL_EXT_transform_feedback") && std::atof(reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION))) > 1.39));
    if (!listed_ext("GL_ARB_enhanced_layouts")) return;
#define EL "#version 140\n#extension GL_ARB_enhanced_layouts : require\n#extension GL_ARB_explicit_attrib_location : require\n#extension GL_ARB_separate_shader_objects : require\n"
    auto bad = [](const char* body, const char* msg) {
        const std::string src = std::string(EL) + body + "\nvoid main() { gl_Position = vec4(0); }", log = compile_log(GL_VERTEX_SHADER, src.c_str());
        if (log.find(msg) != std::string::npos) return true;
        std::printf("  '%s': %s\n", body, log.c_str());
        return false;
    };
    CHECK(bad("layout(std140) uniform B { layout(offset = 8) vec4 a; };", "base alignment"));
    CHECK(bad("layout(std140) uniform B { vec4 a; layout(offset = 0) vec4 b; };", "before the end of the previous member"));
    CHECK(bad("uniform B { layout(offset = 16) vec4 a; };", "require a std140"));
    CHECK(bad("layout(std140, align = 24) uniform B { vec4 a; };", "power of two"));
    CHECK(bad("layout(location = 0, component = 3) out vec2 a;", "too few components"));
    CHECK(bad("layout(component = 1) out vec2 a;", "requires a location"));
    CHECK(bad("layout(xfb_offset = 2) out float a;", "multiple of 4"));
    CHECK(bad("layout(xfb_offset = 0) out float a[];", "unsized"));
    CHECK(bad("layout(xfb_buffer = 4) out;", "gl_MaxTransformFeedbackBuffers"));
    CHECK(bad("layout(xfb_stride = 16) out; layout(xfb_stride = 20) out;", "different layout(xfb_stride)"));
    CHECK(compile_log(GL_VERTEX_SHADER, "#version 150\n#extension GL_ARB_separate_shader_objects : require\nout B { layout(location = 1) vec4 a; vec4 b; };\n"
        "void main() { gl_Position = vec4(0); }").find("either all or none") != std::string::npos);
    // Offsets of block members, packed varyings, shared attribute locations and recording to buffers 1 and 3
    const char* vs = EL "layout(location = 0) in vec2 p; layout(location = 0, component = 2) in vec2 q;\n"
        "layout(std140) uniform B { layout(offset = 32) vec4 a; layout(align = 64) float b; float c; };\n"
        "layout(location = 2) out vec3 v; layout(location = 2, component = 3) out float w;\n"
        "layout(xfb_buffer = 3, xfb_stride = 24) out;\n"
        "layout(xfb_offset = 4) out vec2 r; layout(xfb_buffer = 1, xfb_offset = 0) out float s[2];\n"
        "void main() { gl_Position = vec4(p, 0, 1); v = a.xyz; w = b + c; r = q; s = float[2](b, c); }";
    const char* fs = EL "layout(location = 2) in vec3 v; layout(location = 2, component = 3) in float w; layout(location = 0) out vec2 c; layout(location = 0, component = 2) out vec2 d;\n"
        "void main() { c = v.xy; d = vec2(v.z, w); }";
    const GLuint prog = program(vs, fs, nullptr);
    GLint n = 0;
    GLuint idx[3] = {}, bo[4], rt, fb;
    GLint at[3] = {};
    const char* nm[3] = {"a", "b", "c"};
    glGetUniformIndices(prog, 3, nm, idx), glGetActiveUniformsiv(prog, 3, idx, GL_UNIFORM_OFFSET, at);
    CHECK(at[0] == 32 && at[1] == 64 && at[2] == 68);
    glGetActiveUniformBlockiv(prog, 0, GL_UNIFORM_BLOCK_DATA_SIZE, &n); CHECK(n == 80);
    glGetProgramiv(prog, GL_TRANSFORM_FEEDBACK_VARYINGS, &n); CHECK(n == 2);
    float ub[20] = {};
    ub[8] = 0.25f, ub[9] = 0.5f, ub[10] = 0.75f, ub[16] = 0.125f, ub[17] = 0.5f;
    glGenBuffers(4, bo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, bo[0]), glBufferData(GL_UNIFORM_BUFFER, sizeof(ub), ub, GL_STATIC_DRAW);
    std::vector<float> fill(64, -1.f);
    for (GLuint k : {1u, 3u}) glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, k, bo[k]), glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 256, fill.data(), GL_STATIC_DRAW);
    glGenTextures(1, &rt), glBindTexture(GL_TEXTURE_2D, rt), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 2, 2, 0, GL_RGBA, GL_FLOAT, nullptr), glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt, 0);
    glViewport(0, 0, 2, 2), glUseProgram(prog);
    const float pos[12] = {-1, -1, 1, 2, 3, -1, 3, 4, -1, 3, 5, 6};
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, pos);
    glBeginTransformFeedback(GL_TRIANGLES), glDrawArrays(GL_TRIANGLES, 0, 3), glEndTransformFeedback();
    float out[4] = {}, r3[18], r1[6];
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, out);
    CHECK(feq(out[0], 0.25f) && feq(out[1], 0.5f) && feq(out[2], 0.75f) && feq(out[3], 0.625f));
    glBindBuffer(GL_ARRAY_BUFFER, bo[3]), glGetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(r3), r3);
    glBindBuffer(GL_ARRAY_BUFFER, bo[1]), glGetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(r1), r1), glBindBuffer(GL_ARRAY_BUFFER, 0);
    bool same = true;
    for (int k = 0; k < 3; ++k) same &= r3[k * 6] == -1.f && feq(r3[k * 6 + 1], float(2 * k + 1)) && feq(r3[k * 6 + 2], float(2 * k + 2)) && r3[k * 6 + 3] == -1.f && feq(r1[k * 2], 0.125f) && feq(r1[k * 2 + 1], 0.5f);
    CHECK(same);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 3, 0);
    CHECK_ERR(glBeginTransformFeedback(GL_TRIANGLES), GL_INVALID_OPERATION); // a buffer in use is not bound
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 1, 0), glBindBufferBase(GL_UNIFORM_BUFFER, 0, 0);
    glUseProgram(0), glDisableVertexAttribArray(0), glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, kW, kH);
    glDeleteProgram(prog), glDeleteTextures(1, &rt), glDeleteFramebuffers(1, &fb), glDeleteBuffers(4, bo);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_draw_params() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_shader_draw_parameters") == (std::atof(reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION))) > 1.39));
    if (!listed_ext("GL_ARB_shader_draw_parameters")) return;
    CHECK(compile_log(GL_VERTEX_SHADER, "#version 140\nvoid main() { gl_Position = vec4(gl_DrawIDARB); }").find("GL_ARB_shader_draw_parameters") != std::string::npos);
    const GLuint prog = program("#version 140\n#extension GL_ARB_shader_draw_parameters : require\n#extension GL_ARB_explicit_attrib_location : require\n"
        "layout(location = 0) in vec4 p; flat out ivec3 v; void main() { gl_Position = p; v = ivec3(gl_BaseVertexARB, gl_BaseInstanceARB, gl_DrawIDARB); }",
        "#version 140\nflat in ivec3 v; out vec4 c; void main() { c = vec4(v, 1); }", nullptr);
    GLint n = 0;
    glGetProgramiv(prog, GL_ACTIVE_UNIFORMS, &n); CHECK(n == 0);
    glGetProgramiv(prog, GL_ACTIVE_ATTRIBUTES, &n); CHECK(n == 4);
    CHECK(glGetAttribLocation(prog, "gl_DrawIDARB") == -1);
    GLuint rt, fb, bo[2];
    glGenTextures(1, &rt), glBindTexture(GL_TEXTURE_2D, rt), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 1, 1, 0, GL_RGBA, GL_FLOAT, nullptr), glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt, 0);
    glViewport(0, 0, 1, 1), glUseProgram(prog);
    const float pos[24] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1}; // base vertex 3
    const GLushort ix[3] = {0, 1, 2};
    glGenBuffers(2, bo), glBindBuffer(GL_ARRAY_BUFFER, bo[0]), glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bo[1]), glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ix), ix, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    auto got = [&](float a, float b, float c) {
        float out[4] = {};
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, out), glClear(GL_COLOR_BUFFER_BIT);
        if (out[0] == a && out[1] == b && out[2] == c && out[3] == 1) return true;
        std::printf("  got %g %g %g %g\n", double(out[0]), double(out[1]), double(out[2]), double(out[3]));
        return false;
    };
    glDrawElementsInstancedBaseVertexBaseInstance(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 1, 3, 7); CHECK(got(3, 7, 0));
    glDrawArrays(GL_TRIANGLES, 3, 3); CHECK(got(0, 0, 0));
    const GLint first[3] = {3, 3, 3};
    const GLsizei cnt[3] = {3, 0, 3};
    glMultiDrawArrays(GL_TRIANGLES, first, cnt, 3); CHECK(got(0, 0, 2));
    const GLvoid* off[3] = {};
    const GLint base[3] = {3, 3, 3};
    glMultiDrawElementsBaseVertex(GL_TRIANGLES, cnt, GL_UNSIGNED_SHORT, off, 3, base); CHECK(got(3, 0, 2));
    glNewList(9, GL_COMPILE), glMultiDrawArrays(GL_TRIANGLES, first, cnt, 3), glEndList();
    glDrawArrays(GL_TRIANGLES, 3, 3); CHECK(got(0, 0, 0));
    glCallList(9); CHECK(got(0, 0, 2));
    glDeleteLists(9, 1), glUseProgram(0), glDisableVertexAttribArray(0), glBindBuffer(GL_ARRAY_BUFFER, 0), glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, kW, kH);
    glDeleteProgram(prog), glDeleteTextures(1, &rt), glDeleteFramebuffers(1, &fb), glDeleteBuffers(2, bo);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_resources() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_program_interface_query"));
    const GLuint prog = program("#version 150\nstruct S { vec4 a; vec2 b[2]; }; uniform S s[2]; in vec4 p; in vec2 q[2]; out vec4 v; "
        "void main() { gl_Position = p + s[1].a + vec4(q[0], q[1]) + gl_VertexID + s[0].b[1].xyxy; v = p; }",
        "#version 150\nin vec4 v; out vec4 c; void main() { c = v; gl_FragDepth = v.x; }", "p");
    auto iface = [&](GLenum i, GLenum p) {
        GLint v = -7;
        glGetProgramInterfaceiv(prog, i, p, &v);
        return v;
    };
    auto get = [&](GLenum i, const char* name, GLenum p) {
        GLint v = -7, n = -7;
        const GLuint at = glGetProgramResourceIndex(prog, i, name);
        glGetProgramResourceiv(prog, i, at, 1, &p, 1, &n, &v);
        CHECK(n == 1);
        return v;
    };
    CHECK(iface(GL_PROGRAM_INPUT, GL_ACTIVE_RESOURCES) == 3 && iface(GL_PROGRAM_INPUT, GL_MAX_NAME_LENGTH) == 12);
    CHECK(iface(GL_PROGRAM_OUTPUT, GL_ACTIVE_RESOURCES) == 2 && iface(GL_PROGRAM_OUTPUT, GL_MAX_NAME_LENGTH) == 13);
    CHECK(iface(GL_UNIFORM, GL_ACTIVE_RESOURCES) == 4 && iface(GL_UNIFORM_BLOCK, GL_ACTIVE_RESOURCES) == 0);
    CHECK(get(GL_PROGRAM_INPUT, "p", GL_LOCATION) == 0 && get(GL_PROGRAM_INPUT, "q", GL_ARRAY_SIZE) == 2 && get(GL_PROGRAM_INPUT, "q[0]", GL_TYPE) == GL_FLOAT_VEC2);
    CHECK(get(GL_PROGRAM_INPUT, "gl_VertexID", GL_LOCATION) == -1 && get(GL_PROGRAM_OUTPUT, "gl_FragDepth", GL_LOCATION_INDEX) == -1);
    CHECK(get(GL_PROGRAM_OUTPUT, "c", GL_REFERENCED_BY_FRAGMENT_SHADER) == 1 && get(GL_PROGRAM_OUTPUT, "c", GL_REFERENCED_BY_VERTEX_SHADER) == 0);
    CHECK(get(GL_UNIFORM, "s[0].b", GL_NAME_LENGTH) == 10 && get(GL_UNIFORM, "s[0].b[0]", GL_OFFSET) == -1);
    CHECK(glGetProgramResourceIndex(prog, GL_PROGRAM_INPUT, "q[1]") == GL_INVALID_INDEX && glGetProgramResourceIndex(prog, GL_UNIFORM, nullptr) == GL_INVALID_INDEX);
    CHECK(glGetProgramResourceLocation(prog, GL_PROGRAM_INPUT, "q[1]") == glGetAttribLocation(prog, "q") + 1);
    CHECK(glGetProgramResourceLocation(prog, GL_UNIFORM, "s[0].b[1]") == glGetUniformLocation(prog, "s[0].b[1]"));
    CHECK(glGetProgramResourceLocation(prog, GL_PROGRAM_OUTPUT, "c") == 0 && glGetProgramResourceLocationIndex(prog, GL_PROGRAM_OUTPUT, "c") == 0);
    char nm[8] = "xxxxxxx";
    GLsizei len = -1;
    glGetProgramResourceName(prog, GL_PROGRAM_INPUT, glGetProgramResourceIndex(prog, GL_PROGRAM_INPUT, "q"), 4, &len, nm);
    CHECK(len == 3 && !strcmp(nm, "q[0"));
    glGetProgramResourceName(prog, GL_PROGRAM_INPUT, 0, 0, &len, nm); CHECK(len == 0 && nm[0] == 'q');
    CHECK(take_err() == GL_NO_ERROR);
    GLint v[4];
    const GLenum bad = GL_TEXTURE_2D, off = GL_OFFSET, two[2] = {GL_TYPE, GL_ARRAY_SIZE};
    v[1] = 77;
    glGetProgramResourceiv(prog, GL_PROGRAM_INPUT, 0, 2, two, 1, &len, v); CHECK(len == 1 && v[1] == 77);
    CHECK_ERR(glGetProgramResourceiv(prog, GL_UNIFORM, 0, 1, &bad, 4, nullptr, v), GL_INVALID_ENUM);
    CHECK_ERR(glGetProgramResourceiv(prog, GL_PROGRAM_INPUT, 0, 1, &off, 4, nullptr, v), GL_INVALID_OPERATION);
    CHECK_ERR(glGetProgramResourceiv(prog, GL_UNIFORM, 0, 0, two, 4, nullptr, v), GL_INVALID_VALUE);
    CHECK_ERR(glGetProgramResourceiv(prog, GL_UNIFORM, 99, 1, two, 4, nullptr, v), GL_INVALID_VALUE);
    CHECK_ERR(glGetProgramResourceiv(prog, GL_TEXTURE_2D, 0, 1, two, 4, nullptr, v), GL_INVALID_ENUM);
    CHECK_ERR(glGetProgramInterfaceiv(prog, GL_UNIFORM, GL_MAX_NUM_ACTIVE_VARIABLES, v), GL_INVALID_OPERATION);
    CHECK_ERR(glGetProgramInterfaceiv(99999, GL_UNIFORM, GL_ACTIVE_RESOURCES, v), GL_INVALID_VALUE);
    CHECK_ERR(glGetProgramResourceIndex(prog, GL_ATOMIC_COUNTER_BUFFER, "x"), GL_INVALID_ENUM);
    CHECK_ERR(glGetProgramResourceLocationIndex(prog, GL_UNIFORM, "s"), GL_INVALID_ENUM);
    const GLuint un = glCreateProgram();
    CHECK_ERR(glGetProgramResourceLocation(un, GL_UNIFORM, "s"), GL_INVALID_OPERATION);
    glDeleteProgram(un), glDeleteProgram(prog);
    CHECK(take_err() == GL_NO_ERROR);
}

// Arrays of arrays with the layouts and interfaces of OpenGL 4
void test_nested_layouts() {
    HwScope hw;
    if (!listed_ext("GL_ARB_enhanced_layouts") || !listed_ext("GL_ARB_arrays_of_arrays")) return;
#define AA EL "#extension GL_ARB_arrays_of_arrays : require\n#extension GL_ARB_shading_language_420pack : require\n"
    const char* vs = AA "#extension GL_ARB_uniform_buffer_object : require\nin vec4 p;\nlayout(std140, binding = 3) uniform U { vec4 k; } u[2][2];\n"
        "layout(xfb_buffer = 0, xfb_offset = 0) out float a[2][3];\nout vec2 c[2][2];\n"
        "void main() { const float f[][] = { { 1., 2., 3. }, { 4., 5., 6. } }; a = f; c[0] = c[1] = vec2[2](vec2(0), vec2(1)); gl_Position = p + u[1][0].k + u[0][1].k; }";
    const char* fs = AA "uniform layout(binding = 4) sampler2D s[2][3];\nin vec2 c[2][2];\nout vec4 o;\nvoid main() { o = texture(s[1][2], c[1][1]) + texture(s[0][1], c[0][0]); }";
    CHECK(compile_log(GL_VERTEX_SHADER, vs).find("array") != std::string::npos); // only the outermost dimension may be unsized
    std::string src = vs;
    src.replace(src.find("f[][]"), 5, "f[][3]");
    CHECK(compile_log(GL_VERTEX_SHADER, src.c_str()) == "");
    const GLuint prog = program(src.c_str(), fs, nullptr);
    CHECK(prog);
    if (!prog) return;
    glUseProgram(prog);
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 3; ++j) {
            char nm[16];
            GLint v = -1;
            std::snprintf(nm, sizeof(nm), "s[%d][%d]", i, j);
            const GLint loc = glGetUniformLocation(prog, nm);
            if (loc >= 0) { glGetUniformiv(prog, loc, &v); CHECK(v == 4 + i * 3 + j); }
        }
    for (int i = 0; i < 4; ++i) {
        char nm[16];
        GLint v = -1;
        std::snprintf(nm, sizeof(nm), "U[%d][%d]", i / 2, i % 2);
        const GLuint b = glGetUniformBlockIndex(prog, nm);
        CHECK(b != GL_INVALID_INDEX);
        glGetActiveUniformBlockiv(prog, b, GL_UNIFORM_BLOCK_BINDING, &v); CHECK(v == 3 + i);
    }
    CHECK(glGetProgramResourceIndex(prog, GL_UNIFORM_BLOCK, "U[1]") == glGetProgramResourceIndex(prog, GL_UNIFORM_BLOCK, "U[1][0]") && glGetProgramResourceIndex(prog, GL_UNIFORM, "s") == GL_INVALID_INDEX);
    GLint n = 0;
    glGetProgramiv(prog, GL_TRANSFORM_FEEDBACK_VARYINGS, &n); CHECK(n == 2);
    for (GLuint i = 0; i < 2 && n == 2; ++i) {
        char nm[8] = "";
        GLsizei size = 0;
        GLenum type = 0;
        glGetTransformFeedbackVarying(prog, i, sizeof(nm), nullptr, &size, &type, nm);
        CHECK(!strcmp(nm, i ? "a[1]" : "a[0]") && size == 3 && type == GL_FLOAT);
    }
    GLuint buf, ub, va;
    float out[12] = {};
    glGenVertexArrays(1, &va), glBindVertexArray(va);
    glGenBuffers(1, &ub), glBindBuffer(GL_UNIFORM_BUFFER, ub), glBufferData(GL_UNIFORM_BUFFER, 64, nullptr, GL_STATIC_DRAW);
    for (GLuint i = 0; i < 4; ++i) glBindBufferBase(GL_UNIFORM_BUFFER, 3 + i, ub);
    glGenBuffers(1, &buf), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buf);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof(out), nullptr, GL_STREAM_READ);
    glEnable(GL_RASTERIZER_DISCARD), glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, 2), glEndTransformFeedback(), glDisable(GL_RASTERIZER_DISCARD);
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(out), out);
    for (int i = 0; i < 12; ++i) CHECK(out[i] == static_cast<float>(i % 6 + 1));
    for (GLuint i = 0; i < 4; ++i) glBindBufferBase(GL_UNIFORM_BUFFER, 3 + i, 0);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0), glDeleteBuffers(1, &buf), glDeleteBuffers(1, &ub);
    glBindVertexArray(0), glDeleteVertexArrays(1, &va), glUseProgram(0), glDeleteProgram(prog);
    CHECK(take_err() == GL_NO_ERROR);
#undef AA
}

void test_program_binary() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_get_program_binary"));
    const char* vs = "#version 130\nin vec4 p; out vec2 t; void main() { gl_Position = p; t = p.xy; }";
    const char* fs = "#version 130\nuniform vec4 c = vec4(0, 1, 0, 1); uniform sampler2D s; in vec2 t; out vec4 o; void main() { o = c + texture(s, t) * 0.0; }";
    const GLuint a = program(vs, fs, "p"), b = glCreateProgram();
    GLint len = 0, ok = 0, v = 7, nf = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &nf); CHECK(nf == 1);
    glGetIntegerv(GL_PROGRAM_BINARY_FORMATS, &nf);
    glGetProgramiv(b, GL_PROGRAM_BINARY_LENGTH, &len); CHECK(len == 0);
    glGetProgramiv(a, GL_PROGRAM_BINARY_LENGTH, &len); CHECK(len > 0);
    glUseProgram(a), glUniform4f(glGetUniformLocation(a, "c"), 1, 0, 0, 1);
    std::vector<uint8_t> bin(size_t(len) + 16, 0xcd);
    GLenum fmt = 0;
    GLsizei n = 0;
    CHECK_ERR(glGetProgramBinary(a, len - 1, &n, &fmt, bin.data()), GL_INVALID_OPERATION);
    CHECK_ERR(glGetProgramBinary(a, -1, &n, &fmt, bin.data()), GL_INVALID_VALUE);
    CHECK_ERR(glGetProgramBinary(b, len, &n, &fmt, bin.data()), GL_INVALID_OPERATION);
    glGetProgramBinary(a, len + 16, &n, &fmt, bin.data());
    CHECK(n == len && GLint(fmt) == nf && bin[size_t(len)] == 0xcd && take_err() == GL_NO_ERROR);
    CHECK_ERR(glProgramBinary(b, GL_RGBA, bin.data(), len), GL_INVALID_ENUM);
    CHECK_ERR(glProgramBinary(b, fmt, bin.data(), -1), GL_INVALID_VALUE);
    glProgramBinary(b, fmt, bin.data(), len);
    glGetProgramiv(b, GL_LINK_STATUS, &ok); CHECK(ok == 1);
    float c[4] = {};
    glGetUniformfv(b, glGetUniformLocation(b, "c"), c); CHECK(c[0] == 0 && c[1] == 1);
    glUseProgram(b), glClear(GL_COLOR_BUFFER_BIT);
    const float quad[16] = {-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1, 1, 1, 0, 1};
    GLuint bo;
    glGenBuffers(1, &bo), glBindBuffer(GL_ARRAY_BUFFER, bo), glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    auto px = [] {
        uint8_t p[4] = {};
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4), glReadPixels(kW / 2, kH / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        return p[0] << 16 | p[1] << 8 | p[2];
    };
    CHECK(px() == 0x00ff00);
    // Every kind of damage is refused without a GL error, and the program in use keeps drawing
    for (size_t at : {size_t{0}, size_t{4}, size_t{60}, size_t(len) / 2, size_t(len) - 1}) {
        bin[at] ^= 0x10, glProgramBinary(b, fmt, bin.data(), len), bin[at] ^= 0x10;
        glGetProgramiv(b, GL_LINK_STATUS, &ok);
        CHECK((ok == 0) == (at != 0)); // the first byte has flags only
    }
    for (GLsizei cut : {0, 1, 8, 20, len - 1}) {
        glProgramBinary(b, fmt, bin.data(), cut);
        glGetProgramiv(b, GL_LINK_STATUS, &ok); CHECK(!ok);
    }
    CHECK(px() == 0x00ff00 && take_err() == GL_NO_ERROR);
    glProgramBinary(b, fmt, bin.data(), len);
    glGetProgramiv(b, GL_LINK_STATUS, &ok); CHECK(ok == 1);
    CHECK_ERR(glProgramParameteri(b, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, 7), GL_INVALID_VALUE);
    glProgramParameteri(b, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    glGetProgramiv(b, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, &v); CHECK(v == 0);
    glProgramBinary(b, fmt, bin.data(), len), glGetProgramiv(b, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, &v); CHECK(v == 1);
    glUseProgram(0), glDisableVertexAttribArray(0), glBindBuffer(GL_ARRAY_BUFFER, 0), glDeleteBuffers(1, &bo), glDeleteProgram(a), glDeleteProgram(b);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_buffer_storage() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_buffer_storage"));
    GLuint bo[3], vao;
    glGenBuffers(3, bo), glBindBuffer(GL_ARRAY_BUFFER, bo[0]);
    const GLbitfield P = GL_MAP_PERSISTENT_BIT, C = GL_MAP_COHERENT_BIT, R = GL_MAP_READ_BIT, W = GL_MAP_WRITE_BIT;
    CHECK_ERR(glBufferStorage(GL_ARRAY_BUFFER, 0, nullptr, W), GL_INVALID_VALUE);
    CHECK_ERR(glBufferStorage(GL_ARRAY_BUFFER, 16, nullptr, P), GL_INVALID_VALUE);
    CHECK_ERR(glBufferStorage(GL_ARRAY_BUFFER, 16, nullptr, W | C), GL_INVALID_VALUE);
    CHECK_ERR(glBufferStorage(GL_ARRAY_BUFFER, 16, nullptr, 0x4000), GL_INVALID_VALUE);
    CHECK_ERR(glBufferStorage(GL_COPY_READ_BUFFER, 16, nullptr, W), GL_INVALID_OPERATION);
    CHECK_ERR(glBufferStorage(GL_TEXTURE_2D, 16, nullptr, W), GL_INVALID_ENUM);
    const float quad[16] = {-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1, 1, 1, 0, 1};
    std::vector<float> init(1024);
    for (size_t i = 0; i < 16; ++i) init[i] = quad[i];
    glBufferStorage(GL_ARRAY_BUFFER, 4096, init.data(), P | W);
    CHECK(take_err() == GL_NO_ERROR);
    GLint v = 0;
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_IMMUTABLE_STORAGE, &v); CHECK(v == 1);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_STORAGE_FLAGS, &v); CHECK(GLbitfield(v) == (P | W));
    CHECK_ERR(glBufferStorage(GL_ARRAY_BUFFER, 16, nullptr, W), GL_INVALID_OPERATION);
    CHECK_ERR(glBufferData(GL_ARRAY_BUFFER, 16, nullptr, GL_STATIC_DRAW), GL_INVALID_OPERATION);
    CHECK_ERR(glBufferSubData(GL_ARRAY_BUFFER, 0, 4, quad), GL_INVALID_OPERATION);
    CHECK_ERR(glMapBufferRange(GL_ARRAY_BUFFER, 0, 16, R), GL_INVALID_OPERATION);
    CHECK_ERR(glMapBufferRange(GL_ARRAY_BUFFER, 0, 16, W | P | C), GL_INVALID_OPERATION);
    // Vertices, indices and uniforms written through mappings between draws
    auto* pos = static_cast<float*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 4096, W | P));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bo[1]), glBufferStorage(GL_ELEMENT_ARRAY_BUFFER, 256, nullptr, P | C | W);
    auto* ix = static_cast<GLushort*>(glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, 256, W | P | C));
    glBindBuffer(GL_UNIFORM_BUFFER, bo[2]), glBufferStorage(GL_UNIFORM_BUFFER, 1024, nullptr, P | C | W | R | GL_DYNAMIC_STORAGE_BIT);
    auto* ub = static_cast<float*>(glMapBufferRange(GL_UNIFORM_BUFFER, 256, 512, W | R | P | C));
    CHECK(pos && ix && ub && take_err() == GL_NO_ERROR);
    const GLuint prog = program("#version 130\nin vec4 p; out float f; void main() { gl_Position = p; f = p.x; }",
        "#version 130\n#extension GL_ARB_uniform_buffer_object : require\nuniform B { vec4 c; }; out vec4 o; void main() { o = c; }", "p");
    glGenVertexArrays(1, &vao), glUseProgram(prog), glBindBufferRange(GL_UNIFORM_BUFFER, 0, bo[2], 256, 16);
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    auto px = [] {
        uint8_t p[4] = {};
        glReadPixels(kW / 2, kH / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        return p[0] << 16 | p[1] << 8 | p[2];
    };
    auto color = [&](float r, float g, float b) { ub[0] = r, ub[1] = g, ub[2] = b, ub[3] = 1; };
    glClearColor(0, 0, 0, 0), glClear(GL_COLOR_BUFFER_BIT);
    color(1, 0, 0), glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); CHECK(px() == 0xff0000);
    color(0, 1, 0), glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); CHECK(px() == 0x00ff00);
    for (int i = 0; i < 4; ++i) ix[i] = GLushort(i);
    color(0, 0, 1), glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, nullptr); CHECK(px() == 0x0000ff);
    for (int i = 0; i < 16; ++i) pos[1000 + i - 400] = quad[i], pos[i] = 9; // vertices 150 to 153
    color(1, 1, 0), glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, nullptr); CHECK(px() == 0x0000ff); // outside
    for (int i = 0; i < 4; ++i) ix[i] = GLushort(150 + i);
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, nullptr); CHECK(px() == 0xffff00);
    const float cyan[4] = {0, 1, 1, 1};
    glBufferSubData(GL_UNIFORM_BUFFER, 256, 16, cyan); // allowed while mapped persistently
    CHECK(ub[0] == 0 && ub[2] == 1);
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, nullptr); CHECK(px() == 0x00ffff);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE && ctx().persistent_maps == 2);
    color(1, 0, 1); CHECK(glUnmapBuffer(GL_UNIFORM_BUFFER) == GL_TRUE);
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, nullptr); CHECK(px() == 0xff00ff);
    glDeleteBuffers(3, bo); CHECK(ctx().persistent_maps == 0);
    glUseProgram(0), glDisableVertexAttribArray(0), glDeleteProgram(prog), glDeleteVertexArrays(1, &vao);
    CHECK(take_err() == GL_NO_ERROR);
    // Transform feedback into a mapped buffer next to bytes the client writes
    const GLuint tf = glCreateProgram(), vs = glCreateShader(GL_VERTEX_SHADER);
    const char* src = "#version 130\nout float x; void main() { x = float(gl_VertexID) + 5.0; gl_Position = vec4(0); }";
    const char* names[] = {"x"};
    glShaderSource(vs, 1, &src, nullptr), glCompileShader(vs), glAttachShader(tf, vs), glTransformFeedbackVaryings(tf, 1, names, GL_INTERLEAVED_ATTRIBS), glLinkProgram(tf);
    GLuint xb;
    glGenBuffers(1, &xb), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, xb);
    glBufferStorage(GL_TRANSFORM_FEEDBACK_BUFFER, 64, nullptr, P | C | W | R);
    auto* xm = static_cast<float*>(glMapBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 64, P | C | W | R));
    for (int i = 0; i < 16; ++i) xm[i] = -1;
    glUseProgram(tf), glEnable(GL_RASTERIZER_DISCARD), glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, 4), glEndTransformFeedback();
    xm[8] = 77;
    const GLsync f = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    const GLenum waited = glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000);
    CHECK(waited == GL_ALREADY_SIGNALED || waited == GL_CONDITION_SATISFIED);
    CHECK(xm[0] == 5 && xm[3] == 8 && xm[4] == -1 && xm[8] == 77);
    glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 2, 2), glEndTransformFeedback(), glFinish();
    CHECK(xm[0] == 7 && xm[1] == 8 && xm[2] == 7 && xm[8] == 77);
    glDisable(GL_RASTERIZER_DISCARD), glUseProgram(0), glDeleteSync(f), glDeleteBuffers(1, &xb), glDeleteProgram(tf), glDeleteShader(vs);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_bindings() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_vertex_attrib_binding") && listed_ext("GL_ARB_multi_bind"));
    GLint v = 0;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIB_BINDINGS, &v); CHECK(v == 16);
    glGetIntegerv(GL_MAX_VERTEX_ATTRIB_RELATIVE_OFFSET, &v); CHECK(v == 2047);
    GLuint vao, bo[3], name;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao), glGenBuffers(3, bo), glGenBuffers(1, &name);
    glGetIntegerIndexedvEXT(GL_VERTEX_BINDING_STRIDE, 3, &v); CHECK(v == 16);
    glGetVertexAttribiv(3, GL_VERTEX_ATTRIB_BINDING, &v); CHECK(v == 3);
    // Position at 4, colour at 16 of 24-byte elements, a per-instance offset, a constant at stride 0
    struct V { float pad, x, y, z; uint8_t c[4]; float end; };
    const V verts[4] = {{0, -1, -1, 0, {255, 0, 0, 255}, 0}, {0, 1, -1, 0, {255, 0, 0, 255}, 0}, {0, -1, 1, 0, {255, 0, 0, 255}, 0}, {0, 1, 1, 0, {255, 0, 0, 255}, 0}};
    const float offs[4] = {9, 0, 0, 0}, add[4] = {0, 0.2f, 0, 0};
    glBindBuffer(GL_ARRAY_BUFFER, bo[0]), glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, bo[1]), glBufferData(GL_ARRAY_BUFFER, sizeof(offs), offs, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, bo[2]), glBufferData(GL_ARRAY_BUFFER, sizeof(add), add, GL_STATIC_DRAW);
    const GLuint prog = program("#version 130\n#extension GL_ARB_explicit_attrib_location : require\n"
        "layout(location = 0) in vec3 p; layout(location = 1) in vec4 c; layout(location = 2) in vec2 o; layout(location = 3) in vec4 a;\n"
        "out vec4 f; void main() { gl_Position = vec4(p.xy + o, p.z, 1); f = c + a; }",
        "#version 130\nin vec4 f; out vec4 r; void main() { r = f; }", "p");
    glUseProgram(prog);
    for (GLuint i = 0; i < 4; ++i) glEnableVertexAttribArray(i);
    glVertexAttribFormat(0, 3, GL_FLOAT, GL_FALSE, 4), glVertexAttribFormat(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 16);
    glVertexAttribBinding(0, 5), glVertexAttribBinding(1, 5), glBindVertexBuffer(5, bo[0], 0, sizeof(V));
    glVertexAttribFormat(2, 2, GL_FLOAT, GL_FALSE, 0), glVertexBindingDivisor(2, 1), glBindVertexBuffer(2, bo[1], 0, 8);
    glVertexAttribFormat(3, 4, GL_FLOAT, GL_FALSE, 0), glBindVertexBuffer(3, bo[2], 0, 0);
    CHECK(take_err() == GL_NO_ERROR);
    auto px = [] {
        uint8_t p[4] = {};
        glReadPixels(kW / 2, kH / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        return p[0] << 16 | p[1] << 8 | p[2];
    };
    glClearColor(0, 0, 0, 0), glClear(GL_COLOR_BUFFER_BIT);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, 1); CHECK(px() == 0);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, 2); CHECK(px() == 0xff3300);
    glGetIntegerIndexedvEXT(GL_VERTEX_BINDING_BUFFER, 5, &v); CHECK(GLuint(v) == bo[0]);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &v); CHECK(GLuint(v) == bo[0]);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_RELATIVE_OFFSET, &v); CHECK(v == 16);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &v); CHECK(v == 1);
    // The old calls are format, binding and buffer in one
    glBindBuffer(GL_ARRAY_BUFFER, bo[0]), glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, reinterpret_cast<void*>(16));
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_BINDING, &v); CHECK(v == 1);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_RELATIVE_OFFSET, &v); CHECK(v == 0);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &v); CHECK(v == 0);
    glGetIntegerIndexedvEXT(GL_VERTEX_BINDING_STRIDE, 1, &v); CHECK(v == 4);
    GLint64 w = 0;
    glGetInteger64i_v(GL_VERTEX_BINDING_OFFSET, 1, &w); CHECK(w == 16);
    glVertexAttribBinding(1, 5), glVertexAttribDivisor(1, 3);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_BINDING, &v); CHECK(v == 1);
    CHECK_ERR(glVertexAttribFormat(16, 4, GL_FLOAT, GL_FALSE, 0), GL_INVALID_VALUE);
    CHECK_ERR(glVertexAttribFormat(0, 5, GL_FLOAT, GL_FALSE, 0), GL_INVALID_VALUE);
    CHECK_ERR(glVertexAttribFormat(0, 4, GL_FLOAT, GL_FALSE, 2048), GL_INVALID_VALUE);
    CHECK_ERR(glVertexAttribFormat(0, 4, GL_RGBA, GL_FALSE, 0), GL_INVALID_ENUM);
    CHECK_ERR(glVertexAttribIFormat(0, 4, GL_FLOAT, 0), GL_INVALID_ENUM);
    CHECK_ERR(glVertexAttribBinding(0, 16), GL_INVALID_VALUE);
    CHECK_ERR(glVertexAttribBinding(16, 0), GL_INVALID_VALUE);
    CHECK_ERR(glVertexBindingDivisor(16, 0), GL_INVALID_VALUE);
    CHECK_ERR(glBindVertexBuffer(16, bo[0], 0, 0), GL_INVALID_VALUE);
    CHECK_ERR(glBindVertexBuffer(0, bo[0], -1, 0), GL_INVALID_VALUE);
    CHECK_ERR(glBindVertexBuffer(0, bo[0], 0, -1), GL_INVALID_VALUE);
    CHECK_ERR(glGetIntegerIndexedvEXT(GL_VERTEX_BINDING_STRIDE, 16, &v), GL_INVALID_VALUE);
    // Several objects at once: a wrong entry leaves the others in effect
    const GLuint three[3] = {bo[0], name, bo[2]};
    const GLintptr off[3] = {0, 0, 4};
    const GLsizei stride[3] = {24, 0, 8};
    CHECK_ERR(glBindVertexBuffers(6, 3, three, off, stride), GL_INVALID_OPERATION);
    glGetIntegerIndexedvEXT(GL_VERTEX_BINDING_BUFFER, 8, &v); CHECK(GLuint(v) == bo[2]);
    glGetIntegerIndexedvEXT(GL_VERTEX_BINDING_STRIDE, 8, &v); CHECK(v == 8);
    glGetIntegerIndexedvEXT(GL_VERTEX_BINDING_BUFFER, 7, &v); CHECK(v == 0);
    glBindVertexBuffers(6, 3, nullptr, nullptr, nullptr), glGetIntegerIndexedvEXT(GL_VERTEX_BINDING_STRIDE, 8, &v); CHECK(v == 16);
    CHECK_ERR(glBindVertexBuffers(14, 3, nullptr, nullptr, nullptr), GL_INVALID_OPERATION);
    GLint generic = 0;
    glBindBuffer(GL_UNIFORM_BUFFER, bo[1]);
    const GLintptr uoff[3] = {0, 0, 3};
    const GLsizeiptr usz[3] = {16, 16, 16};
    glBindBuffersBase(GL_UNIFORM_BUFFER, 1, 3, nullptr); CHECK(take_err() == GL_NO_ERROR);
    const GLuint good[3] = {bo[0], 0, bo[2]};
    glBindBuffersBase(GL_UNIFORM_BUFFER, 1, 3, good); CHECK(take_err() == GL_NO_ERROR);
    glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, &generic); CHECK(GLuint(generic) == bo[1]);
    CHECK_ERR(glBindBuffersRange(GL_UNIFORM_BUFFER, 1, 3, good, uoff, usz), GL_INVALID_VALUE);
    glGetIntegerIndexedvEXT(GL_UNIFORM_BUFFER_SIZE, 1, &v); CHECK(v == 16);
    glGetIntegerIndexedvEXT(GL_UNIFORM_BUFFER_SIZE, 3, &v); CHECK(v == 0);
    glGetIntegerIndexedvEXT(GL_UNIFORM_BUFFER_BINDING, 3, &v); CHECK(GLuint(v) == bo[2]);
    glBindBuffersBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 3, good); CHECK(take_err() == GL_NO_ERROR);
    glGetIntegerIndexedvEXT(GL_TRANSFORM_FEEDBACK_BUFFER_BINDING, 2, &v); CHECK(GLuint(v) == bo[2]);
    glBindBuffersBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 3, nullptr);
    CHECK_ERR(glBindBuffersBase(GL_ARRAY_BUFFER, 0, 1, good), GL_INVALID_ENUM);
    CHECK_ERR(glBindBuffersBase(GL_UNIFORM_BUFFER, kMaxUboBindings, 1, good), GL_INVALID_OPERATION);
    CHECK_ERR(glBindBuffersBase(GL_UNIFORM_BUFFER, 0, -1, good), GL_INVALID_VALUE);
    GLuint tex[2], smp;
    glGenTextures(2, tex), glGenSamplers(1, &smp);
    glActiveTexture(GL_TEXTURE0), glBindTexture(GL_TEXTURE_2D, tex[0]), glBindTexture(GL_TEXTURE_2D, 0);
    CHECK_ERR(glBindTextures(2, 2, tex), GL_INVALID_OPERATION); // the second one has no target yet
    glActiveTexture(GL_TEXTURE2), glGetIntegerv(GL_TEXTURE_BINDING_2D, &v); CHECK(GLuint(v) == tex[0]);
    glBindTextures(2, 1, nullptr), glGetIntegerv(GL_TEXTURE_BINDING_2D, &v); CHECK(v == 0);
    glBindSamplers(2, 1, &smp), glGetIntegerv(GL_SAMPLER_BINDING, &v); CHECK(GLuint(v) == smp);
    glBindSamplers(2, 1, nullptr), glGetIntegerv(GL_SAMPLER_BINDING, &v); CHECK(v == 0);
    const GLuint none = 999;
    CHECK_ERR(glBindSamplers(2, 1, &none), GL_INVALID_OPERATION);
    CHECK_ERR(glBindTextures(0, 1000, nullptr), GL_INVALID_OPERATION);
    glActiveTexture(GL_TEXTURE0);
    glDeleteBuffers(3, bo), glGetIntegerIndexedvEXT(GL_VERTEX_BINDING_BUFFER, 5, &v); CHECK(v == 0);
    glUseProgram(0), glDeleteProgram(prog), glBindVertexArray(0), glDeleteVertexArrays(1, &vao);
    glDeleteTextures(2, tex), glDeleteSamplers(1, &smp), glDeleteBuffers(1, &name);
    CHECK(take_err() == GL_NO_ERROR);
}

// Two objects record in turns, gs: through a geometry shader that doubles the points
void test_feedback_objects(bool gs) {
    HwScope hw;
    const GLuint prog = glCreateProgram();
    auto add = [&](GLenum stage, const char* src) {
        const GLuint s = glCreateShader(stage);
        glShaderSource(s, 1, &src, nullptr), glCompileShader(s), glAttachShader(prog, s), glDeleteShader(s);
    };
    add(GL_VERTEX_SHADER, "#version 150\nout float v; uniform float base; void main() { v = base + float(gl_VertexID); gl_Position = vec4(0, 0, 0, 1); }");
    if (gs) add(GL_GEOMETRY_SHADER, "#version 150\nlayout(points) in; layout(points, max_vertices = 2) out; in float v[]; out float x;\n"
                "void main() { gl_Position = gl_in[0].gl_Position; x = v[0]; EmitVertex(); EndPrimitive(); gl_Position = gl_in[0].gl_Position; x = v[0] + 0.5; EmitVertex(); EndPrimitive(); }");
    const char* name = gs ? "x" : "v";
    glTransformFeedbackVaryings(prog, 1, &name, GL_INTERLEAVED_ATTRIBS), glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok); CHECK(ok);
    GLuint o[2], bo[2], q[3];
    glGenTransformFeedbacks(2, o), glGenBuffers(2, bo), glGenQueries(3, q);
    CHECK(!glIsTransformFeedback(o[0]));
    CHECK_ERR(glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 99), GL_INVALID_OPERATION);
    CHECK_ERR(glBindTransformFeedback(GL_TEXTURE_2D, 0), GL_INVALID_ENUM);
    CHECK_ERR(glDrawTransformFeedback(GL_POINTS, o[0]), GL_INVALID_VALUE);
    std::vector<float> none(32, -1.0f);
    for (int i = 0; i < 2; ++i) {
        glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, o[i]);
        glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, bo[i]), glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 128, none.data(), GL_STATIC_DRAW);
    }
    CHECK(glIsTransformFeedback(o[0]));
    CHECK_ERR(glPauseTransformFeedback(), GL_INVALID_OPERATION);
    CHECK_ERR(glResumeTransformFeedback(), GL_INVALID_OPERATION);
    CHECK_ERR(glDrawTransformFeedback(GL_POINTS, o[0]), GL_INVALID_OPERATION); // never ended
    glUseProgram(prog), glEnable(GL_RASTERIZER_DISCARD);
    const GLint base = glGetUniformLocation(prog, "base");
    const GLuint k = gs ? 2 : 1;
    GLint v = 0;
    glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q[0]), glBeginQuery(GL_PRIMITIVES_GENERATED, q[1]);
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, o[0]), glBeginTransformFeedback(GL_POINTS);
    glUniform1f(base, 10), glDrawArrays(GL_POINTS, 0, 2);
    CHECK_ERR(glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, o[1]), GL_INVALID_OPERATION);
    CHECK_ERR(glBeginTransformFeedback(GL_POINTS), GL_INVALID_OPERATION);
    glPauseTransformFeedback(), glDrawArrays(GL_POINTS, 0, 3); // generated, not recorded
    glGetIntegerv(GL_TRANSFORM_FEEDBACK_PAUSED, &v); CHECK(v);
    CHECK_ERR(glPauseTransformFeedback(), GL_INVALID_OPERATION);
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, o[1]);
    glGetIntegerv(GL_TRANSFORM_FEEDBACK_PAUSED, &v); CHECK(!v);
    glGetIntegerv(GL_TRANSFORM_FEEDBACK_BINDING, &v); CHECK(GLuint(v) == o[1]);
    CHECK_ERR(glDeleteTransformFeedbacks(1, o), GL_INVALID_OPERATION); // active
    CHECK_ERR(glLinkProgram(prog), GL_INVALID_OPERATION);
    glBeginTransformFeedback(GL_POINTS), glUniform1f(base, 20), glDrawArrays(GL_POINTS, 0, 1), glPauseTransformFeedback();
    glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN), glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q[2]);
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, o[0]);
    glUseProgram(0);
    CHECK_ERR(glResumeTransformFeedback(), GL_INVALID_OPERATION);
    glUseProgram(prog), glResumeTransformFeedback();
    glUniform1f(base, 12), glDrawArrays(GL_POINTS, 0, 3), glUniform1f(base, 15), glDrawArrays(GL_POINTS, 0, 1), glEndTransformFeedback();
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, o[1]), glResumeTransformFeedback(), glUniform1f(base, 21), glDrawArrays(GL_POINTS, 0, 2), glEndTransformFeedback();
    glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN), glEndQuery(GL_PRIMITIVES_GENERATED);
    CHECK(take_err() == GL_NO_ERROR);
    GLuint n[3];
    for (int i = 0; i < 3; ++i) glGetQueryObjectuiv(q[i], GL_QUERY_RESULT, &n[i]);
    CHECK(n[0] == 3 * k && n[1] == 12 * k && n[2] == 6 * k);
    for (GLuint i = 0; i < 2; ++i) {
        float f[32];
        glBindBuffer(GL_ARRAY_BUFFER, bo[i]), glGetBufferSubData(GL_ARRAY_BUFFER, 0, 128, f);
        const GLuint want = i ? 3 : 6;
        bool same = true;
        for (GLuint e = 0; e < 32; ++e) same &= f[e] == (e < want * k ? float(i ? 20 : 10) + float(e) / float(k) : -1.0f);
        CHECK(same);
    }
    // Drawing as many vertices as were recorded
    glBeginQuery(GL_PRIMITIVES_GENERATED, q[1]), glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 0);
    glDrawTransformFeedback(GL_POINTS, o[0]), glDrawTransformFeedbackInstanced(GL_POINTS, o[1], 3), glEndQuery(GL_PRIMITIVES_GENERATED);
    glGetQueryObjectuiv(q[1], GL_QUERY_RESULT, &n[1]); CHECK(n[1] == (6 * k + 9 * k) * k);
    CHECK_ERR(glDrawTransformFeedback(GL_POINTS, 99), GL_INVALID_VALUE);
    glDeleteBuffers(2, bo), glDeleteTransformFeedbacks(2, o), glDeleteQueries(3, q);
    CHECK(!glIsTransformFeedback(o[0]));
    glDisable(GL_RASTERIZER_DISCARD), glUseProgram(0), glDeleteProgram(prog);
    CHECK(take_err() == GL_NO_ERROR);
}

// Several interleaved buffers and components left out of the record
void test_feedback_layout() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_transform_feedback3"));
    GLint v = 0;
    glGetIntegerv(GL_MAX_VERTEX_STREAMS, &v); CHECK(v == (listed_ext("GL_ARB_gpu_shader5") ? 4 : 1));
    const GLuint prog = program("#version 130\nout vec2 a; out float b; void main() { a = vec2(gl_VertexID, 10 + gl_VertexID); b = 20. + float(gl_VertexID); gl_Position = vec4(0, 0, 0, 1); }",
                                "#version 130\nout vec4 o; void main() { o = vec4(1); }", nullptr);
    const char* sep[] = {"a", "gl_NextBuffer"};
    CHECK_ERR(glTransformFeedbackVaryings(prog, 2, sep, GL_SEPARATE_ATTRIBS), GL_INVALID_OPERATION);
    sep[1] = "gl_SkipComponents2"; CHECK_ERR(glTransformFeedbackVaryings(prog, 2, sep, GL_SEPARATE_ATTRIBS), GL_INVALID_OPERATION);
    const char* next[] = {"gl_NextBuffer", "gl_NextBuffer", "gl_NextBuffer", "gl_NextBuffer"};
    CHECK_ERR(glTransformFeedbackVaryings(prog, 4, next, GL_INTERLEAVED_ATTRIBS), GL_INVALID_OPERATION);
    GLint ok = 1;
    const char* bad[] = {"gl_SkipComponents5"};
    glTransformFeedbackVaryings(prog, 1, bad, GL_INTERLEAVED_ATTRIBS), glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok); CHECK(!ok);
    // Buffer 0: b; buffer 1: nothing; buffer 2: one component free, a, two free
    const char* names[] = {"b", "gl_NextBuffer", "gl_NextBuffer", "gl_SkipComponents1", "a", "gl_SkipComponents2"};
    glTransformFeedbackVaryings(prog, 6, names, GL_INTERLEAVED_ATTRIBS), glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok); CHECK(ok);
    glGetProgramiv(prog, GL_TRANSFORM_FEEDBACK_VARYINGS, &v); CHECK(v == 6);
    const struct { GLenum type; GLsizei size; } want[6] = {{GL_FLOAT, 1}, {GL_NONE, 0}, {GL_NONE, 0}, {GL_NONE, 1}, {GL_FLOAT_VEC2, 1}, {GL_NONE, 2}};
    for (GLuint i = 0; i < 6; ++i) {
        char nm[32];
        GLsizei size = -1;
        GLenum type = 1;
        glGetTransformFeedbackVarying(prog, i, sizeof(nm), nullptr, &size, &type, nm);
        CHECK(!strcmp(nm, names[i]) && size == want[i].size && type == want[i].type);
    }
    CHECK(glGetProgramResourceIndex(prog, GL_TRANSFORM_FEEDBACK_VARYING, "gl_NextBuffer") == GL_INVALID_INDEX);
    CHECK(glGetProgramResourceIndex(prog, GL_TRANSFORM_FEEDBACK_VARYING, "a") == 4);
    GLuint bo[2], q;
    const std::vector<float> fill(32, -1.0f);
    glGenBuffers(2, bo), glGenQueries(1, &q);
    for (GLuint i = 0; i < 2; ++i) glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, i * 2, bo[i]), glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 128, fill.data(), GL_STATIC_DRAW);
    glUseProgram(prog), glEnable(GL_RASTERIZER_DISCARD);
    CHECK_ERR(glBeginQueryIndexed(GL_PRIMITIVES_GENERATED, 4, q), GL_INVALID_VALUE);
    CHECK_ERR(glBeginQueryIndexed(GL_SAMPLES_PASSED, 1, q), GL_INVALID_VALUE);
    CHECK_ERR(glBeginQueryIndexed(GL_TEXTURE_2D, 1, q), GL_INVALID_ENUM);
    CHECK_ERR(glEndQueryIndexed(GL_PRIMITIVES_GENERATED, 0), GL_INVALID_OPERATION);
    glBeginQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 0, q);
    glGetQueryIndexediv(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 0, GL_CURRENT_QUERY, &v); CHECK(GLuint(v) == q);
    CHECK_ERR(glGetQueryIndexediv(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 4, GL_CURRENT_QUERY, &v), GL_INVALID_VALUE);
    glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, 3), glEndTransformFeedback();
    glEndQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 0);
    GLuint n = 0;
    glGetQueryObjectuiv(q, GL_QUERY_RESULT, &n); CHECK(n == 3);
    float f[32];
    glBindBuffer(GL_ARRAY_BUFFER, bo[0]), glGetBufferSubData(GL_ARRAY_BUFFER, 0, 128, f);
    for (int i = 0; i < 32; ++i) CHECK(f[i] == (i < 3 ? 20.0f + float(i) : -1.0f));
    glBindBuffer(GL_ARRAY_BUFFER, bo[1]), glGetBufferSubData(GL_ARRAY_BUFFER, 0, 128, f);
    for (int i = 0; i < 32; ++i) CHECK(f[i] == (i < 15 && i % 5 == 1 ? float(i / 5) : i < 15 && i % 5 == 2 ? 10.0f + float(i / 5) : -1.0f));
    // Only components left out: nothing is written
    const char* skip[] = {"gl_SkipComponents4", "gl_NextBuffer", "b"};
    glTransformFeedbackVaryings(prog, 3, skip, GL_INTERLEAVED_ATTRIBS), glLinkProgram(prog), glUseProgram(prog);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, bo[1]), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 1, bo[0]);
    glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 4, 5), glEndTransformFeedback();
    float w[32];
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, 128, w); CHECK(!memcmp(w, f, sizeof(f)));
    glBindBuffer(GL_ARRAY_BUFFER, bo[0]), glGetBufferSubData(GL_ARRAY_BUFFER, 0, 128, f);
    for (int i = 0; i < 5; ++i) CHECK(f[i] == 24.0f + float(i));
    glDrawTransformFeedbackStream(GL_POINTS, 0, 0), glDrawTransformFeedbackStreamInstanced(GL_POINTS, 0, 0, 2);
    CHECK_ERR(glDrawTransformFeedbackStream(GL_POINTS, 0, 4), GL_INVALID_VALUE);
    for (GLuint i = 0; i < 3; ++i) glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, i, 0);
    glDeleteBuffers(2, bo), glDeleteQueries(1, &q), glDisable(GL_RASTERIZER_DISCARD), glUseProgram(0), glDeleteProgram(prog);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_sample_shading() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_sample_shading"));
    if (!listed_ext("GL_ARB_sample_shading")) return;
    GLfloat f = -1;
    glGetFloatv(GL_MIN_SAMPLE_SHADING_VALUE, &f); CHECK(f == 0.0f && !glIsEnabled(GL_SAMPLE_SHADING));
    glPushAttrib(GL_MULTISAMPLE_BIT);
    glMinSampleShading(1.5f), glGetFloatv(GL_MIN_SAMPLE_SHADING_VALUE, &f); CHECK(f == 1.0f);
    glEnable(GL_SAMPLE_SHADING); CHECK(glIsEnabled(GL_SAMPLE_SHADING));
    glPopAttrib(), glGetFloatv(GL_MIN_SAMPLE_SHADING_VALUE, &f); CHECK(f == 0.0f && !glIsEnabled(GL_SAMPLE_SHADING));
#define SS "#version 130\n#extension GL_ARB_sample_shading : require\n"
    CHECK(compile_log(GL_FRAGMENT_SHADER, "#version 130\nvoid main() { gl_FragColor = vec4(gl_NumSamples); }").find("GL_ARB_sample_shading") != std::string::npos);
    CHECK(compile_log(GL_FRAGMENT_SHADER, SS "void main() { gl_SampleID = 1; }") != "");
    CHECK(compile_log(GL_VERTEX_SHADER, SS "void main() { gl_Position = vec4(gl_SampleID); }") != "");
    const char* vs = "#version 130\nin vec4 p; void main() { gl_Position = p; }";
    const GLuint ids = program(vs, SS "out vec4 o; void main() { o = vec4(float(gl_SampleID + 1) / 8., float(gl_NumSamples) / 8., gl_SamplePosition); }", nullptr);
    const GLuint mask = program(vs, SS "out vec4 o; void main() { gl_SampleMask[0] = 5; o = vec4(1); }", nullptr);
    const GLuint coord = program(vs, "#version 130\nout vec4 o; void main() { o = vec4(fract(gl_FragCoord.xy), 0, 1); }", nullptr);
    const GLuint show = program(vs, "#version 150\nuniform sampler2DMS s; uniform int n; out vec4 o; void main() { o = texelFetch(s, ivec2(gl_FragCoord.xy), n); }", nullptr);
    CHECK(ids && mask && coord && show && glGetUniformLocation(ids, "gl_NumSamples") == -1);
    GLuint t[2], fb[2], va, vb;
    glGenTextures(2, t), glGenFramebuffers(2, fb), glGenVertexArrays(1, &va), glBindVertexArray(va), glGenBuffers(1, &vb), glBindBuffer(GL_ARRAY_BUFFER, vb);
    const float quad[12] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW), glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[0]), glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA32F, 4, 4, GL_TRUE);
    glBindTexture(GL_TEXTURE_2D, t[1]), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 4, 4, 0, GL_RGBA, GL_FLOAT, nullptr), glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, fb[0]), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, t[0], 0);
    glBindFramebuffer(GL_FRAMEBUFFER, fb[1]), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[1], 0);
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp), glViewport(0, 0, 4, 4);
    float pos[4][2];
    glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
    for (GLuint i = 0; i < 4; ++i) glGetMultisamplefv(GL_SAMPLE_POSITION, i, pos[i]);
    auto texel = [&](int i, float* px) {
        glBindFramebuffer(GL_FRAMEBUFFER, fb[1]), glUseProgram(show), glUniform1i(glGetUniformLocation(show, "n"), i), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[0]);
        glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(1, 1, 1, 1, GL_RGBA, GL_FLOAT, px), glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
    };
    float px[4];
    glUseProgram(ids), glDrawArrays(GL_TRIANGLES, 0, 3);
    for (int i = 0; i < 4; ++i) {
        texel(i, px);
        CHECK(px[0] == float(i + 1) / 8 && px[1] == 0.5f && feq(px[2], pos[i][0]) && feq(px[3], pos[i][1]));
    }
    glClear(GL_COLOR_BUFFER_BIT), glUseProgram(mask), glDrawArrays(GL_TRIANGLES, 0, 3);
    for (int i = 0; i < 4; ++i) texel(i, px), px[0] == (i & 1 ? 0.0f : 1.0f) ? (void)0 : (void)(++g_fail, std::printf("  sample %d: %f\n", i, double(px[0])));
    // One invocation per sample sees the coordinates of its sample, half of them at 0.5
    for (int on : {0, 1, 0}) {
        on ? glEnable(GL_SAMPLE_SHADING) : glDisable(GL_SAMPLE_SHADING), glMinSampleShading(1.0f);
        glUseProgram(coord), glDrawArrays(GL_TRIANGLES, 0, 3);
        for (int i = 0; i < 4; ++i) {
            texel(i, px);
            CHECK(feq(px[0], on ? pos[i][0] : 0.5f) && feq(px[1], on ? pos[i][1] : 0.5f));
        }
    }
    glDisable(GL_SAMPLE_SHADING), glMinSampleShading(0.0f);
    // Without samples the only one is 0
    glBindFramebuffer(GL_FRAMEBUFFER, fb[1]), glUseProgram(ids), glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(1, 1, 1, 1, GL_RGBA, GL_FLOAT, px);
    CHECK(px[0] == 0.125f && px[1] == 0.125f && px[2] == 0.5f && px[3] == 0.5f);
    const GLuint none = program(vs, "#version 130\n#extension GL_ARB_sample_shading : require\nout vec4 o; void main() { gl_SampleMask[0] = 0; o = vec4(0.25); }", nullptr);
    glUseProgram(none), glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(1, 1, 1, 1, GL_RGBA, GL_FLOAT, px);
    CHECK(px[0] == 0.25f); // no samples to mask
    for (int ms : {1, 0}) {
        glBindFramebuffer(GL_FRAMEBUFFER, fb[0]), glClear(GL_COLOR_BUFFER_BIT), glUseProgram(none), ms ? glEnable(GL_MULTISAMPLE) : glDisable(GL_MULTISAMPLE);
        glDrawArrays(GL_TRIANGLES, 0, 3), texel(3, px);
        CHECK(px[0] == (ms ? 0.0f : 0.25f));
    }
    glEnable(GL_MULTISAMPLE), glDeleteProgram(none);
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glUseProgram(0), glBindVertexArray(0), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
    glDeleteFramebuffers(2, fb), glDeleteTextures(2, t), glDeleteVertexArrays(1, &va), glDeleteBuffers(1, &vb);
    glViewport(vp[0], vp[1], vp[2], vp[3]), glDeleteProgram(ids), glDeleteProgram(mask), glDeleteProgram(coord), glDeleteProgram(show);
    CHECK(take_err() == GL_NO_ERROR);
#undef SS
}

void test_named_objects() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_direct_state_access") && listed_ext("GL_ARB_query_buffer_object"));
    GLint v = 0;
    GLuint bo[2], tex[4], fb[2], rb, vao, q, smp, name;
    // Buffers: no binding changes
    glCreateBuffers(2, bo); CHECK(glIsBuffer(bo[0]) && glIsBuffer(bo[1]));
    glGenBuffers(1, &name);
    CHECK_ERR(glNamedBufferData(name, 16, nullptr, GL_STATIC_DRAW), GL_INVALID_OPERATION); // a name only
    CHECK_ERR(glNamedBufferData(0, 16, nullptr, GL_STATIC_DRAW), GL_INVALID_OPERATION);
    glBindBuffer(GL_COPY_WRITE_BUFFER, name);
    const uint32_t words[4] = {1, 2, 3, 4};
    uint32_t got[4] = {};
    glNamedBufferData(bo[0], 16, words, GL_STATIC_DRAW), glNamedBufferStorage(bo[1], 16, nullptr, GL_MAP_READ_BIT | GL_DYNAMIC_STORAGE_BIT);
    glCopyNamedBufferSubData(bo[0], bo[1], 0, 4, 12), glNamedBufferSubData(bo[1], 0, 4, words + 3);
    glGetNamedBufferSubData(bo[1], 0, 16, got); CHECK(got[0] == 4 && got[1] == 1 && got[3] == 3);
    glGetNamedBufferParameteriv(bo[1], GL_BUFFER_SIZE, &v); CHECK(v == 16);
    void* p = glMapNamedBufferRange(bo[1], 4, 8, GL_MAP_READ_BIT), *pq = nullptr;
    glGetNamedBufferPointerv(bo[1], GL_BUFFER_MAP_POINTER, &pq); CHECK(p && p == pq && *static_cast<uint32_t*>(p) == 1);
    CHECK(glUnmapNamedBuffer(bo[1]));
    CHECK_ERR(glMapNamedBufferRange(bo[1], 0, 8, GL_MAP_WRITE_BIT), GL_INVALID_OPERATION);
    glClearNamedBufferData(bo[0], GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, words + 1), glGetNamedBufferSubData(bo[0], 0, 16, got); CHECK(got[0] == 2 && got[3] == 2);
    glGetIntegerv(GL_COPY_WRITE_BUFFER, &v); CHECK(GLuint(v) == name);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    CHECK(take_err() == GL_NO_ERROR);
    // Textures: also while a list is compiled
    glGenTextures(1, &name);
    CHECK_ERR(glTextureParameteri(name, GL_TEXTURE_MIN_FILTER, GL_NEAREST), GL_INVALID_OPERATION);
    CHECK_ERR(glCreateTextures(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 1, tex), GL_INVALID_ENUM);
    glCreateTextures(GL_TEXTURE_2D, 1, tex), glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, tex + 1), glCreateTextures(GL_TEXTURE_1D_ARRAY, 1, tex + 2), glCreateTextures(GL_TEXTURE_2D, 1, tex + 3);
    CHECK(glIsTexture(tex[0]));
    glActiveTexture(GL_TEXTURE0), glBindTexture(GL_TEXTURE_2D, tex[3]);
    const uint8_t red[4] = {255, 0, 0, 255}, px[4] = {9, 8, 7, 6};
    uint8_t out[6 * 4] = {}, faces[6 * 2 * 4];
    for (size_t i = 0; i < sizeof(faces); ++i) faces[i] = uint8_t(i);
    const GLuint list = glGenLists(1);
    glNewList(list, GL_COMPILE), glTextureStorage2D(tex[0], 1, GL_RGBA8, 1, 1), glTextureSubImage2D(tex[0], 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px), glEndList();
    glGetTextureImage(tex[0], 0, GL_RGBA, GL_UNSIGNED_BYTE, 4, out); CHECK(out[0] == 9 && out[3] == 6);
    glDeleteLists(list, 1);
    CHECK_ERR(glGetTextureImage(tex[0], 0, GL_RGBA, GL_UNSIGNED_BYTE, 3, out), GL_INVALID_OPERATION);
    CHECK_ERR(glTextureStorage3D(tex[1], 1, GL_RGBA8, 1, 1, 6), GL_INVALID_OPERATION);
    CHECK_ERR(glTextureSubImage3D(tex[0], 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px), GL_INVALID_OPERATION);
    glTextureStorage2D(tex[1], 1, GL_RGBA8, 1, 1);
    CHECK_ERR(glTextureSubImage3D(tex[1], 0, 0, 0, 3, 1, 1, 4, GL_RGBA, GL_UNSIGNED_BYTE, faces), GL_INVALID_VALUE);
    glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 2), glTextureSubImage3D(tex[1], 0, 0, 0, 0, 1, 1, 6, GL_RGBA, GL_UNSIGNED_BYTE, faces), glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 0);
    glGetTextureImage(tex[1], 0, GL_RGBA, GL_UNSIGNED_BYTE, 24, out); CHECK(out[0] == 0 && out[4] == 8 && out[20] == 40);
    glTextureStorage2D(tex[2], 1, GL_RGBA8, 1, 2), glTextureSubImage2D(tex[2], 0, 0, 0, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, faces);
    glGetTextureImage(tex[2], 0, GL_RGBA, GL_UNSIGNED_BYTE, 8, out); CHECK(out[7] == 7);
    glTextureParameteri(tex[0], GL_TEXTURE_MAG_FILTER, GL_NEAREST), glGetTextureParameteriv(tex[0], GL_TEXTURE_MAG_FILTER, &v); CHECK(v == GL_NEAREST);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &v); CHECK(v == GL_LINEAR); // tex[3]
    glGetTextureParameteriv(tex[1], GL_TEXTURE_TARGET, &v); CHECK(v == GL_TEXTURE_CUBE_MAP);
    glGetTextureLevelParameteriv(tex[1], 0, GL_TEXTURE_WIDTH, &v); CHECK(v == 1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &v); CHECK(GLuint(v) == tex[3]);
    glBindTextureUnit(1, tex[0]), glActiveTexture(GL_TEXTURE1), glGetIntegerv(GL_TEXTURE_BINDING_2D, &v), glActiveTexture(GL_TEXTURE0); CHECK(GLuint(v) == tex[0]);
    CHECK_ERR(glBindTextureUnit(1000, tex[0]), GL_INVALID_VALUE);
    CHECK_ERR(glBindTextureUnit(1, name), GL_INVALID_OPERATION);
    CHECK(take_err() == GL_NO_ERROR);
    // Framebuffers and renderbuffers; the window stays bound
    glCreateFramebuffers(2, fb), glCreateRenderbuffers(1, &rb); CHECK(glIsFramebuffer(fb[0]) && glIsRenderbuffer(rb));
    glNamedRenderbufferStorage(rb, GL_RGBA8, 4, 4), glGetNamedRenderbufferParameteriv(rb, GL_RENDERBUFFER_WIDTH, &v); CHECK(v == 4);
    glNamedFramebufferRenderbuffer(fb[0], GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb), glNamedFramebufferTexture(fb[1], GL_COLOR_ATTACHMENT1, tex[0], 0);
    CHECK(glCheckNamedFramebufferStatus(fb[0], GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLenum draws[2] = {GL_NONE, GL_COLOR_ATTACHMENT1};
    glNamedFramebufferDrawBuffers(fb[1], 2, draws), glNamedFramebufferReadBuffer(fb[1], GL_COLOR_ATTACHMENT1);
    CHECK(glCheckNamedFramebufferStatus(fb[1], GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const float green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};
    glClearNamedFramebufferfv(fb[0], GL_COLOR, 0, green), glClearNamedFramebufferfv(fb[1], GL_COLOR, 1, blue);
    glGetTextureImage(tex[0], 0, GL_RGBA, GL_UNSIGNED_BYTE, 4, out); CHECK(out[0] == 0 && out[2] == 255);
    glBlitNamedFramebuffer(fb[0], fb[1], 0, 0, 1, 1, 0, 0, 1, 1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glGetTextureImage(tex[0], 0, GL_RGBA, GL_UNSIGNED_BYTE, 4, out); CHECK(out[1] == 255 && out[2] == 0);
    glBlitNamedFramebuffer(fb[0], 0, 0, 0, 4, 4, 0, 0, kW, kH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out); CHECK(out[1] == 255 && out[0] == 0);
    glNamedFramebufferTextureLayer(fb[1], GL_COLOR_ATTACHMENT1, tex[1], 0, 4);
    glGetNamedFramebufferAttachmentParameteriv(fb[1], GL_COLOR_ATTACHMENT1, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE, &v); CHECK(v == GL_TEXTURE_CUBE_MAP_POSITIVE_X + 4);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &v); CHECK(v == 0);
    CHECK_ERR(glCheckNamedFramebufferStatus(99, GL_FRAMEBUFFER), GL_INVALID_OPERATION);
    CHECK_ERR(glCheckNamedFramebufferStatus(0, GL_TEXTURE_2D), GL_INVALID_ENUM);
    CHECK_ERR(glNamedRenderbufferStorage(99, GL_RGBA8, 4, 4), GL_INVALID_OPERATION);
    CHECK_ERR(glNamedRenderbufferStorageMultisample(rb, 1000, GL_RGBA8, 4, 4), GL_INVALID_OPERATION);
    CHECK_ERR(glNamedFramebufferParameteri(fb[0], GL_TEXTURE_2D, 1), GL_INVALID_ENUM);
    CHECK(take_err() == GL_NO_ERROR);
    // Vertex arrays of an object that is not bound
    glCreateVertexArrays(1, &vao); CHECK(glIsVertexArray(vao));
    glEnableVertexArrayAttrib(vao, 2), glVertexArrayAttribFormat(vao, 2, 3, GL_FLOAT, GL_FALSE, 8), glVertexArrayAttribBinding(vao, 2, 1);
    glVertexArrayVertexBuffer(vao, 1, bo[0], 4, 12), glVertexArrayBindingDivisor(vao, 1, 2), glVertexArrayElementBuffer(vao, bo[1]);
    glGetVertexArrayIndexediv(vao, 2, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &v); CHECK(v == 1);
    glGetVertexArrayIndexediv(vao, 2, GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &v); CHECK(v == 2);
    glGetVertexArrayiv(vao, GL_ELEMENT_ARRAY_BUFFER_BINDING, &v); CHECK(GLuint(v) == bo[1]);
    GLint64 w = 0;
    glGetVertexArrayIndexed64iv(vao, 1, GL_VERTEX_BINDING_OFFSET, &w); CHECK(w == 4);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &v); CHECK(v == 0);
    glBindVertexArray(vao), glEnableVertexArrayAttrib(0, 3), glGetVertexAttribiv(3, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &v); CHECK(v == 0);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &v), glBindVertexArray(0); CHECK(v == 1);
    glGetVertexAttribiv(3, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &v), glDisableVertexAttribArray(3); CHECK(v == 1);
    CHECK_ERR(glEnableVertexArrayAttrib(99, 0), GL_INVALID_OPERATION);
    CHECK_ERR(glGetVertexArrayiv(vao, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &v), GL_INVALID_ENUM);
    CHECK_ERR(glVertexArrayElementBuffer(vao, 99), GL_INVALID_OPERATION);
    // Queries into buffers
    CHECK_ERR(glCreateQueries(GL_TEXTURE_2D, 1, &q), GL_INVALID_ENUM);
    glCreateQueries(GL_SAMPLES_PASSED, 1, &q), glCreateSamplers(1, &smp); CHECK(glIsQuery(q) && glIsSampler(smp));
    glGetQueryObjectiv(q, GL_QUERY_TARGET, &v); CHECK(v == GL_SAMPLES_PASSED);
    CHECK_ERR(glBeginQuery(GL_PRIMITIVES_GENERATED, q), GL_INVALID_OPERATION);
    glBeginQuery(GL_SAMPLES_PASSED, q), glRectf(-1, -1, 1, 1), glEndQuery(GL_SAMPLES_PASSED);
    glGetQueryBufferObjectuiv(q, bo[0], GL_QUERY_RESULT, 4), glGetNamedBufferSubData(bo[0], 0, 16, got); CHECK(got[0] == 2 && got[1] == GLuint(kW * kH) && got[2] == 2);
    glBindBuffer(GL_QUERY_BUFFER, bo[0]), glGetQueryObjectui64v(q, GL_QUERY_RESULT_AVAILABLE, reinterpret_cast<GLuint64*>(8)), glBindBuffer(GL_QUERY_BUFFER, 0);
    glGetNamedBufferSubData(bo[0], 0, 16, got); CHECK(got[2] == 1 && got[3] == 0);
    CHECK_ERR(glGetQueryBufferObjectuiv(q, bo[0], GL_QUERY_RESULT, 14), GL_INVALID_OPERATION);
    CHECK_ERR(glGetQueryBufferObjectuiv(q, bo[0], GL_QUERY_RESULT, -4), GL_INVALID_VALUE);
    CHECK_ERR(glGetQueryBufferObjectuiv(q, 99, GL_QUERY_RESULT, 0), GL_INVALID_OPERATION);
    // Transform feedback bindings
    GLuint xfb, pipe;
    glCreateTransformFeedbacks(1, &xfb), glCreateProgramPipelines(1, &pipe); CHECK(glIsTransformFeedback(xfb) && glIsProgramPipeline(pipe));
    glTransformFeedbackBufferRange(xfb, 1, bo[0], 4, 8), glGetTransformFeedbacki64_v(xfb, GL_TRANSFORM_FEEDBACK_BUFFER_START, 1, &w); CHECK(w == 4);
    glGetTransformFeedbacki_v(xfb, GL_TRANSFORM_FEEDBACK_BUFFER_BINDING, 1, &v); CHECK(GLuint(v) == bo[0]);
    glGetTransformFeedbacki_v(0, GL_TRANSFORM_FEEDBACK_BUFFER_BINDING, 1, &v); CHECK(v == 0);
    CHECK_ERR(glTransformFeedbackBufferBase(99, 0, bo[0]), GL_INVALID_OPERATION);
    CHECK_ERR(glTransformFeedbackBufferBase(xfb, 0, 99), GL_INVALID_VALUE);
    CHECK_ERR(glTransformFeedbackBufferBase(xfb, 9, bo[0]), GL_INVALID_VALUE);
    glDeleteTransformFeedbacks(1, &xfb), glDeleteProgramPipelines(1, &pipe), glDeleteSamplers(1, &smp), glDeleteQueries(1, &q), glDeleteVertexArrays(1, &vao);
    glDeleteFramebuffers(2, fb), glDeleteRenderbuffers(1, &rb), glDeleteTextures(4, tex), glDeleteTextures(1, &name), glDeleteBuffers(2, bo);
    (void)red;
    CHECK(take_err() == GL_NO_ERROR);
}

// --- GL_ARB_viewport_array, GL_ARB_fragment_layer_viewport, GL_AMD_vertex_shader_layer / _viewport_index -----------
void test_viewport_state() {
    GLint n = 0, iv[4];
    GLfloat f[4];
    GLdouble d[4];
    glGetIntegerv(GL_MAX_VIEWPORTS, &n), glGetFloatv(GL_VIEWPORT_BOUNDS_RANGE, f);
    CHECK(n == 16 && f[0] <= -32768.0f && f[1] >= 32767.0f);
    glGetIntegerv(GL_LAYER_PROVOKING_VERTEX, iv); CHECK(iv[0] == GL_UNDEFINED_VERTEX); CHECK(take_err() == GL_NO_ERROR);
    // Commands without an index set every viewport
    glViewport(1, 2, 30, 40), glDepthRange(0.25, 0.75), glScissor(3, 4, 50, 60);
    for (GLuint i : {0u, 1u, 15u}) {
        glGetFloati_v(GL_VIEWPORT, i, f); CHECK(f[0] == 1 && f[1] == 2 && f[2] == 30 && f[3] == 40);
        glGetDoublei_v(GL_DEPTH_RANGE, i, d); CHECK(d[0] == 0.25 && d[1] == 0.75);
        glGetIntegerIndexedvEXT(GL_SCISSOR_BOX, i, iv); CHECK(iv[0] == 3 && iv[1] == 4 && iv[2] == 50 && iv[3] == 60);
    }
    glViewportIndexedf(2, 1.5f, -2.5f, 8.25f, 9.75f), glGetFloati_v(GL_VIEWPORT, 2, f);
    CHECK(f[0] == 1.5f && f[1] == -2.5f && f[2] == 8.25f && f[3] == 9.75f);
    glViewportIndexedf(0, 1.75f, 2, 3, 4), glGetIntegerv(GL_VIEWPORT, iv); CHECK(iv[0] == 2 && iv[2] == 3);
    glGetIntegerIndexedvEXT(GL_VIEWPORT, 2, iv); CHECK(iv[1] == -3 && iv[2] == 8 && iv[3] == 10);
    glDepthRangeIndexed(3, -1.0, 2.0), glGetDoublei_v(GL_DEPTH_RANGE, 3, d); CHECK(d[0] == 0 && d[1] == 1);
    glViewportIndexedf(1, -1e6f, 1e6f, 1e6f, 1e6f), glGetFloati_v(GL_VIEWPORT, 1, f), glGetIntegerv(GL_MAX_VIEWPORT_DIMS, iv);
    CHECK(f[0] == -32768 && f[1] == 32767 && f[2] == static_cast<float>(iv[0]) && f[3] == static_cast<float>(iv[1]));
    // Errors change nothing
    const GLfloat bad[8] = {7, 7, 7, 7, 7, 7, -1, 7};
    glViewportArrayv(4, 2, bad); CHECK(take_err() == GL_INVALID_VALUE);
    glGetFloati_v(GL_VIEWPORT, 4, f); CHECK(f[0] == 1);
    const GLint bads[4] = {1, 1, 1, -1};
    glScissorIndexedv(4, bads); CHECK(take_err() == GL_INVALID_VALUE);
    glViewportArrayv(15, 2, bad); CHECK(take_err() == GL_INVALID_VALUE);
    glViewportArrayv(0, -1, bad); CHECK(take_err() == GL_INVALID_VALUE);
    glViewportArrayv(0xffffffffu, 2, bad); CHECK(take_err() == GL_INVALID_VALUE);
    glScissorIndexed(16, 0, 0, 1, 1); CHECK(take_err() == GL_INVALID_VALUE);
    glDepthRangeIndexed(16, 0, 1); CHECK(take_err() == GL_INVALID_VALUE);
    glDepthRangeArrayv(0, -1, nullptr); CHECK(take_err() == GL_INVALID_VALUE);
    glGetFloati_v(GL_VIEWPORT, 16, f); CHECK(take_err() == GL_INVALID_VALUE);
    glGetFloati_v(GL_MAX_VIEWPORTS, 0, f); CHECK(take_err() == GL_INVALID_ENUM);
    glEnableIndexedEXT(GL_SCISSOR_TEST, 16); CHECK(take_err() == GL_INVALID_VALUE);
    glIsEnabledIndexedEXT(GL_SCISSOR_TEST, 16); CHECK(take_err() == GL_INVALID_VALUE);
    glEnableIndexedEXT(GL_DEPTH_TEST, 0); CHECK(take_err() == GL_INVALID_ENUM);
    // Scissor tests, the attribute stack and display lists
    glEnableIndexedEXT(GL_SCISSOR_TEST, 5); CHECK(glIsEnabledIndexedEXT(GL_SCISSOR_TEST, 5) && !glIsEnabledIndexedEXT(GL_SCISSOR_TEST, 4) && !glIsEnabled(GL_SCISSOR_TEST));
    glPushAttrib(GL_VIEWPORT_BIT | GL_SCISSOR_BIT);
    glEnable(GL_SCISSOR_TEST); CHECK(glIsEnabledIndexedEXT(GL_SCISSOR_TEST, 15) && glIsEnabled(GL_SCISSOR_TEST));
    glViewport(0, 0, 5, 5), glScissor(0, 0, 5, 5), glDisableIndexedEXT(GL_SCISSOR_TEST, 5); CHECK(!glIsEnabledIndexedEXT(GL_SCISSOR_TEST, 5));
    glPopAttrib();
    CHECK(glIsEnabledIndexedEXT(GL_SCISSOR_TEST, 5) && !glIsEnabledIndexedEXT(GL_SCISSOR_TEST, 15) && !glIsEnabled(GL_SCISSOR_TEST));
    glGetFloati_v(GL_VIEWPORT, 2, f), glGetIntegerIndexedvEXT(GL_SCISSOR_BOX, 9, iv); CHECK(f[0] == 1.5f && iv[2] == 50);
    glDisable(GL_SCISSOR_TEST); CHECK(!glIsEnabledIndexedEXT(GL_SCISSOR_TEST, 5));
    const GLuint l = glGenLists(1);
    GLfloat two[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    glNewList(l, GL_COMPILE), glViewportArrayv(6, 2, two), glScissorIndexed(6, 9, 8, 7, 6), glDepthRangeIndexed(6, 0.5, 0.125), glEnableIndexedEXT(GL_SCISSOR_TEST, 6), glEndList();
    glGetFloati_v(GL_VIEWPORT, 7, f); CHECK(f[0] == 1 && f[3] == 40);
    two[4] = 99, glCallList(l), glGetFloati_v(GL_VIEWPORT, 7, f); CHECK(f[0] == 5 && f[3] == 8);
    glGetFloati_v(GL_SCISSOR_BOX, 6, f); CHECK(f[0] == 9 && f[3] == 6);
    glGetFloati_v(GL_DEPTH_RANGE, 6, f); CHECK(f[0] == 0.5f && f[1] == 0.125f && glIsEnabledIndexedEXT(GL_SCISSOR_TEST, 6));
    glDeleteLists(l, 1), glDisable(GL_SCISSOR_TEST), glDepthRange(0, 1); CHECK(take_err() == GL_NO_ERROR);
}
void test_viewports() {
    CHECK(listed_ext("GL_ARB_viewport_array") && listed_ext("GL_ARB_fragment_layer_viewport") && listed_ext("GL_AMD_vertex_shader_layer") &&
          listed_ext("GL_AMD_vertex_shader_viewport_index"));
    const uint32_t caps = ctx().caps;
    ctx().caps |= abi::kDrmCapPipeHw; state_changed(kSgAll);
    test_viewport_state();
    GLuint vao, tex;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao);
    const char* vs = "#version 150\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0.5, 1); }";
    const char* gs = "#version 150\n#extension GL_ARB_viewport_array : require\nlayout(triangles) in; layout(triangle_strip, max_vertices = 48) out;\n"
                     "void main() { for (int v = 0; v < gl_MaxViewports; ++v) { for (int i = 0; i < 3; ++i) { gl_ViewportIndex = v;\n"
                     " gl_Position = gl_in[i].gl_Position; EmitVertex(); } EndPrimitive(); } }";
    const char* fs = "#version 150\n#extension GL_ARB_fragment_layer_viewport : require\nout vec4 o;\n"
                     "void main() { o = vec4(float(gl_ViewportIndex + 1) / 16.0, gl_FragCoord.z, gl_Layer, 1); }";
    glGenTextures(1, &tex), glBindTexture(GL_TEXTURE_2D, tex), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 16, 16);
    GLuint fb;
    glGenFramebuffers(1, &fb);
    const GLuint all = gs_program(vs, gs, fs);
    for (GLuint target : {0u, fb}) { // rows run top-down in windows and bottom-up in textures
        glBindFramebuffer(GL_FRAMEBUFFER, target);
        if (target) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0); CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glViewport(0, 0, 16, 16), glDisable(GL_SCISSOR_TEST), glClearColor(0, 0, 0, 0), glClear(GL_COLOR_BUFFER_BIT);
        for (GLuint i = 0; i < 16; ++i) glViewportIndexedf(i, float(i % 4) * 4, float(i / 4) * 4, 4, 4), glDepthRangeIndexed(i, i / 16.0, 1.0);
        glEnableIndexedEXT(GL_SCISSOR_TEST, 6), glScissorIndexed(6, 8, 5, 4, 1); // row 5 of viewport 6 only
        glUseProgram(all), glDrawArrays(GL_TRIANGLES, 0, 3);
        GLfloat px[4];
        bool ok = true;
        for (GLuint i = 0; i < 16; ++i) {
            glReadPixels(GLint(i % 4) * 4 + 1, GLint(i / 4) * 4 + 1, 1, 1, GL_RGBA, GL_FLOAT, px);
            const float z = float(i) / 16 + 0.75f * (1 - float(i) / 16);
            ok = ok && std::fabs(px[0] - float(i + 1) / 16) < 0.004f && std::fabs(px[1] - z) < 0.004f && px[2] == 0;
        }
        CHECK(ok);
        glReadPixels(9, 6, 1, 1, GL_RGBA, GL_FLOAT, px); CHECK(px[0] == 0);
        glReadPixels(9, 4, 1, 1, GL_RGBA, GL_FLOAT, px); CHECK(px[0] == 0);
        // State changed between two draws with the same program, and one without an index in between
        glViewportIndexedf(6, 0, 0, 0, 0), glViewportIndexedf(7, 8, 4, 4, 4), glDrawArrays(GL_TRIANGLES, 0, 3);
        glReadPixels(9, 6, 1, 1, GL_RGBA, GL_FLOAT, px); CHECK(std::fabs(px[0] - 0.5f) < 0.004f);
        const GLuint plain = program(vs, "#version 150\nout vec4 o; void main() { o = vec4(0.75); }", nullptr);
        glUseProgram(plain), glDrawArrays(GL_TRIANGLES, 0, 3);
        glReadPixels(1, 1, 1, 1, GL_RGBA, GL_FLOAT, px); CHECK(std::fabs(px[0] - 0.75f) < 0.004f);
        glReadPixels(5, 1, 1, 1, GL_RGBA, GL_FLOAT, px); CHECK(std::fabs(px[0] - 0.125f) < 0.004f);
        glViewportIndexedf(0, 4, 0, 4, 4), glDrawArrays(GL_TRIANGLES, 0, 3); // replaces all of the pipe
        glViewportIndexedf(0, 0, 0, 4, 4), glDrawArrays(GL_TRIANGLES, 0, 3);
        glUseProgram(all), glDrawArrays(GL_TRIANGLES, 0, 3);
        glReadPixels(13, 13, 1, 1, GL_RGBA, GL_FLOAT, px); CHECK(px[0] == 1);
        glDisable(GL_SCISSOR_TEST), glDeleteProgram(plain);
    }
    // Vertex shaders that select the layer and the viewport, alone and in front of a geometry shader that does not
    GLuint arr;
    glGenTextures(1, &arr), glBindTexture(GL_TEXTURE_2D_ARRAY, arr), glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA32F, 8, 8, 4);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, arr, 0); CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const char* sel = "#version 150\n#extension GL_AMD_vertex_shader_layer : require\n#extension GL_AMD_vertex_shader_viewport_index : require\n"
                      "void main() { gl_Position = vec4(gl_VertexID % 3 == 1 ? 3 : -1, gl_VertexID % 3 == 2 ? 3 : -1, 0.5, 1); gl_Layer = gl_VertexID / 3; gl_ViewportIndex = gl_VertexID / 3 + 1; }";
    const char* ids = "#version 150\n#extension GL_ARB_fragment_layer_viewport : require\nout vec4 o; void main() { o = vec4(gl_Layer + 1, gl_ViewportIndex, 0, 1); }";
    const GLuint vsl = program(sel, ids, nullptr);
    glViewport(0, 0, 0, 0), glClear(GL_COLOR_BUFFER_BIT);
    for (GLuint i = 0; i < 4; ++i) glViewportIndexedf(i + 1, float(i), 0, 1, 1);
    glUseProgram(vsl), glDrawArrays(GL_TRIANGLES, 0, 12);
    static GLfloat img[4][8][8][4];
    glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_FLOAT, img);
    for (int l = 0; l < 4; ++l)
        for (int x = 0; x < 4; ++x) CHECK(img[l][0][x][0] == (x == l ? float(l + 1) : 0.0f) && img[l][0][x][1] == (x == l ? float(l + 1) : 0.0f));
    const GLuint both = gs_program(sel, "#version 150\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\n"
                                        "void main() { for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; EmitVertex(); } }", ids);
    glViewport(0, 0, 1, 1), glClear(GL_COLOR_BUFFER_BIT), glUseProgram(both), glDrawArrays(GL_TRIANGLES, 0, 12);
    glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_FLOAT, img);
    CHECK(img[0][0][0][0] == 1 && img[0][0][0][1] == 0 && img[1][0][0][0] == 0);
    // A fragment shader reads 0 from a program without either
    const GLuint none = program(vs, ids, nullptr);
    glUseProgram(none), glDrawArrays(GL_TRIANGLES, 0, 3), glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_FLOAT, img);
    CHECK(img[0][0][0][0] == 1 && img[0][0][0][1] == 0);
    // Without the extensions
    auto bad = [](GLenum stage, const char* src) {
        const GLuint sh = glCreateShader(stage);
        GLint ok = 1;
        glShaderSource(sh, 1, &src, nullptr), glCompileShader(sh), glGetShaderiv(sh, GL_COMPILE_STATUS, &ok), glDeleteShader(sh);
        CHECK(!ok);
    };
    bad(GL_GEOMETRY_SHADER, "#version 150\nlayout(points) in; layout(points, max_vertices = 1) out; void main() { gl_ViewportIndex = 1; EmitVertex(); }");
    bad(GL_FRAGMENT_SHADER, "#version 150\nout vec4 o; void main() { o = vec4(gl_Layer); }");
    bad(GL_FRAGMENT_SHADER, "#version 150\n#extension GL_ARB_fragment_layer_viewport : require\nvoid main() { gl_Layer = 1; }");
    bad(GL_VERTEX_SHADER, "#version 150\n#extension GL_AMD_vertex_shader_layer : require\nvoid main() { gl_ViewportIndex = 1; }");
    glUseProgram(0), glBindFramebuffer(GL_FRAMEBUFFER, 0), glBindVertexArray(0), glViewport(0, 0, kW, kH), glDepthRange(0, 1);
    for (GLuint p : {all, vsl, both, none}) glDeleteProgram(p);
    glDeleteTextures(1, &tex), glDeleteTextures(1, &arr), glDeleteFramebuffers(1, &fb), glDeleteVertexArrays(1, &vao);
    CHECK(take_err() == GL_NO_ERROR);
    ctx().caps = caps; state_changed(kSgAll);
}

// --- GL_ARB_texture_compression_bptc --------------------------------------------------------------------------------
void test_bptc() {
    CHECK(listed_ext("GL_ARB_texture_compression_bptc"));
    const uint32_t caps = ctx().caps;
    ctx().caps |= abi::kDrmCapPipeHw; state_changed(kSgAll);
    const GLenum fmts[4] = {GL_COMPRESSED_RGBA_BPTC_UNORM, GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM, GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT, GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT};
    GLuint vao, fb, out;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao);
    glGenTextures(1, &out), glBindTexture(GL_TEXTURE_2D, out), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 16, 16);
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out, 0);
    glViewport(0, 0, 16, 16);
    const char* vs = "#version 150\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0.5, 1); }";
    const GLuint flat = program(vs, "#version 130\nuniform sampler2D t; out vec4 o; void main() { o = texelFetch(t, ivec2(gl_FragCoord.xy), 0); }");
    const GLuint deep = program(vs, "#version 130\nuniform sampler3D t; uniform int l, z; out vec4 o; void main() { ivec2 p = ivec2(gl_FragCoord.xy); o = p.x < 16 >> l && p.y < 16 >> l ? texelFetch(t, ivec3(p, z), l) : vec4(-9); }");
    const GLuint arr = program(vs, "#version 130\n#extension GL_EXT_texture_array : require\nuniform sampler2DArray t; out vec4 o; void main() { o = texelFetch(t, ivec3(gl_FragCoord.xy, 2), 0); }");
    static GLfloat img[8][16][16][4], back[8][16][16][4], px[16][16][4];
    for (int f = 0; f < 4; ++f) {
        const bool hdr = f >= 2;
        const float tol = hdr ? 0.3f : 0.03f; // two independent gradients on one line of colours
        for (int z = 0; z < 8; ++z)
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x) {
                    const float v = (hdr ? 8.0f : 1.0f) * float(x + y + z) / 40;
                    img[z][y][x][0] = v, img[z][y][x][1] = v / 2, img[z][y][x][2] = f == 2 ? -v : v / 4, img[z][y][x][3] = hdr ? 1.0f : 1 - float(y) / 30;
                }
        auto near = [&](const GLfloat* a, const GLfloat* b, int n, bool srgb = false) {
            float worst = 0;
            for (int i = 0; i < n; ++i) {
                float w = b[i];
                if (srgb && i % 4 < 3) w = w <= 0.04045f ? w / 12.92f : std::pow((w + 0.055f) / 1.055f, 2.4f);
                worst = std::fmax(worst, std::fabs(a[i] - w));
            }
            if (worst > (srgb ? 2.3f : 1.0f) * tol) std::printf("  format %d: error %g\n", f, worst);
            return worst <= (srgb ? 2.3f : 1.0f) * tol; // the steepest part of the sRGB curve
        };
        GLuint t, t3;
        GLint v = 0;
        glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GLint(fmts[f]), 16, 16, 0, GL_RGBA, GL_FLOAT, img[0]);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &v); CHECK(v == GLint(fmts[f]));
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_IMAGE_SIZE, &v); CHECK(v == 256);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_RED_TYPE, &v); CHECK(v == (hdr ? GL_FLOAT : GL_UNSIGNED_NORMALIZED));
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_ALPHA_SIZE, &v); CHECK(!v == hdr);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, back[0]); CHECK(near(back[0][0][0], img[0][0][0], 1024));
        glUseProgram(flat), glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, px);
        CHECK(near(px[0][0], img[0][0][0], 1024, f == 1));
        // The blocks read back make the same image, sub-images need whole blocks
        uint8_t blk[256];
        glGetCompressedTexImage(GL_TEXTURE_2D, 0, blk);
        glCompressedTexImage2D(GL_TEXTURE_2D, 0, fmts[f], 16, 16, 0, 256, blk);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, px); CHECK(!std::memcmp(px, back[0], sizeof px));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 4, 8, 4, 4, GL_RGBA, GL_FLOAT, img[7]);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, px);
        CHECK(std::fabs(px[8][4][0] - img[7][0][0][0]) < tol && !std::memcmp(px[0], back[0][0], 256 * 8 / 2));
        CHECK(take_err() == GL_NO_ERROR);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 2, 0, 4, 4, GL_RGBA, GL_FLOAT, img[7]); CHECK(take_err() == GL_INVALID_OPERATION);
        glCompressedTexImage2D(GL_TEXTURE_2D, 0, fmts[f], 16, 16, 0, 255, blk); CHECK(take_err() == GL_INVALID_VALUE);
        glTexImage2D(GL_TEXTURE_2D, 0, GLint(fmts[f]), 18, 18, 1, GL_RGBA, GL_FLOAT, nullptr); CHECK(take_err() == GL_INVALID_OPERATION);
        glCompressedTexImage1D(GL_TEXTURE_1D, 0, fmts[f], 16, 0, 64, blk); CHECK(take_err() == GL_INVALID_ENUM);
        // From the framebuffer, values above 1 included
        glClearColor(hdr ? 5.0f : 0.5f, 0.25f, 0, 1), glClear(GL_COLOR_BUFFER_BIT);
        glCopyTexImage2D(GL_TEXTURE_2D, 0, fmts[f], 0, 0, 8, 8, 0), glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, px);
        CHECK(std::fabs(px[0][0][0] - (hdr ? 5.0f : 0.5f)) < 0.01f && std::fabs(px[0][63 / 4][1] - 0.25f) < 0.01f);
        // 3D images are slices of blocks, with mipmaps reduced in depth, too
        glGenTextures(1, &t3), glBindTexture(GL_TEXTURE_3D, t3);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST), glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage3D(GL_TEXTURE_3D, 0, GLint(fmts[f]), 16, 16, 8, 0, GL_RGBA, GL_FLOAT, img), glGenerateMipmap(GL_TEXTURE_3D);
        CHECK(take_err() == GL_NO_ERROR);
        glGetTexImage(GL_TEXTURE_3D, 0, GL_RGBA, GL_FLOAT, back); CHECK(near(back[0][0][0], img[0][0][0], 8192));
        glGetTexLevelParameteriv(GL_TEXTURE_3D, 1, GL_TEXTURE_DEPTH, &v); CHECK(v == 4);
        glUseProgram(deep), glUniform1i(glGetUniformLocation(deep, "z"), 5), glUniform1i(glGetUniformLocation(deep, "l"), 0);
        glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, px); CHECK(near(px[0][0], img[5][0][0], 1024, f == 1));
        glUniform1i(glGetUniformLocation(deep, "z"), 3), glUniform1i(glGetUniformLocation(deep, "l"), 1);
        glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, px);
        GLfloat want = (hdr ? 8.0f : 1.0f) * 13.5f / 40; // texels 4, 5 of x, 2, 3 of y, 6, 7 of z
        if (f == 1) want = std::pow((want + 0.055f) / 1.055f, 2.4f);
        if (std::fabs(px[1][2][0] - want) > 0.01f) std::printf("  format %d: mip %g want %g\n", f, px[1][2][0], want);
        CHECK(std::fabs(px[1][2][0] - want) < (f == 1 ? 2.3f : 1.0f) * tol);
        // Arrays in immutable storage, and views between the formats of a class
        GLuint ta, view;
        glGenTextures(1, &ta), glBindTexture(GL_TEXTURE_2D_ARRAY, ta), glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, fmts[f], 16, 16, 4);
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 16, 16, 4, GL_RGBA, GL_FLOAT, img);
        glUseProgram(arr), glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, px); CHECK(near(px[0][0], img[2][0][0], 1024, f == 1));
        GLuint other = 0, raw = 0;
        view = 0;
        if (listed_ext("GL_ARB_texture_view")) {
        glGenTextures(1, &view), glTextureView(view, GL_TEXTURE_2D, ta, fmts[f ^ 1], 0, 1, 3, 1); CHECK(take_err() == GL_NO_ERROR);
        glBindTexture(GL_TEXTURE_2D, view), glUseProgram(flat), glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, px);
        if (!hdr) CHECK(near(px[0][0], img[3][0][0], 1024, f == 0));
        glGenTextures(1, &other), glTextureView(other, GL_TEXTURE_2D, ta, fmts[(f + 2) % 4], 0, 1, 3, 1); CHECK(take_err() == GL_INVALID_OPERATION);
        }
        // Blocks as texels of 128 bits
        if (listed_ext("GL_ARB_copy_image")) {
        GLuint texel[4] = {};
        glGenTextures(1, &raw), glBindTexture(GL_TEXTURE_2D, raw), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32UI, 4, 4);
        glCopyImageSubData(ta, GL_TEXTURE_2D_ARRAY, 0, 4, 0, 1, raw, GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1); CHECK(take_err() == GL_NO_ERROR);
        static uint8_t all[1024];
        glGetCompressedTexImage(GL_TEXTURE_2D_ARRAY, 0, all);
        GLuint texels[4][4][4];
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA_INTEGER, GL_UNSIGNED_INT, texels);
        std::memcpy(texel, all + 256 + 16, 16); CHECK(!std::memcmp(texel, texels[0][0], 16));
        }
        GLint64 q = 0;
        if (listed_ext("GL_ARB_internalformat_query2")) {
        glGetInternalformati64v(GL_TEXTURE_2D, fmts[f], GL_VIEW_COMPATIBILITY_CLASS, 1, &q); if (listed_ext("GL_ARB_texture_view")) CHECK(q == (hdr ? GL_VIEW_CLASS_BPTC_FLOAT : GL_VIEW_CLASS_BPTC_UNORM));
        glGetInternalformati64v(GL_TEXTURE_3D, fmts[f], GL_INTERNALFORMAT_SUPPORTED, 1, &q); CHECK(q == GL_TRUE);
        glGetInternalformati64v(GL_TEXTURE_2D, fmts[f], GL_COLOR_ENCODING, 1, &q); CHECK(q == (f == 1 ? GL_SRGB : GL_LINEAR));
        }
        for (GLuint x : {t, t3, ta, view, other, raw}) glDeleteTextures(1, &x);
        CHECK(take_err() == GL_NO_ERROR);
    }
    glCompressedTexImage3D(GL_TEXTURE_3D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 4, 4, 1, 0, 16, nullptr); CHECK(take_err() == GL_INVALID_ENUM);
    glUseProgram(0), glBindFramebuffer(GL_FRAMEBUFFER, 0), glBindVertexArray(0), glViewport(0, 0, kW, kH), glClearColor(0, 0, 0, 0);
    for (GLuint p : {flat, deep, arr}) glDeleteProgram(p);
    glDeleteTextures(1, &out), glDeleteFramebuffers(1, &fb), glDeleteVertexArrays(1, &vao);
    CHECK(take_err() == GL_NO_ERROR);
    ctx().caps = caps; state_changed(kSgAll);
}

// Copies from the window into views
void test_view_copy() {
    const uint32_t caps = ctx().caps;
    ctx().caps |= abi::kDrmCapPipeHw, state_changed(kSgAll);
    if (listed_ext("GL_ARB_texture_view")) {
        for (GLenum f : {GL_RGBA8, GL_SRGB8_ALPHA8}) {
            GLuint t[2];
            GLubyte px[16][4] = {};
            glGenTextures(2, t), glBindTexture(GL_TEXTURE_2D_ARRAY, t[0]), glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, f, 4, 4, 3);
            glTextureView(t[1], GL_TEXTURE_2D, t[0], GL_RGBA8, 0, 1, 2, 1), glBindTexture(GL_TEXTURE_2D, t[1]);
            glClearColor(1, 0.2f, 0.6f, 1), glClear(GL_COLOR_BUFFER_BIT);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 3, 3, 2, 2);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
            CHECK(px[5][0] == 255 && px[5][1] == 51 && px[5][2] == 153 && px[10][1] == 51);
            CHECK(take_err() == GL_NO_ERROR);
            glDeleteTextures(2, t);
        }
    }
    ctx().caps = caps, state_changed(kSgAll), glClearColor(0, 0, 0, 0);
}

// Changes reach the GPU copy of a buffer, and little else is sent
void test_buffer_parts() {
    std::mt19937 rng(7);
    for (uint32_t size : {100u, 4000u, 3000000u}) { // ranges against a map of bytes
        glint::Spans s{};
        std::vector<uint8_t> dirty(size);
        for (int k = 0; k < (size > 10000 ? 6000 : 60); ++k) {
            const uint32_t lo = rng() % size, n = 1 + rng() % (size - lo < 90 ? size - lo : 90);
            CHECK(s.add(lo, lo + n));
            std::fill(dirty.begin() + lo, dirty.begin() + lo + n, 1);
        }
        bool ok = s.v.count <= s.kMany;
        size_t at = 0;
        for (size_t i = 0; i < s.v.count; ++i) {
            ok &= s.v[i].lo < s.v[i].hi && s.v[i].hi <= size && (!i || s.v[i].lo > s.v[i - 1].hi + s.gap());
            ok &= std::none_of(dirty.begin() + at, dirty.begin() + s.v[i].lo, [](uint8_t b) { return b; });
            at = s.v[i].hi;
        }
        ok &= std::none_of(dirty.begin() + at, dirty.end(), [](uint8_t b) { return b; });
        CHECK(ok);
        s.release();
    }
    const GLuint p = program("void main() { gl_Position = gl_Vertex; }\n",
                             "#version 140\nuniform usamplerBuffer t;\nuniform int i;\nout vec4 c;\n"
                             "void main() { c = vec4(texelFetch(t, i + int(gl_FragCoord.x) + int(gl_FragCoord.y) * 8)) / 255.0; }\n");
    GLuint b, o, t;
    constexpr uint32_t kTexels = 1u << 18;
    std::vector<uint32_t> want(kTexels), src(kTexels);
    for (auto& v : want) v = rng();
    for (auto& v : src) v = rng();
    glGenBuffers(1, &b), glGenBuffers(1, &o), glGenTextures(1, &t);
    glBindBuffer(GL_COPY_READ_BUFFER, o), glBufferData(GL_COPY_READ_BUFFER, kTexels * 4, src.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_TEXTURE_BUFFER, b), glBufferData(GL_TEXTURE_BUFFER, kTexels * 4, want.data(), GL_DYNAMIC_DRAW);
    glBindTexture(GL_TEXTURE_BUFFER, t), glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA8UI, b);
    glUseProgram(p);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    auto same = [&](uint32_t at) {
        uint32_t px[64];
        at = at > kTexels - 64 ? kTexels - 64 : at;
        glUniform1i(glGetUniformLocation(p, "i"), static_cast<GLint>(at));
        glRecti(-1, -1, 1, 1), glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, px);
        return !std::memcmp(px, &want[at], sizeof px);
    };
    CHECK(same(0) && same(kTexels));
    bool ok = true;
    const uint64_t before = g_written;
    for (int k = 0; k < 240; ++k) {
        uint32_t at[3], n[3];
        for (int j = 0; j < 3; ++j) { // several changes between draws
            at[j] = rng() % kTexels, n[j] = 1 + rng() % 40;
            if (n[j] > kTexels - at[j]) n[j] = kTexels - at[j];
            for (uint32_t i = 0; i < n[j]; ++i) want[at[j] + i] = src[at[j] + i];
            const GLintptr lo = at[j] * 4;
            const GLsizeiptr len = n[j] * 4;
            switch (rng() % 5) {
            case 0: glBufferSubData(GL_TEXTURE_BUFFER, lo, len, &src[at[j]]); break;
            case 1: glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_TEXTURE_BUFFER, lo, lo, len); break;
            case 2:
                std::memcpy(glMapBufferRange(GL_TEXTURE_BUFFER, lo, len, GL_MAP_WRITE_BIT), &src[at[j]], len);
                glUnmapBuffer(GL_TEXTURE_BUFFER);
                break;
            case 3: {
                const uint32_t x = at[j] > 100 ? 100 : at[j];
                auto* m = static_cast<uint32_t*>(glMapBufferRange(GL_TEXTURE_BUFFER, lo - x * 4, len + x * 4, GL_MAP_WRITE_BIT | GL_MAP_FLUSH_EXPLICIT_BIT));
                std::memcpy(m + x, &src[at[j]], len);
                glFlushMappedBufferRange(GL_TEXTURE_BUFFER, x * 4, len);
                glUnmapBuffer(GL_TEXTURE_BUFFER);
                break;
            }
            default:
                for (uint32_t i = 0; i < n[j]; ++i) want[at[j] + i] = 0x04030201u;
                glClearBufferSubData(GL_TEXTURE_BUFFER, GL_RGBA8UI, lo, len, GL_RGBA_INTEGER, GL_UNSIGNED_INT_8_8_8_8_REV, want.data() + at[j]);
            }
        }
        for (int j = 0; j < 3; ++j) ok &= same(at[j]);
    }
    CHECK(ok && take_err() == GL_NO_ERROR);
    CHECK(g_written - before < 240u * 3u * 2048u);
    // Pixels packed into it
    glBindBuffer(GL_PIXEL_PACK_BUFFER, b);
    glReadPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, reinterpret_cast<void*>(4096));
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glReadPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, &want[1024]);
    CHECK(same(1000) && same(1030));
    // A smaller and a larger store replace everything
    want = src;
    glBufferSubData(GL_TEXTURE_BUFFER, 64, 4, src.data());
    glBufferData(GL_TEXTURE_BUFFER, kTexels * 4, want.data(), GL_DYNAMIC_DRAW);
    CHECK(same(0) && same(kTexels / 2));
    glUseProgram(0), glDeleteTextures(1, &t), glDeleteBuffers(1, &b), glDeleteBuffers(1, &o), glDeleteProgram(p);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_gl4() {
    test_buffer_parts();
    test_named_objects();
    test_sample_shading();
    test_viewports();
    test_bptc();
    // Pipes without BPTC: decoded at upload into RGBA8 and RGBA16F
    const uint32_t f2 = ctx().pipe_caps.features2;
    ctx().pipe_caps.features2 &= ~abi::kPipeFeat2TexBptc;
    test_bptc();
    ctx().pipe_caps.features2 = f2;
    test_view_copy();
    CHECK(listed_ext("GL_ARB_transform_feedback2") && listed_ext("GL_ARB_transform_feedback_instanced"));
    test_feedback_objects(false), test_feedback_objects(true), test_feedback_layout();
    test_bindings();
    test_buffer_storage();
    test_program_binary();
    test_resources();
    test_texture_view();
    test_ifmt_queries();
    test_clear_texture();
    test_get_sub_image();
    test_copy_image();
    test_invalidate();
    test_420pack();
    test_sso();
    test_enhanced();
    test_nested_layouts();
    test_draw_params();
}
