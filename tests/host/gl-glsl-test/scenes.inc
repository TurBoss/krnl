// Random GL 1.x scenes through the API, for comparing the images of two devices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
struct Rng {
    uint32_t s;
    uint32_t u() { s ^= s << 13, s ^= s >> 17, s ^= s << 5; return s; }
    uint32_t below(uint32_t n) { return u() % n; }
    bool one(uint32_t n) { return below(n) == 0; }
    float f(float a, float b) { return a + (b - a) * static_cast<float>(u() % 4096u) / 4095.0f; }
    void v(float* o, int n, float a, float b) { for (int i = 0; i < n; ++i) o[i] = f(a, b); }
    template <class T, size_t N> T of(const T (&a)[N]) { return a[below(N)]; }
};

// Whether the environment variable NO names a feature to leave out, to narrow a difference down
bool g_norm() { return glIsEnabled(GL_NORMALIZE); }
bool no(const char* what) { const char* e = std::getenv("NO"); return e && std::strstr(e, what); }

void scene_textures(Rng& r, GLuint (&tex)[4]) {
    glGenTextures(4, tex);
    const GLenum fmts[] = {GL_RGBA, GL_RGB, GL_LUMINANCE, GL_LUMINANCE_ALPHA, GL_ALPHA, GL_INTENSITY, GL_RGB5_A1, GL_RGBA4, GL_RGB8};
    const GLenum mags[] = {GL_NEAREST, GL_LINEAR}, wraps[] = {GL_REPEAT, GL_CLAMP_TO_EDGE, GL_MIRRORED_REPEAT, GL_CLAMP};
    for (GLuint t : tex) {
        const uint32_t n = 4u << r.below(3), m = 4u << r.below(3);
        std::vector<uint8_t> img(n * m * 4);
        const GLenum fmt = r.of(fmts);
        const bool narrow = fmt == GL_RGB5_A1 || fmt == GL_RGBA4; // texels that 16 bits hold too
        for (uint32_t i = 0; i < n * m * 4; ++i) img[i] = narrow ? static_cast<uint8_t>(r.below(2) * 255) : static_cast<uint8_t>((i / 4 / 2 % 2 ? 60 : 200) + r.below(50));
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(r.of(wraps)));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(r.of(wraps)));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(r.of(mags)));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(r.one(2) || narrow ? r.of(mags) : GL_LINEAR_MIPMAP_NEAREST));
        glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
        glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(fmt), static_cast<GLsizei>(n), static_cast<GLsizei>(m), 0, GL_RGBA, GL_UNSIGNED_BYTE, img.data());
    }
}

void scene_env(Rng& r) {
    const GLint modes[] = {GL_MODULATE, GL_REPLACE, GL_DECAL, GL_BLEND, GL_ADD, GL_COMBINE};
    const GLint ops[] = {GL_REPLACE, GL_MODULATE, GL_ADD, GL_ADD_SIGNED, GL_INTERPOLATE, GL_SUBTRACT};
    const GLint srcs[] = {GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT, GL_PRIMARY_COLOR};
    const GLint cops[] = {GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA};
    float c[4];
    r.v(c, 4, 0, 1);
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, c);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, r.of(modes));
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, r.of(ops));
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, r.of(ops));
    for (GLenum i = 0; i < 3; ++i) {
        glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB + i, r.of(srcs));
        glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA + i, r.of(srcs));
        glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB + i, r.of(cops));
        glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA + i, cops[2 + r.below(2)]);
    }
    glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE, static_cast<float>(1u << r.below(3)));
    glTexEnvf(GL_TEXTURE_ENV, GL_ALPHA_SCALE, static_cast<float>(1u << r.below(3)));
}

