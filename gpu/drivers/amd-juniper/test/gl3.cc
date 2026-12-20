// Native programmable pipe readback tests. Compare /dev/fb0/ctl before and after
// to verify the draw count and exclude software rendering.
// SPDX-License-Identifier: GPL-2.0-only
#include "GL/gl.h"
#include "libc/stdio.h"

#ifdef JUNIPER_GL32
#define VERSION "#version 150\n"
constexpr int minor_version = 2;
#else
#define VERSION "#version 330 core\n"
constexpr int minor_version = 3;
#endif

static GLuint compile(GLenum type, const char* source) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) return shader;
    char log[512]{};
    glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
    printf("FAIL shader %x error=%x %s\n", type, glGetError(), log);
    glDeleteShader(shader);
    return 0;
}

static GLuint link(const char* vertex, const char* fragment) {
    const GLuint vs = compile(GL_VERTEX_SHADER, vertex);
    if (!vs) return 0;
    const GLuint fs = compile(GL_FRAGMENT_SHADER, fragment);
    if (!fs) {
        glDeleteShader(vs);
        return 0;
    }
    const GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);
    glBindAttribLocation(p, 0, "position");
    glBindAttribLocation(p, 1, "value");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512]{};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        printf("FAIL link error=%x %s\n", glGetError(), log);
        glDeleteProgram(p);
        return 0;
    }
    glUseProgram(p);
    return p;
}

static bool pixel(const char* name, int x, int y, int r, int g, int b) {
    unsigned char px[4]{};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    const GLenum err = glGetError();
    auto near = [](int a, int v) { return a >= v - 1 && a <= v + 1; };
    const bool ok = !err && near(px[0], r) && near(px[1], g) && near(px[2], b);
    printf("%s %s rgb=%u,%u,%u error=%x\n", ok ? "PASS" : "FAIL", name, px[0], px[1], px[2], err);
    return ok;
}

extern "C" int main() {
#ifndef JUNIPER_GL_DEV
    glContextAttribs(3, minor_version, GL_TRUE, GL_TRUE);
#endif
    if (!glCreateWindowContext(GL_TRUE, 640, 480)) {
        printf("FAIL GL 3.%d core context\n", minor_version);
        return 1;
    }
    printf("Renderer %s GL %s GLSL %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION),
           glGetString(GL_SHADING_LANGUAGE_VERSION));
    glViewport(0, 0, 640, 480);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    bool ok = pixel("clear", 160, 120, 0, 0, 255);
    constexpr float vertices[] = {
        -1,-1,0,1, 1,0,0,1,
         1,-1,0,1, 0,1,0,1,
        -1, 1,0,1, 0,0,1,1,
    };
    GLuint vao, vbo;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    for (GLuint i = 0; i < 2; ++i) {
        glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, 8 * sizeof(float), reinterpret_cast<void*>(i * 4 * sizeof(float)));
        glEnableVertexAttribArray(i);
    }
    constexpr auto fs = VERSION "in vec4 color; out vec4 outColor; void main(){ outColor=color; }";
    const GLuint p = link(VERSION "in vec4 position; in vec4 value; out vec4 color;"
                         "void main(){ gl_Position=position; color=value; }", fs);
    if (p) {
        glDrawArrays(GL_TRIANGLES, 0, 3);
        ok &= pixel("interpolate", 160, 120, 127, 64, 64);
        ok &= pixel("outside", 480, 360, 0, 0, 255);
        glDeleteProgram(p);
    } else ok = false;

    const GLuint m = link(VERSION "in vec4 position; in vec4 value; out vec4 color; uniform mat4 transform;"
                         "void main(){ gl_Position=transform*position; color=value; }", fs);
    if (m) {
        constexpr float matrix[] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 1,0,0,1};
        glUniformMatrix4fv(glGetUniformLocation(m, "transform"), 1, GL_FALSE, matrix);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        ok &= pixel("translate", 480, 120, 127, 64, 64);
        ok &= pixel("vacated", 160, 120, 0, 0, 255);
        glDeleteProgram(m);
    } else ok = false;

    const GLuint t = link(VERSION "in vec4 position; in vec4 value; out vec2 uv;"
                          "void main(){ gl_Position=position; uv=value.yz; }",
                          VERSION "in vec2 uv; uniform sampler2D tex; out vec4 outColor;"
                          "void main(){ outColor=texture(tex,uv); }");
    if (t) {
        GLuint tex;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        const unsigned char rgba[] = {255,255,0,255, 0,255,0,255, 255,0,0,255, 255,0,255,255};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glUniform1i(glGetUniformLocation(t, "tex"), 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        ok &= pixel("texture", 160, 120, 255, 255, 0);
        ok &= pixel("texture-x", 400, 120, 0, 255, 0);
        ok &= pixel("texture-y", 160, 300, 255, 0, 0);
        glDeleteTextures(1, &tex);
        glDeleteProgram(t);
    } else ok = false;
    glUseProgram(0);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDestroyContext();
    return ok ? 0 : 1;
}
