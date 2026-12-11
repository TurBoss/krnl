#include "gl/gl.h"
#include "common/ring_client.h"

namespace {

void log_str(abi::IoRing& ring, int32_t fd, const char* s) {
    if (fd < 0) return;
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                       reinterpret_cast<uintptr_t>(s),
                                       static_cast<uint32_t>(usr::cstr_len(s)), 0, 14));
}

void close_fd(abi::IoRing& ring, int32_t fd) {
    if (fd < 0) return;
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 15));
}

uint32_t parse_max_frames(abi::IoRing& ring) {
    int32_t afd = usr::p9_open(ring, "/proc/args", abi::kOpenRead);
    if (afd < 0) return 600u;
    char abuf[96]{};
    int32_t an = usr::p9_read(ring, afd, abuf, sizeof(abuf) - 1u);
    close_fd(ring, afd);
    if (an <= 0) return 600u;
    abuf[an] = '\0';
    for (int32_t i = 0; i < an; ++i) {
        if (abuf[i] == '-' && abuf[i + 1] == '-' && abuf[i + 2] == 'o') return 2u;
        if (abuf[i] == ' ' && abuf[i + 1] >= '0' && abuf[i + 1] <= '9') {
            uint32_t v = 0u;
            int32_t j = i + 1;
            while (j < an && abuf[j] >= '0' && abuf[j] <= '9') {
                v = v * 10u + static_cast<uint32_t>(abuf[j] - '0');
                ++j;
            }
            if (v > 0u) return v;
        }
    }
    return 600u;
}

void build_checker_tex(uint32_t* dst, uint32_t w, uint32_t h) {
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            bool border = (x < 3u || y < 3u || x >= w - 3u || y >= h - 3u);
            bool chk = (((x >> 3u) ^ (y >> 3u)) & 1u) != 0u;
            uint32_t r = border ? 245u : (chk ? 40u + (x * 180u) / w : 230u - (y * 120u) / h);
            uint32_t g = border ? 210u : (chk ? 180u - (y * 100u) / h : 90u + (x * 130u) / w);
            uint32_t b = border ? 60u  : (chk ? 235u : 60u + (y * 140u) / h);
            // GL_BGRA / XRGB8888
            dst[y * w + x] = 0xFF000000u | (r << 16u) | (g << 8u) | b;
        }
    }
}