void scene_lights(Rng& r) {
    float v[4];
    r.v(v, 4, 0, 0.5f), glLightModelfv(GL_LIGHT_MODEL_AMBIENT, v);
    glLightModeli(GL_LIGHT_MODEL_LOCAL_VIEWER, r.one(2));
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, r.one(2));
    glLightModeli(GL_LIGHT_MODEL_COLOR_CONTROL, r.one(3) ? GL_SEPARATE_SPECULAR_COLOR : GL_SINGLE_COLOR);
    for (GLenum l = GL_LIGHT0; l < GL_LIGHT0 + 3; ++l) {
        r.one(2) ? glEnable(l) : glDisable(l);
        for (GLenum p : {GL_AMBIENT, GL_DIFFUSE, GL_SPECULAR}) r.v(v, 4, 0, 1), glLightfv(l, p, v);
        r.v(v, 3, -2, 2), v[3] = r.one(2) ? 0.0f : 1.0f, glLightfv(l, GL_POSITION, v);
        r.v(v, 3, -1, 1), v[2] -= 1.5f, glLightfv(l, GL_SPOT_DIRECTION, v);
        glLightf(l, GL_SPOT_CUTOFF, r.one(3) ? r.f(20, 80) : 180.0f);
        glLightf(l, GL_SPOT_EXPONENT, r.f(0, 8));
        glLightf(l, GL_CONSTANT_ATTENUATION, r.f(0.5f, 1)), glLightf(l, GL_LINEAR_ATTENUATION, r.f(0, 0.3f)), glLightf(l, GL_QUADRATIC_ATTENUATION, r.f(0, 0.2f));
    }
    for (GLenum face : {GL_FRONT, GL_BACK}) {
        for (GLenum p : {GL_AMBIENT, GL_DIFFUSE, GL_SPECULAR, GL_EMISSION}) r.v(v, 4, 0, p == GL_EMISSION ? 0.2f : 1), glMaterialfv(face, p, v);
        glMaterialf(face, GL_SHININESS, r.f(1, 40));
    }
    const GLenum track[] = {GL_AMBIENT, GL_DIFFUSE, GL_SPECULAR, GL_EMISSION, GL_AMBIENT_AND_DIFFUSE};
    glColorMaterial(r.one(2) ? GL_FRONT_AND_BACK : GL_FRONT, r.of(track));
    r.one(2) ? glEnable(GL_COLOR_MATERIAL) : glDisable(GL_COLOR_MATERIAL);
}

