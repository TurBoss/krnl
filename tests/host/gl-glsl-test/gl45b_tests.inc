// Clip control, debug output, robustness, stencil textures and block pixel storage (OpenGL 4.3 to 4.5): included by
// gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

void test_clip_control() {
    HwScope hw;
    GLint v = 0;
    glGetIntegerv(GL_CLIP_ORIGIN, &v); CHECK(v == GL_LOWER_LEFT);
    glGetIntegerv(GL_CLIP_DEPTH_MODE, &v); CHECK(v == GL_NEGATIVE_ONE_TO_ONE);
    CHECK_ERR(glClipControl(GL_UPPER_LEFT, GL_UPPER_LEFT), GL_INVALID_ENUM);
    CHECK_ERR(glClipControl(GL_ZERO_TO_ONE, GL_ZERO_TO_ONE), GL_INVALID_ENUM);
    glGetIntegerv(GL_CLIP_ORIGIN, &v); CHECK(v == GL_LOWER_LEFT);

    const GLuint p = program("#version 130\nin vec4 p; void main() { gl_Position = p; }",
                             "#version 130\nout vec4 o; void main() { o = vec4(gl_FragCoord.xyz, gl_FrontFacing); }", "p");
    // A counter-clockwise triangle over the lower left of clip space, z from -0.5 to 0.5
    const float tri[] = {-1, -1, -0.5f, 1, 1, -1, 0.0f, 1, -1, 1, 0.5f, 1};
    GLuint va, vb;
    glGenVertexArrays(1, &va), glBindVertexArray(va), glGenBuffers(1, &vb), glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW), glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    for (int tex = 0; tex < 2; ++tex) { // a float texture, then the top-down window
        FloatTarget rt(8, 8);
        if (!tex) glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, 8, 8);
        for (int mode = 0; mode < 4; ++mode) {
            const bool up = mode & 1, zero = mode & 2;
            glClipControl(up ? GL_UPPER_LEFT : GL_LOWER_LEFT, zero ? GL_ZERO_TO_ONE : GL_NEGATIVE_ONE_TO_ONE);
            glUseProgram(p), glClear(GL_COLOR_BUFFER_BIT), glDrawArrays(GL_TRIANGLES, 0, 3), rt.read();
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    const float cx = (float(x) + 0.5f) / 4.0f - 1.0f, cy = ((up ? float(7 - y) : float(y)) + 0.5f) / 4.0f - 1.0f;
                    if (cx + cy > -0.01f && cx + cy < 0.01f) continue; // the edge
                    const float z = -0.5f + (cx + 1.0f) * 0.25f + (cy + 1.0f) * 0.5f, d = zero ? z : (z + 1.0f) * 0.5f;
                    if (zero && z > -0.01f && z < 0.01f) continue;
                    const bool in = cx + cy < 0.0f && (!zero || z > 0.0f);
                    const float* o = rt.at(x, y);
                    if (!tex) { CHECK((o[2] > 0.0f) == (in && d > 0.0f)); continue; }
                    CHECK((o[3] != 0.0f) == in);
                    if (in) CHECK(o[1] == float(y) + 0.5f && o[2] > d - 1e-4f && o[2] < d + 1e-4f);
                }
        }
    }
    glBindVertexArray(0), glDeleteVertexArrays(1, &va), glBindBuffer(GL_ARRAY_BUFFER, 0), glDeleteBuffers(1, &vb), glUseProgram(0), glDeleteProgram(p);

    // Attribute groups, the raster position and feedback
    glPushAttrib(GL_TRANSFORM_BIT), glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE), glPopAttrib();
    glGetIntegerv(GL_CLIP_ORIGIN, &v); CHECK(v == GL_UPPER_LEFT);
    glViewport(0, 0, 8, 8), glMatrixMode(GL_PROJECTION), glLoadIdentity(), glMatrixMode(GL_MODELVIEW), glLoadIdentity();
    float f[4];
    glRasterPos3f(0.0f, 0.5f, 0.25f), glGetFloatv(GL_CURRENT_RASTER_POSITION, f); CHECK(f[1] == 2.0f && f[2] == 0.25f);
    GLboolean ok = GL_TRUE;
    glRasterPos3f(0.0f, 0.5f, -0.25f), glGetBooleanv(GL_CURRENT_RASTER_POSITION_VALID, &ok); CHECK(!ok);
    float fb[16];
    glFeedbackBuffer(16, GL_3D, fb), glRenderMode(GL_FEEDBACK), glBegin(GL_POINTS), glVertex3f(0.0f, 0.5f, 0.25f), glVertex3f(0.0f, 0.5f, -0.25f), glEnd();
    CHECK(glRenderMode(GL_RENDER) == 4 && fb[2] == 2.0f && fb[3] == 0.25f);
    glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE), glViewport(0, 0, kW, kH);
    CHECK(take_err() == GL_NO_ERROR);
}