void draw_textured_cube() {
    glBegin(GL_QUADS);
    // Front (+Z)
    glNormal3f(0.0f, 0.0f, 1.0f);
    glColor3f(1.0f, 1.0f, 1.0f);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(-1.0f, -1.0f,  1.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f( 1.0f, -1.0f,  1.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f( 1.0f,  1.0f,  1.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(-1.0f,  1.0f,  1.0f);
    // Back (-Z)
    glNormal3f(0.0f, 0.0f, -1.0f);
    glColor3f(0.95f, 0.85f, 0.85f);
    glTexCoord2f(0.0f, 0.0f); glVertex3f( 1.0f, -1.0f, -1.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f(-1.0f, -1.0f, -1.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f(-1.0f,  1.0f, -1.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f( 1.0f,  1.0f, -1.0f);
    // Top (+Y)
    glNormal3f(0.0f, 1.0f, 0.0f);
    glColor3f(0.85f, 1.0f, 0.90f);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(-1.0f,  1.0f,  1.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f( 1.0f,  1.0f,  1.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f( 1.0f,  1.0f, -1.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(-1.0f,  1.0f, -1.0f);
    // Bottom (-Y)
    glNormal3f(0.0f, -1.0f, 0.0f);
    glColor3f(0.85f, 0.85f, 1.0f);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(-1.0f, -1.0f, -1.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f( 1.0f, -1.0f, -1.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f( 1.0f, -1.0f,  1.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(-1.0f, -1.0f,  1.0f);
    // Right (+X)
    glNormal3f(1.0f, 0.0f, 0.0f);
    glColor3f(1.0f, 0.95f, 0.80f);
    glTexCoord2f(0.0f, 0.0f); glVertex3f( 1.0f, -1.0f,  1.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f( 1.0f, -1.0f, -1.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f( 1.0f,  1.0f, -1.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f( 1.0f,  1.0f,  1.0f);
    // Left (-X)
    glNormal3f(-1.0f, 0.0f, 0.0f);
    glColor3f(0.80f, 0.95f, 1.0f);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(-1.0f, -1.0f, -1.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f(-1.0f, -1.0f,  1.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f(-1.0f,  1.0f,  1.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(-1.0f,  1.0f, -1.0f);
    glEnd();
}

struct GlPyrVert { float x, y, z, r, g, b; };

constexpr GlPyrVert kPyrVerts[5] = {
    { 0.0f,  0.9f,  0.0f, 1.0f, 0.2f, 0.2f},
    {-0.7f, -0.6f,  0.7f, 0.2f, 1.0f, 0.2f},
    { 0.7f, -0.6f,  0.7f, 0.2f, 0.4f, 1.0f},
    { 0.7f, -0.6f, -0.7f, 1.0f, 1.0f, 0.2f},
    {-0.7f, -0.6f, -0.7f, 1.0f, 0.2f, 1.0f},
};

constexpr uint16_t kPyrIndices[12] = {
    0, 1, 2,
    0, 2, 3,
    0, 3, 4,
    0, 4, 1,
};

constexpr const char* kGlslFragTex =
    "uniform sampler2D u_tex;\n"
    "varying vec4 v_col; varying vec2 v_uv;\n"
    "void main() { gl_FragColor = texture2D(u_tex, v_uv) * v_col; }\n";

static uint32_t g_tex_pixels[64u * 64u];

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    int32_t cons_fd = usr::p9_open(ring, "/dev/cons", abi::kOpenWrite);
    while (cons_fd == abi::kErrAgain) cons_fd = usr::p9_open(ring, "/dev/cons", abi::kOpenWrite);
    uint32_t max_frames = parse_max_frames(ring);

    if (!glCreateContext()) {
        log_str(ring, cons_fd, "[gldemo] glCreateContext failed\n");
        close_fd(ring, cons_fd);
        usr::queue_exit(ring, 1);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    {
        char msg[160];
        size_t p = usr::append_str(msg, 0u, "[gldemo] drv=");
        p = usr::append_str(msg, p, glGetDriverName());
        p = usr::append_str(msg, p, " ");
        p = usr::append_uint(msg, p, glGetWidth());
        p = usr::append_str(msg, p, "x");
        p = usr::append_uint(msg, p, glGetHeight());
        p = usr::append_str(msg, p, glHasHw3d() ? " hw3d=1" : " hw3d=0");
        p = usr::append_str(msg, p, glHasDepthBuffer() ? " zbuf=1\n" : " zbuf=0\n");
        msg[p] = '\0';
        log_str(ring, cons_fd, msg);
    }

    uint32_t w = glGetWidth(), h = glGetHeight();
    glViewport(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
    glClearColor(0.06f, 0.08f, 0.14f, 1.0f);
    glClearDepth(1.0);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glPerspective(55.0f, static_cast<GLfloat>(w) / static_cast<GLfloat>(h > 0u ? h : 1u), 0.1f, 100.0f);

    build_checker_tex(g_tex_pixels, 64u, 64u);
    GLuint tex_id = 0u;
    glGenTextures(1, &tex_id);
    glBindTexture(GL_TEXTURE_2D, tex_id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_BGRA, GL_UNSIGNED_BYTE, g_tex_pixels);

    // Upload pyramid into VBO + IBO
    GLuint bufs[2] = {0u, 0u};
    glGenBuffers(2, bufs);
    glBindBuffer(GL_ARRAY_BUFFER, bufs[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kPyrVerts), kPyrVerts, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bufs[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(kPyrIndices), kPyrIndices, GL_STATIC_DRAW);

    // Compile & link GLSL ES fragment shader (GfxIr -> TGSI -> VirGL)
    GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(fs, 1, &kGlslFragTex, nullptr);
    glCompileShader(fs);
    GLuint prog = glCreateProgram();
    glAttachShader(prog, fs);
    glLinkProgram(prog);

    const GLfloat light_dir[4] = {0.4f, 0.6f, 0.8f, 0.0f};
    glLightfv(GL_LIGHT0, GL_POSITION, light_dir);

    uint32_t rendered = 0u;
    for (uint32_t f = 0u; f < max_frames; ++f) {
        GLfloat angle = static_cast<GLfloat>(f) * 2.5f + 25.0f;

        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glTranslatef(0.0f, 0.0f, -5.2f);

        // Textured lit spinning cube using GLSL shader + directional light
        glPushMatrix();
        glTranslatef(-1.1f, 0.0f, 0.0f);
        glRotatef(angle, 0.0f, 1.0f, 0.0f);
        glRotatef(angle * 0.65f, 1.0f, 0.0f, 0.0f);
        glEnable(GL_TEXTURE_2D);
        glEnable(GL_LIGHTING);
        glEnable(GL_LIGHT0);
        glBindTexture(GL_TEXTURE_2D, tex_id);
        glUseProgram(prog);
        draw_textured_cube();
        glUseProgram(0u);
        glDisable(GL_LIGHTING);
        glPopMatrix();

        // Indexed VBO Gouraud pyramid on the right
        glPushMatrix();
        glTranslatef(1.5f, 0.0f, 0.0f);
        glRotatef(-angle * 1.2f, 0.0f, 1.0f, 0.0f);
        glRotatef(18.0f, 1.0f, 0.0f, 0.0f);
        glDisable(GL_TEXTURE_2D);
        glBindBuffer(GL_ARRAY_BUFFER, bufs[0]);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bufs[1]);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(3, sizeof(GlPyrVert), reinterpret_cast<const void*>(0));
        glColorPointer(3, sizeof(GlPyrVert), reinterpret_cast<const void*>(12));
        glDrawElements(GL_TRIANGLES, 12, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(0));
        glDisableClientState(GL_VERTEX_ARRAY);
        glDisableClientState(GL_COLOR_ARRAY);
        glPopMatrix();

        // Alpha-blended + scissored translucent glass overlay in front
        glPushMatrix();
        glTranslatef(0.0f, 0.0f, 1.2f);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_SCISSOR_TEST);
        glScissor(static_cast<GLint>(w / 4u), static_cast<GLint>(h / 4u),
                  static_cast<GLsizei>(w / 2u), static_cast<GLsizei>(h / 2u));
        glDisable(GL_CULL_FACE);
        glDepthMask(GL_FALSE);
        glBegin(GL_QUADS);
        glColor4f(0.15f, 0.85f, 0.95f, 0.40f);
        glVertex3f(-1.2f, -0.55f, 0.0f);
        glVertex3f( 1.2f, -0.55f, 0.0f);
        glVertex3f( 1.2f,  0.55f, 0.0f);
        glVertex3f(-1.2f,  0.55f, 0.0f);
        glEnd();
        glDepthMask(GL_TRUE);
        glEnable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glPopMatrix();

        glSwapBuffers(false);
        ++rendered;
    }

    glDestroyContext();

    {
        char done[96];
        size_t p = usr::append_str(done, 0u, "[gldemo] done rendered=");
        p = usr::append_uint(done, p, rendered);
        p = usr::append_str(done, p, "\n");
        done[p] = '\0';
        log_str(ring, cons_fd, done);
    }

    close_fd(ring, cons_fd);
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