void scene_state(Rng& r, const GLuint (&tex)[4]) {
    auto cap = [&](GLenum c, uint32_t n) { const bool on = r.one(n); on ? glEnable(c) : glDisable(c); return on; };
    float v[4];
    glMatrixMode(GL_PROJECTION), glLoadIdentity();
    r.one(2) ? glFrustum(-1, 1, -1, 1, 1, 10) : glOrtho(-2, 2, -2, 2, 1, 10);
    glMatrixMode(GL_MODELVIEW), glLoadIdentity();
    glTranslatef(r.f(-0.5f, 0.5f), r.f(-0.5f, 0.5f), -3.0f), glRotatef(r.f(0, 360), r.f(-1, 1), 1, r.f(-1, 1));
    if (r.one(3)) glScalef(r.f(0.5f, 1.5f), r.f(0.5f, 1.5f), r.f(0.5f, 1.5f));
    if (cap(GL_LIGHTING, 2)) scene_lights(r);
    cap(GL_NORMALIZE, 2);
    glShadeModel(r.one(3) ? GL_FLAT : GL_SMOOTH);
    const GLint gens[] = {GL_OBJECT_LINEAR, GL_EYE_LINEAR, GL_SPHERE_MAP};
    for (GLenum u = 0; u < 2; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(GL_TEXTURE_2D, tex[r.below(4)]);
        if (cap(GL_TEXTURE_2D, 2)) scene_env(r);
        const GLint gen = r.of(gens);
        const bool on = r.one(3);
        if (on && gen == GL_SPHERE_MAP) glEnable(GL_NORMALIZE); // the generated shaders always do for these
        for (GLenum c = 0; c < 2; ++c) {
            on ? glEnable(GL_TEXTURE_GEN_S + c) : glDisable(GL_TEXTURE_GEN_S + c);
            glTexGeni(GL_S + c, GL_TEXTURE_GEN_MODE, gen);
            r.v(v, 4, -1, 1), glTexGenfv(GL_S + c, GL_OBJECT_PLANE, v);
            r.v(v, 4, -1, 1), glTexGenfv(GL_S + c, GL_EYE_PLANE, v);
        }
        glMatrixMode(GL_TEXTURE), glLoadIdentity();
        if (r.one(3)) glTranslatef(r.f(0, 1), r.f(0, 1), 0), glScalef(r.f(0.5f, 2), r.f(0.5f, 2), 1);
        glMatrixMode(GL_MODELVIEW);
    }
    glActiveTexture(GL_TEXTURE0);
    const GLint fogs[] = {GL_LINEAR}; // the others are curves between the vertices with per-pixel fog
    if (cap(GL_FOG, 3) && no("fog")) glDisable(GL_FOG);
    else r.v(v, 4, 0, 1), glFogfv(GL_FOG_COLOR, v), glFogi(GL_FOG_MODE, r.of(fogs)), glFogf(GL_FOG_DENSITY, r.f(0.05f, 0.5f)), glFogf(GL_FOG_START, 0.5f), glFogf(GL_FOG_END, 9);
    const GLenum src[] = {GL_ONE, GL_SRC_ALPHA, GL_DST_COLOR, GL_ONE_MINUS_DST_ALPHA, GL_ZERO}, dst[] = {GL_ZERO, GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_COLOR, GL_DST_ALPHA};
    if (cap(GL_BLEND, 3)) glBlendFunc(r.of(src), r.of(dst));
    if (cap(GL_ALPHA_TEST, 4)) glAlphaFunc(r.one(2) ? GL_GREATER : GL_LEQUAL, r.f(0.2f, 0.8f));
    const GLenum cmps[] = {GL_LESS, GL_LEQUAL, GL_GREATER, GL_ALWAYS};
    if (cap(GL_DEPTH_TEST, 2)) glDepthFunc(r.of(cmps)), glDepthMask(!r.one(4));
    if (cap(GL_CULL_FACE, 4)) glCullFace(r.one(2) ? GL_BACK : GL_FRONT);
    glFrontFace(r.one(4) ? GL_CW : GL_CCW);
    if (cap(GL_SCISSOR_TEST, 5)) glScissor(static_cast<GLint>(r.below(20)), static_cast<GLint>(r.below(20)), 30, 30);
    if (cap(GL_STENCIL_TEST, 4)) glStencilFunc(r.one(2) ? GL_EQUAL : GL_ALWAYS, static_cast<GLint>(r.below(2)), 0xff), glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    r.v(v, 3, -1, 1), v[3] = r.f(0, 0.5f);
    if (cap(GL_CLIP_PLANE0, 4)) { const GLdouble p[4] = {v[0], v[1], v[2], v[3]}; glClipPlane(GL_CLIP_PLANE0, p); }
    glColorMask(!r.one(8), !r.one(8), !r.one(8), !r.one(8));
    cap(GL_COLOR_SUM, 4);
    const GLenum faces[] = {GL_FRONT, GL_BACK, GL_FRONT_AND_BACK};
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    if (r.one(6) && !no("mode")) glPolygonMode(r.of(faces), r.one(2) ? GL_LINE : GL_POINT);
    if (no("light")) glDisable(GL_LIGHTING);
    if (no("blend")) glDisable(GL_BLEND);
    if (no("alpha")) glDisable(GL_ALPHA_TEST);
    if (no("depth")) glDisable(GL_DEPTH_TEST);
    if (no("stencil")) glDisable(GL_STENCIL_TEST);
    if (no("cull")) glDisable(GL_CULL_FACE);
    if (no("plane")) glDisable(GL_CLIP_PLANE0);
    if (no("sum")) glDisable(GL_COLOR_SUM);
    for (GLenum u = 2; u-- > 0;) {
        glActiveTexture(GL_TEXTURE0 + u);
        if (no("tex")) glDisable(GL_TEXTURE_2D);
        if (no("gen")) glDisable(GL_TEXTURE_GEN_S), glDisable(GL_TEXTURE_GEN_T);
    }
    glPointSize(static_cast<float>(1u + r.below(6)));
    if (r.one(5)) glViewport(5, 8, 40, 36), glDepthRange(0.1, 0.7);
}

struct SceneVert { float tc[2], n[3], c[4], p[3]; };