struct Seen {
    int n = 0;
    GLenum source = 0, type = 0, severity = 0;
    GLuint id = 0;
    std::string text;
};
void GLAPIENTRY on_message(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei len, const GLchar* text, const void* user) {
    Seen& s = *static_cast<Seen*>(const_cast<void*>(user));
    ++s.n, s.source = source, s.type = type, s.id = id, s.severity = severity, s.text = text;
    CHECK(size_t(len) == s.text.size());
}

void test_debug() {
    GLint v = -1;
    char text[64];
    GLsizei len = -1;
    CHECK(!glIsEnabled(GL_DEBUG_OUTPUT)); // no debug context
    CHECK_ERR(glEnable(0xffffffffu), GL_INVALID_ENUM);
    CHECK(glGetDebugMessageLog(4, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) == 0);
    glEnable(GL_DEBUG_OUTPUT), glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    CHECK(glIsEnabled(GL_DEBUG_OUTPUT) && glIsEnabled(GL_DEBUG_OUTPUT_SYNCHRONOUS));

    // Errors name the command, also when an earlier error is not fetched yet
    Seen s;
    void* ptr = nullptr;
    glDebugMessageCallback(on_message, &s);
    glGetPointerv(GL_DEBUG_CALLBACK_USER_PARAM, &ptr); CHECK(ptr == &s);
    glGetPointerv(GL_DEBUG_CALLBACK_FUNCTION, &ptr); CHECK(ptr == reinterpret_cast<void*>(on_message));
    glShadeModel(1), glDepthRangeArrayv(99, 1, nullptr);
    CHECK(s.n == 2 && s.source == GL_DEBUG_SOURCE_API && s.type == GL_DEBUG_TYPE_ERROR && s.id == GL_INVALID_VALUE && s.severity == GL_DEBUG_SEVERITY_HIGH);
    CHECK(take_err() == GL_INVALID_ENUM);
    glShadeModel(1); CHECK(s.text == "GL_INVALID_ENUM in glShadeModel");
    glBegin(GL_POINTS), glClearStencil(0), glEnd(); CHECK(s.text == "GL_INVALID_OPERATION in glClearStencil");
    take_err();
    glDisable(1); CHECK(s.text == "GL_INVALID_ENUM in glDisable");
    glBegin(GL_POINTS), glFlush(), glEnd(); CHECK(s.text == "GL_INVALID_OPERATION in glFlush"); take_err();
    const GLuint id = GL_INVALID_ENUM;
    glDebugMessageControl(GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_ERROR, GL_DONT_CARE, 1, &id, GL_FALSE);
    s.n = 0, glShadeModel(1), take_err(); CHECK(s.n == 0);
    glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DEBUG_SEVERITY_HIGH, 0, nullptr, GL_TRUE);
    glShadeModel(1), take_err(); CHECK(s.n == 1);
    glDebugMessageCallback(nullptr, nullptr);

    // Rules of parameters
    CHECK_ERR(glDebugMessageControl(GL_DONT_CARE, GL_DEBUG_TYPE_ERROR, GL_DONT_CARE, 1, &id, GL_FALSE), GL_INVALID_OPERATION);
    CHECK_ERR(glDebugMessageControl(GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_ERROR, GL_DEBUG_SEVERITY_LOW, 1, &id, GL_FALSE), GL_INVALID_OPERATION);
    CHECK_ERR(glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, -1, &id, GL_FALSE), GL_INVALID_VALUE);
    CHECK_ERR(glDebugMessageControl(GL_RGB, GL_DONT_CARE, GL_DONT_CARE, 0, nullptr, GL_FALSE), GL_INVALID_ENUM);
    CHECK_ERR(glDebugMessageInsert(GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_MARKER, 1, GL_DEBUG_SEVERITY_LOW, -1, "x"), GL_INVALID_ENUM);
    CHECK_ERR(glDebugMessageInsert(GL_DEBUG_SOURCE_APPLICATION, GL_DONT_CARE, 1, GL_DEBUG_SEVERITY_LOW, -1, "x"), GL_INVALID_ENUM);
    CHECK_ERR(glDebugMessageInsert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, 1, GL_DEBUG_SEVERITY_LOW, 4096, "x"), GL_INVALID_VALUE);
    CHECK_ERR(glPushDebugGroup(GL_DEBUG_SOURCE_OTHER, 1, -1, "x"), GL_INVALID_ENUM);
    CHECK_ERR(glPopDebugGroup(), GL_STACK_UNDERFLOW);
    while (glGetDebugMessageLog(1, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr)) {}

    // The log, groups and their filter
    glDebugMessageInsert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, 7, GL_DEBUG_SEVERITY_LOW, -1, "low"); // off by default
    glDebugMessageInsert(GL_DEBUG_SOURCE_THIRD_PARTY, GL_DEBUG_TYPE_MARKER, 8, GL_DEBUG_SEVERITY_MEDIUM, 3, "abcdef");
    glPushDebugGroup(GL_DEBUG_SOURCE_APPLICATION, 9, -1, "group");
    glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, nullptr, GL_FALSE);
    glDebugMessageInsert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, 10, GL_DEBUG_SEVERITY_HIGH, -1, "hidden");
    glGetIntegerv(GL_DEBUG_GROUP_STACK_DEPTH, &v); CHECK(v == 2);
    glPopDebugGroup();
    glGetIntegerv(GL_DEBUG_LOGGED_MESSAGES, &v); CHECK(v == 3);
    glGetIntegerv(GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH, &v); CHECK(v == 4);
    GLenum src[4], type[4], sev[4];
    GLuint ids[4];
    GLsizei lens[4];
    CHECK(glGetDebugMessageLog(4, 3, src, type, ids, sev, lens, text) == 0); // the first one does not fit
    CHECK(glGetDebugMessageLog(4, 10, src, type, ids, sev, lens, text) == 2);
    CHECK(src[0] == GL_DEBUG_SOURCE_THIRD_PARTY && type[0] == GL_DEBUG_TYPE_MARKER && ids[0] == 8 && sev[0] == GL_DEBUG_SEVERITY_MEDIUM && lens[0] == 4);
    CHECK(type[1] == GL_DEBUG_TYPE_PUSH_GROUP && ids[1] == 9 && sev[1] == GL_DEBUG_SEVERITY_NOTIFICATION && !std::memcmp(text, "abc\0group", 10));
    CHECK(glGetDebugMessageLog(4, 64, src, type, ids, sev, lens, text) == 1 && type[0] == GL_DEBUG_TYPE_POP_GROUP && ids[0] == 9 && lens[0] == 6);
    glGetIntegerv(GL_MAX_DEBUG_GROUP_STACK_DEPTH, &v);
    for (int i = 1; i < v; ++i) glPushDebugGroup(GL_DEBUG_SOURCE_APPLICATION, 1, -1, "g");
    CHECK_ERR(glPushDebugGroup(GL_DEBUG_SOURCE_APPLICATION, 1, -1, "g"), GL_STACK_OVERFLOW);
    for (int i = 1; i < v; ++i) glPopDebugGroup();
    GLint most = 0;
    glGetIntegerv(GL_MAX_DEBUG_LOGGED_MESSAGES, &most);
    for (int i = 0; i < most + 5; ++i) glDebugMessageInsert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_OTHER, 1, GL_DEBUG_SEVERITY_HIGH, -1, "");
    glGetIntegerv(GL_DEBUG_LOGGED_MESSAGES, &v); CHECK(v == most && take_err() == GL_NO_ERROR);
    while (glGetDebugMessageLog(100, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr)) {}
    glDisable(GL_DEBUG_OUTPUT), glDisable(GL_DEBUG_OUTPUT_SYNCHRONOUS);

    // Labels end with their object, the next one of the name has none
    GLuint t;
    glGenTextures(1, &t);
    CHECK_ERR(glObjectLabel(GL_TEXTURE, t + 1, -1, "x"), GL_INVALID_VALUE);
    glBindTexture(GL_TEXTURE_2D, t);
    CHECK_ERR(glObjectLabel(GL_TEXTURE_2D, t, -1, "x"), GL_INVALID_ENUM);
    CHECK_ERR(glObjectLabel(GL_TEXTURE, t, 1024, "x"), GL_INVALID_VALUE);
    glGetObjectLabel(GL_TEXTURE, t, sizeof(text), &len, text); CHECK(!len && !*text);
    glObjectLabel(GL_TEXTURE, t, -1, "albedo");
    glGetObjectLabel(GL_TEXTURE, t, 4, &len, text); CHECK(len == 3 && !std::strcmp(text, "alb"));
    glGetObjectLabel(GL_TEXTURE, t, 0, &len, nullptr); CHECK(len == 6);
    const GLuint old = t;
    glDeleteTextures(1, &t), glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t); CHECK(t == old);
    glGetObjectLabel(GL_TEXTURE, t, sizeof(text), &len, text); CHECK(!len);
    glObjectLabel(GL_TEXTURE, t, 2, "xyz"), glObjectLabel(GL_TEXTURE, t, -1, nullptr);
    glGetObjectLabel(GL_TEXTURE, t, sizeof(text), &len, text); CHECK(!len && take_err() == GL_NO_ERROR);
    glObjectLabel(GL_TEXTURE, t, -1, "kept"), glBindTexture(GL_TEXTURE_2D, 0); // released with the context
    const GLsync y = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glObjectPtrLabel(y, -1, "fence"), glGetObjectPtrLabel(y, sizeof(text), &len, text); CHECK(len == 5 && !std::strcmp(text, "fence"));
    glDeleteSync(y);
    CHECK_ERR(glGetObjectPtrLabel(y, sizeof(text), &len, text), GL_INVALID_VALUE);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_robustness() {
    GLint v = -1;
    glGetIntegerv(GL_RESET_NOTIFICATION_STRATEGY, &v); CHECK(v == GL_NO_RESET_NOTIFICATION);
    glGetIntegerv(GL_CONTEXT_ROBUST_ACCESS, &v); CHECK(v == 0);
    // Sizes of client memory; a pixel buffer has its own
    std::vector<uint8_t> px(kW * kH * 4 + 16, 0xaa);
    CHECK_ERR(glReadnPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, 63, px.data()), GL_INVALID_OPERATION);
    CHECK(px[0] == 0xaa && px[62] == 0xaa);
    CHECK_ERR(glReadnPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, -1, px.data()), GL_INVALID_VALUE);
    CHECK_ERR(glReadnPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, 64, px.data()), GL_NO_ERROR);
    CHECK_ERR(glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, px.data()), GL_NO_ERROR); // no limit any more
    glPixelStorei(GL_PACK_SKIP_PIXELS, 1), glPixelStorei(GL_PACK_ROW_LENGTH, 8);
    CHECK_ERR(glReadnPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, 3 * 32 + 19, px.data()), GL_INVALID_OPERATION);
    CHECK_ERR(glReadnPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, 3 * 32 + 20, px.data()), GL_NO_ERROR);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0), glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    GLuint pbo, t;
    glGenBuffers(1, &pbo), glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo), glBufferData(GL_PIXEL_PACK_BUFFER, 64, nullptr, GL_STREAM_READ);
    CHECK_ERR(glReadnPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, 1, nullptr), GL_NO_ERROR);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0), glDeleteBuffers(1, &pbo);
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK_ERR(glGetnTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, 15, px.data()), GL_INVALID_OPERATION);
    CHECK_ERR(glGetnTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, 16, px.data()), GL_NO_ERROR);
    float f[16];
    glMatrixMode(GL_MODELVIEW);
    CHECK_ERR(glGetnMapfv(GL_MAP1_VERTEX_4, GL_COEFF, 15, f), GL_INVALID_OPERATION);
    CHECK_ERR(glGetnMapfv(GL_MAP1_VERTEX_4, GL_COEFF, 16, f), GL_NO_ERROR);
    CHECK_ERR(glGetnPixelMapfv(GL_PIXEL_MAP_R_TO_R, 3, f), GL_INVALID_OPERATION);
    CHECK_ERR(glGetnPolygonStipple(127, px.data()), GL_INVALID_OPERATION);
    CHECK_ERR(glGetnPolygonStipple(128, px.data()), GL_NO_ERROR);
    const GLuint p = program("#version 130\nin vec4 p; uniform mat2x3 m; void main() { gl_Position = p + vec4(m[0] + m[1], 0); }",
                             "#version 130\nout vec4 o; void main() { o = vec4(1); }", "p");
    const GLint loc = glGetUniformLocation(p, "m");
    CHECK_ERR(glGetnUniformfv(p, loc, 23, f), GL_INVALID_OPERATION);
    CHECK_ERR(glGetnUniformfv(p, loc, 24, f), GL_NO_ERROR);
    CHECK_ERR(glGetnUniformiv(p, loc, 24, reinterpret_cast<GLint*>(f)), GL_NO_ERROR);

    // Resets: reported only on request, each once, and the context is lost from then on
    g_resets.innocent = 1;
    CHECK(glGetGraphicsResetStatus() == GL_NO_ERROR);
    ctx().lose_on_reset = true;
    CHECK(robust_init() && glGetGraphicsResetStatus() == GL_NO_ERROR && take_err() == GL_NO_ERROR);
    const GLsync y = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    GLuint q;
    glGenQueries(1, &q), glBeginQuery(GL_SAMPLES_PASSED, q), glEndQuery(GL_SAMPLES_PASSED);
    ++g_resets.innocent, ++g_resets.guilty;
    CHECK(glGetGraphicsResetStatus() == GL_GUILTY_CONTEXT_RESET && glGetGraphicsResetStatus() == GL_NO_ERROR);
    CHECK(glGetError() == GL_NO_ERROR);
    CHECK_ERR(glClear(GL_COLOR_BUFFER_BIT), GL_CONTEXT_LOST);
    CHECK_ERR(glDrawArrays(GL_POINTS, 0, 1), GL_CONTEXT_LOST);
    CHECK_ERR(glBegin(GL_POINTS), GL_CONTEXT_LOST);
    CHECK_ERR(glCreateShader(GL_VERTEX_SHADER), GL_CONTEXT_LOST);
    GLuint done = 0;
    CHECK_ERR(glGetQueryObjectuiv(q, GL_QUERY_RESULT_AVAILABLE, &done), GL_CONTEXT_LOST); CHECK(done == GL_TRUE);
    CHECK_ERR(glGetSynciv(y, GL_SYNC_STATUS, 1, nullptr, &v), GL_CONTEXT_LOST); CHECK(v == GL_SIGNALED);
    g_resets.flags = abi::kResetGpuDown;
    CHECK(glGetGraphicsResetStatus() == GL_UNKNOWN_CONTEXT_RESET && glGetGraphicsResetStatus() == GL_UNKNOWN_CONTEXT_RESET);
    CHECK(!robust_init());
    g_resets = {}, ctx().lost = ctx().lose_on_reset = false;
    glDeleteSync(y), glDeleteQueries(1, &q), glDeleteProgram(p), glBindTexture(GL_TEXTURE_2D, 0), glDeleteTextures(1, &t);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_block_storage() {
    HwScope hw;
    const GLenum fmt = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
    const size_t bb = 16;
    GLint v = -1;
    CHECK_ERR(glPixelStorei(GL_UNPACK_COMPRESSED_BLOCK_SIZE, -1), GL_INVALID_VALUE);
    glGetIntegerv(GL_PACK_COMPRESSED_BLOCK_DEPTH, &v); CHECK(v == 0);
    // 5 x 4 blocks in memory, 3 x 2 of them from block (1, 1) are the image
    std::vector<uint8_t> all(5 * 4 * bb * 3), want, got(all.size(), 0xee);
    for (size_t i = 0; i < all.size(); ++i) all[i] = uint8_t(i * 7 + i / 251);
    auto cut = [&](size_t z0, size_t n) {
        want.clear();
        for (size_t z = z0; z < z0 + n; ++z)
            for (size_t y = 1; y < 3; ++y) want.insert(want.end(), &all[(z * 20 + y * 5 + 1) * bb], &all[(z * 20 + y * 5 + 4) * bb]);
    };
    auto store = [](bool pack, GLint row, GLint px, GLint rows, GLint imgh, GLint imgs) {
        const GLenum s[] = {GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_PIXELS, GL_UNPACK_SKIP_ROWS, GL_UNPACK_IMAGE_HEIGHT, GL_UNPACK_SKIP_IMAGES};
        const GLenum k[] = {GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS, GL_PACK_IMAGE_HEIGHT, GL_PACK_SKIP_IMAGES};
        const GLint n[] = {row, px, rows, imgh, imgs};
        for (int i = 0; i < 5; ++i) glPixelStorei(pack ? k[i] : s[i], n[i]);
    };
    auto block = [](bool pack, GLint w, GLint h, GLint d, GLint s) {
        const GLenum b = pack ? GL_PACK_COMPRESSED_BLOCK_WIDTH : GL_UNPACK_COMPRESSED_BLOCK_WIDTH;
        glPixelStorei(b, w), glPixelStorei(b + 1, h), glPixelStorei(b + 2, d), glPixelStorei(b + 3, s);
    };
    GLuint t[2], pbo;
    glGenTextures(2, t), glBindTexture(GL_TEXTURE_2D, t[0]);
    cut(0, 1);
    // Ordinary pixel store state does not count for blocks
    store(false, 18, 4, 4, 16, 0);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, fmt, 12, 8, 0, 6 * bb, all.data());
    glGetCompressedTexImage(GL_TEXTURE_2D, 0, got.data()); CHECK(!std::memcmp(got.data(), all.data(), 6 * bb));
    block(false, 4, 4, 1, 16);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, fmt, 12, 8, 0, 6 * bb, all.data());
    glGetCompressedTexImage(GL_TEXTURE_2D, 0, got.data()); CHECK(!std::memcmp(got.data(), want.data(), 6 * bb));
    CHECK_ERR(glCompressedTexImage2D(GL_TEXTURE_2D, 0, fmt, 12, 8, 0, 20 * bb, all.data()), GL_INVALID_VALUE);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 2);
    CHECK_ERR(glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 12, 8, fmt, 6 * bb, all.data()), GL_INVALID_OPERATION);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 4);
    // Sub-images, from a pixel buffer that is too small and one that is not, and from a list
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, fmt, 12, 8, 0, 6 * bb, nullptr);
    glGenBuffers(1, &pbo), glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo), glBufferData(GL_PIXEL_UNPACK_BUFFER, 14 * bb - 1, all.data(), GL_STATIC_DRAW);
    CHECK_ERR(glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 12, 8, fmt, 6 * bb, nullptr), GL_INVALID_OPERATION);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, 14 * bb, all.data(), GL_STATIC_DRAW);
    CHECK_ERR(glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 12, 8, fmt, 6 * bb, nullptr), GL_NO_ERROR);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0), glDeleteBuffers(1, &pbo);
    glGetCompressedTexImage(GL_TEXTURE_2D, 0, got.data()); CHECK(!std::memcmp(got.data(), want.data(), 6 * bb));
    const GLuint list = glGenLists(1);
    std::vector<uint8_t> copy = all;
    glNewList(list, GL_COMPILE), glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 12, 8, fmt, 6 * bb, copy.data()), glEndList();
    std::fill(copy.begin(), copy.end(), 0);
    glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 12, 8, fmt, 6 * bb, copy.data());
    store(false, 0, 0, 0, 0, 0), block(false, 0, 0, 0, 0);
    glCallList(list), glDeleteLists(list, 1);
    glGetCompressedTexImage(GL_TEXTURE_2D, 0, got.data()); CHECK(!std::memcmp(got.data(), want.data(), 6 * bb));
    glGetIntegerv(GL_UNPACK_COMPRESSED_BLOCK_WIDTH, &v); CHECK(v == 0);

    // Layers, read back to the same places
    glBindTexture(GL_TEXTURE_2D_ARRAY, t[1]);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    store(false, 20, 4, 4, 16, 1), block(false, 4, 4, 1, 16), cut(1, 2);
    glCompressedTexImage3D(GL_TEXTURE_2D_ARRAY, 0, fmt, 12, 8, 2, 0, 12 * bb, all.data());
    glGetCompressedTexImage(GL_TEXTURE_2D_ARRAY, 0, got.data()); CHECK(!std::memcmp(got.data(), want.data(), 12 * bb));
    store(true, 20, 4, 4, 16, 1), block(true, 4, 4, 1, 16);
    for (int sub = 0; sub < 2; ++sub) {
        std::fill(got.begin(), got.end(), 0xee);
        if (sub) glGetCompressedTextureSubImage(t[1], 0, 0, 0, 0, 12, 8, 2, GLsizei(got.size()), got.data());
        else glGetCompressedTexImage(GL_TEXTURE_2D_ARRAY, 0, got.data());
        bool ok = true;
        for (size_t i = 0; i < got.size(); ++i) {
            const size_t b = i / bb, z = b / 20, y = b % 20 / 5, x = b % 5;
            ok &= got[i] == (z > 0 && y > 0 && y < 3 && x > 0 && x < 4 ? all[i] : 0xee);
        }
        CHECK(ok);
    }
    CHECK_ERR(glGetnCompressedTexImage(GL_TEXTURE_2D_ARRAY, 0, GLsizei((2 * 20 + 14) * bb - 1), got.data()), GL_INVALID_OPERATION);
    CHECK_ERR(glGetnCompressedTexImage(GL_TEXTURE_2D_ARRAY, 0, GLsizei((2 * 20 + 14) * bb), got.data()), GL_NO_ERROR);
    glPopClientAttrib(), glGetIntegerv(GL_PACK_COMPRESSED_BLOCK_SIZE, &v); CHECK(v == 0);
    glDeleteTextures(2, t);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_texture_stencil8() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_texture_stencil8") == listed_ext("GL_ARB_stencil_texturing"));
    GLuint t[4], vao, fbo, ms;
    glGenTextures(4, t), glBindTexture(GL_TEXTURE_2D, t[0]);
    uint8_t px[16], got[64];
    for (int i = 0; i < 16; ++i) px[i] = uint8_t(i * 16 + 3);
    if (!listed_ext("GL_ARB_texture_stencil8")) {
        CHECK_ERR(glTexImage2D(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX8, 4, 4, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, px), GL_INVALID_VALUE);
        glDeleteTextures(4, t);
        return;
    }
    auto same = [&](const uint8_t* a, size_t n) {
        for (size_t i = 0; i < n; ++i)
            if (got[i] != a[i]) return std::printf("  byte %zu: %u, not %u\n", i, got[i], a[i]), false;
        return true;
    };
    glPixelStorei(GL_PACK_ALIGNMENT, 1), glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    // Formats agree with the image on both sides
    for (const GLenum f : {GLenum(GL_RED), GLenum(GL_DEPTH_COMPONENT), GLenum(GL_RED_INTEGER)})
        CHECK_ERR(glTexImage2D(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX8, 4, 4, 0, f, GL_UNSIGNED_BYTE, px), GL_INVALID_OPERATION);
    for (const GLenum f : {GLenum(GL_RGBA8), GLenum(GL_DEPTH_COMPONENT24), GLenum(GL_DEPTH24_STENCIL8)})
        CHECK_ERR(glTexImage2D(GL_TEXTURE_2D, 0, GLint(f), 4, 4, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, px), GL_INVALID_OPERATION);
    CHECK_ERR(glTexImage2D(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX8, 4, 4, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, px), GL_NO_ERROR);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got); CHECK(same(px, 16));
    GLint v = -1;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_STENCIL_SIZE, &v); CHECK(v == 8);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_DEPTH_SIZE, &v); CHECK(v == 0);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_DEPTH_TYPE, &v); CHECK(v == GL_NONE);
    glGetInternalformativ(GL_TEXTURE_2D, GL_STENCIL_INDEX8, GL_FILTER, 1, &v); CHECK(v == GL_NONE);
    glGetInternalformativ(GL_TEXTURE_3D, GL_STENCIL_INDEX8, GL_INTERNALFORMAT_SUPPORTED, 1, &v); CHECK(v == GL_FALSE);
    CHECK_ERR(glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, got), GL_INVALID_OPERATION);
    CHECK_ERR(glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, got), GL_INVALID_OPERATION);
    CHECK_ERR(glGenerateMipmap(GL_TEXTURE_2D), GL_INVALID_OPERATION);
    // Other types and the index operations
    const uint16_t sh[4] = {0x101, 0x1f2, 7, 9};
    const uint8_t low[4] = {3, 0xe6, 15, 19};
    glPixelTransferi(GL_INDEX_SHIFT, 1), glPixelTransferi(GL_INDEX_OFFSET, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 2, 2, GL_STENCIL_INDEX, GL_UNSIGNED_SHORT, sh);
    glPixelTransferi(GL_INDEX_SHIFT, 0), glPixelTransferi(GL_INDEX_OFFSET, 0);
    px[5] = low[0], px[6] = 0xe5, px[9] = low[2], px[10] = low[3];
    CHECK_ERR(glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 2, 2, GL_RED, GL_UNSIGNED_BYTE, sh), GL_INVALID_OPERATION);
    float fl[4];
    glGetTextureSubImage(t[0], 0, 1, 1, 0, 2, 2, 1, GL_STENCIL_INDEX, GL_FLOAT, sizeof(fl), fl);
    CHECK(fl[0] == 3 && fl[1] == 0xe5 && fl[2] == 15 && fl[3] == 19);
    // Sampled as unsigned integers whatever the texture mode says
    glGenVertexArrays(1, &vao), glBindVertexArray(vao);
    const GLuint fetch = program(kFullVs, "#version 150\nuniform usampler2D s; out vec4 o; void main() { o = vec4(texelFetch(s, ivec2(gl_FragCoord.xy), 0)); }", nullptr);
    const GLuint arr = program(kFullVs, "#version 150\nuniform usampler2DArray s; out vec4 o; void main() { o = vec4(texelFetch(s, ivec3(gl_FragCoord.xy, 1), 0)); }", nullptr);
    const GLuint msf = program(kFullVs, "#version 150\nuniform usampler2DMS s; out vec4 o; void main() { o = vec4(texelFetch(s, ivec2(gl_FragCoord.xy), 1)); }", nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    FloatTarget rt(4, 4);
    glBindTexture(GL_TEXTURE_2D, t[0]);
    auto shows = [&](GLuint p, const uint8_t* a) {
        rt.bind(), glUseProgram(p), glClearColor(9, 9, 9, 9), glClear(GL_COLOR_BUFFER_BIT), full_tri(), rt.read();
        for (int i = 0; i < 16; ++i)
            if (const float* c = rt.at(i % 4, i / 4); c[0] != a[i] || c[1] != 0 || c[2] != 0 || c[3] != 1)
                return std::printf("  pixel %d: %g %g %g %g\n", i, double(c[0]), double(c[1]), double(c[2]), double(c[3])), false;
        return true;
    };
    CHECK(shows(fetch, px));
    glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT); CHECK(shows(fetch, px));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR), rt.bind(), glUseProgram(fetch), full_tri(), rt.read(); CHECK(rt.at(1, 1)[0] == 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    // As the stencil attachment, not as another one
    glGenFramebuffers(1, &fbo), glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, t[0], 0), glDrawBuffer(GL_NONE), glReadBuffer(GL_NONE);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_TEXTURE_2D, t[0], 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glReadPixels(0, 0, 4, 4, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got); CHECK(same(px, 16));
    CHECK_ERR(glReadPixels(0, 0, 4, 4, GL_DEPTH_COMPONENT, GL_FLOAT, got), GL_INVALID_OPERATION);
    glEnable(GL_SCISSOR_TEST), glScissor(0, 0, 4, 1), glClearStencil(0x77), glClear(GL_STENCIL_BUFFER_BIT), glDisable(GL_SCISSOR_TEST);
    std::memset(px, 0x77, 4);
    glReadPixels(0, 0, 4, 4, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got); CHECK(same(px, 16));
    // Copies of the stencil buffer: whole images, parts and layers
    glBindTexture(GL_TEXTURE_2D, t[1]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    CHECK_ERR(glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 0, 0, 4, 4, 0), GL_INVALID_OPERATION);
    CHECK_ERR(glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX8, 0, 0, 4, 4, 0), GL_NO_ERROR);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got); CHECK(same(px, 16));
    glBindTexture(GL_TEXTURE_2D_ARRAY, t[2]), glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_STENCIL_INDEX8, 4, 4, 2);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    std::vector<uint8_t> two(32, 0x21);
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 4, 4, 2, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, two.data());
    CHECK_ERR(glCopyTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 1, 0, 0, 4, 4), GL_NO_ERROR);
    std::memcpy(two.data() + 16, px, 16);
    glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got); CHECK(same(two.data(), 32));
    CHECK(shows(arr, px));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    // Clears and copies by name
    const uint8_t c = 0x5a;
    CHECK_ERR(glClearTexImage(t[1], 0, GL_RED, GL_UNSIGNED_BYTE, &c), GL_INVALID_OPERATION);
    CHECK_ERR(glClearTexImage(t[1], 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &c), GL_NO_ERROR);
    glBindTexture(GL_TEXTURE_2D, t[1]), std::fill(two.begin(), two.end(), c);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got); CHECK(same(two.data(), 16));
    CHECK_ERR(glCopyImageSubData(t[0], GL_TEXTURE_2D, 0, 0, 0, 0, t[1], GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1), GL_NO_ERROR);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got); CHECK(same(px, 16));
    // The stencil of packed images reads alone; three-dimensional images have none
    const uint32_t ds[4] = {0x80000011, 0x80000022, 0x80000033, 0x80000044};
    const uint8_t part[4] = {0x11, 0x22, 0x33, 0x44};
    glBindTexture(GL_TEXTURE_2D, t[3]), glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, 2, 2, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, ds);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got); CHECK(same(part, 4));
    glBindTexture(GL_TEXTURE_2D, t[0]), glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 2, 2, 0, GL_DEPTH_COMPONENT, GL_FLOAT, fl);
    CHECK_ERR(glGetTexImage(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got), GL_INVALID_OPERATION);
    CHECK_ERR(glTexImage3D(GL_TEXTURE_3D, 0, GL_STENCIL_INDEX8, 4, 4, 4, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, nullptr), GL_INVALID_OPERATION);
    // Multisample images
    if (listed_ext("GL_ARB_texture_multisample")) {
        glGenTextures(1, &ms), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, ms);
        CHECK_ERR(glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_STENCIL_INDEX1, 4, 4, GL_TRUE), GL_INVALID_ENUM);
        CHECK_ERR(glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_STENCIL_INDEX8, 4, 4, GL_TRUE), GL_NO_ERROR);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_TEXTURE_2D_MULTISAMPLE, ms, 0);
        CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glClearStencil(0x5a), glClear(GL_STENCIL_BUFFER_BIT), glBindFramebuffer(GL_FRAMEBUFFER, 0);
        CHECK(shows(msf, two.data()));
        glDeleteTextures(1, &ms);
    }
    glClearStencil(0), glUseProgram(0), glBindVertexArray(0), glDeleteVertexArrays(1, &vao), glDeleteFramebuffers(1, &fbo), glDeleteTextures(4, t);
    for (const GLuint p : {fetch, arr, msf}) glDeleteProgram(p);
    glPixelStorei(GL_PACK_ALIGNMENT, 4), glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    CHECK(take_err() == GL_NO_ERROR);
}