void scene_draw(Rng& r) {
    const GLenum prims[] = {GL_TRIANGLES, GL_QUADS, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN, GL_QUAD_STRIP, GL_POLYGON, GL_POINTS};
    const uint32_t n = 12, way = r.below(4);
    GLenum prim = r.of(prims);
    if (prim == GL_POINTS && no("point")) prim = GL_TRIANGLES;
    std::vector<SceneVert> vb(n);
    if (std::getenv("DUMP")) {
        GLint sm = 0, lt = 0, t0 = glIsEnabled(GL_TEXTURE_2D), env = 0, crgb = 0, ca = 0;
        glGetIntegerv(GL_SHADE_MODEL, &sm), lt = glIsEnabled(GL_LIGHTING);
        glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &env), glGetTexEnviv(GL_TEXTURE_ENV, GL_COMBINE_RGB, &crgb), glGetTexEnviv(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, &ca);
        std::printf("  prim %x way %u shade %x light %d tex0 %d env %x %x %x colormat %d two %d fog %d depth %d blend %d sum %d\n", prim, way, sm, lt, t0, env, crgb, ca, glIsEnabled(GL_COLOR_MATERIAL), ctx().light_two_side, glIsEnabled(GL_FOG), glIsEnabled(GL_DEPTH_TEST), glIsEnabled(GL_BLEND), glIsEnabled(GL_COLOR_SUM));
        for (uint32_t u = 0; u < 2; ++u) {
            const GlTexUnit& q = ctx().tex_units[u];
            const GlTexture* t = find_tex(ctx(), q.bound[kTgt2D]);
            glActiveTexture(GL_TEXTURE0 + u);
            if (t && glIsEnabled(GL_TEXTURE_2D)) std::printf("    unit %u base %x ifmt %x %ux%u filter %x %x wrap %x %x env %x rgb %x: %x %x %x / %x %x %x x%g a %x: %x %x %x / %x %x %x x%g gen %d %x norm %d\n", u, t->base_fmt, t->ifmt, t->width, t->height, t->min_filter, t->mag_filter, t->wrap_s, t->wrap_t,
                q.env_mode, q.combine_rgb, q.src_rgb[0], q.src_rgb[1], q.src_rgb[2], q.op_rgb[0], q.op_rgb[1], q.op_rgb[2], q.rgb_scale, q.combine_alpha, q.src_alpha[0], q.src_alpha[1], q.src_alpha[2], q.op_alpha[0], q.op_alpha[1], q.op_alpha[2], q.alpha_scale, glIsEnabled(GL_TEXTURE_GEN_S), q.gen_mode[0], g_norm());
        }
        glActiveTexture(GL_TEXTURE0);
    }
    for (uint32_t i = 0; i < n; ++i) {
        SceneVert& k = vb[i];
        const float a = 6.2831853f * static_cast<float>(i) / static_cast<float>(n);
        r.v(k.tc, 2, -1, 2), r.v(k.n, 3, -0.4f, 0.4f), k.n[2] += 0.9f, r.v(k.c, 4, 0, 1);
        k.p[0] = 1.6f * std::cos(a), k.p[1] = 1.6f * std::sin(a), k.p[2] = 0.0f; // convex and planar for polygons
        if (prim != GL_POLYGON) r.v(k.p, 3, -1.5f, 1.5f);
        if (prim == GL_QUADS && i % 4 == 3) // planar parallelograms
            for (int c = 0; c < 3; ++c) k.p[c] = vb[i - 3].p[c] + vb[i - 1].p[c] - vb[i - 2].p[c];
        if (prim == GL_QUAD_STRIP && i > 1)
            for (int c = 0; c < 3; ++c) k.p[c] = i % 2 ? k.p[c] : vb[i - 2].p[c] + (c == static_cast<int>(i / 2 % 3) ? 0.5f : 0.1f);
        if (prim == GL_QUAD_STRIP && i % 2)
            for (int c = 0; c < 3; ++c) k.p[c] = vb[i - 1].p[c] + (c == 1 ? 0.8f : 0.2f);
    }
    if (way < 2) {
        GLuint list = 0;
        if (way) list = glGenLists(1), glNewList(list, GL_COMPILE);
        glBegin(prim);
        for (const SceneVert& k : vb) {
            if (r.one(8)) { float m[4]; r.v(m, 4, 0, 1), glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, m); }
            glMultiTexCoord2f(GL_TEXTURE1, k.tc[1], k.tc[0]), glTexCoord2fv(k.tc), glNormal3fv(k.n), glColor4fv(k.c), glSecondaryColor3f(k.c[1], k.c[2], k.c[0]), glVertex3fv(k.p);
        }
        glEnd();
        if (way) glEndList(), glCallList(list), glDeleteLists(list, 1);
        return;
    }
    GLuint bo = 0;
    uintptr_t base = reinterpret_cast<uintptr_t>(vb.data());
    if (way == 3) glGenBuffers(1, &bo), glBindBuffer(GL_ARRAY_BUFFER, bo), glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(n * sizeof(SceneVert)), vb.data(), GL_STATIC_DRAW), base = 0;
    const GLsizei st = sizeof(SceneVert);
    glVertexPointer(3, GL_FLOAT, st, reinterpret_cast<const void*>(base + offsetof(SceneVert, p))), glEnableClientState(GL_VERTEX_ARRAY);
    glColorPointer(4, GL_FLOAT, st, reinterpret_cast<const void*>(base + offsetof(SceneVert, c))), glEnableClientState(GL_COLOR_ARRAY);
    glNormalPointer(GL_FLOAT, st, reinterpret_cast<const void*>(base + offsetof(SceneVert, n))), glEnableClientState(GL_NORMAL_ARRAY);
    for (GLenum u = 0; u < 2; ++u)
        glClientActiveTexture(GL_TEXTURE0 + u), glTexCoordPointer(2, GL_FLOAT, st, reinterpret_cast<const void*>(base + offsetof(SceneVert, tc))), glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    uint16_t idx[n];
    for (uint32_t i = 0; i < n; ++i) idx[i] = static_cast<uint16_t>(i);
    r.one(2) ? glDrawArrays(prim, 0, static_cast<GLsizei>(n)) : glDrawElements(prim, static_cast<GLsizei>(n), GL_UNSIGNED_SHORT, idx);
    for (GLenum u = 2; u-- > 0;) glClientActiveTexture(GL_TEXTURE0 + u), glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    for (GLenum a : {GL_VERTEX_ARRAY, GL_COLOR_ARRAY, GL_NORMAL_ARRAY}) glDisableClientState(a);
    if (bo) glBindBuffer(GL_ARRAY_BUFFER, 0), glDeleteBuffers(1, &bo);
}

std::vector<uint32_t> scene(uint32_t seed) {
    Rng r{seed * 2654435761u | 1u};
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    GLuint tex[4];
    scene_textures(r, tex);
    glViewport(0, 0, kW, kH);
    glClearColor(0.2f, 0.3f, 0.4f, 0.5f), glClearDepth(r.one(2) ? 1.0 : 0.6), glClearStencil(static_cast<GLint>(r.below(2)));
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    for (uint32_t d = 0; d < 3; ++d) {
        scene_state(r, tex);
        const char* only = std::getenv("DRAW");
        if (only && static_cast<uint32_t>(std::atoi(only)) != d) glColorMask(0, 0, 0, 0), glDepthMask(0), glDisable(GL_STENCIL_TEST);
        scene_draw(r);
        glDepthMask(1);
    }
    glColorMask(1, 1, 1, 1);
    std::vector<uint32_t> img(kW * kH);
    glReadPixels(0, 0, kW, kH, GL_BGRA, GL_UNSIGNED_BYTE, img.data());
    glDeleteTextures(4, tex);
    glPopAttrib();
    return img;
}

// Share of pixels, in 1/1000, with a channel off by more than tol
uint32_t scene_off(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, int tol) {
    uint32_t n = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        bool off = false;
        for (int s = 0; s < 32; s += 8) off |= std::abs(static_cast<int>(a[i] >> s & 255u) - static_cast<int>(b[i] >> s & 255u)) > tol;
        n += off;
    }
    return static_cast<uint32_t>(n * 1000u / a.size());
}
