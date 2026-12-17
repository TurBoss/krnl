// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Exercise the recorder and matrix replay on the host, without a DRM device.
#include "gl/gl_int.h"
#include <assert.h>
#include <stdlib.h>

// Host heap with a byte budget, so exhaustion is reproducible.
static size_t g_budget = static_cast<size_t>(-1);

void* usr::malloc(size_t size) {
    if (size > g_budget) return nullptr;
    auto* p = static_cast<size_t*>(::malloc(size + 16));
    if (!p) return nullptr;
    g_budget -= size;
    *p = size;
    return reinterpret_cast<char*>(p) + 16;
}

void usr::free(void* ptr) {
    if (!ptr) return;
    auto* p = reinterpret_cast<size_t*>(static_cast<char*>(ptr) - 16);
    g_budget += *p;
    ::free(p);
}

void usr::init_heap(abi::IoRing*) {}

static void record_steps(GLuint list, unsigned steps, GLenum mode = GL_COMPILE) {
    glNewList(list, mode);
    for (unsigned i = 0; i < steps; ++i) glTranslatef(1, 0, 0);
    glEndList();
}

static float translation() {
    GLfloat matrix[16]{};
    glGetFloatv(GL_MODELVIEW_MATRIX, matrix);
    assert(matrix[15] == 1.0f); // the query must have written the matrix
    return matrix[12];
}

int main() {
    // This host fixture has no DRM device. Enable queries on the zero-initialized
    // compatibility context before setting up the modelview stack.
    glint::ctx().ready = true;
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    // The name table grows on demand: well past the old fixed limit of 64.
    const GLuint first = glGenLists(200);
    assert(first == 1);
    assert(glGenLists(1) == 201);
    glDeleteLists(201, 1);
    for (unsigned i = 0; i < 200; ++i) record_steps(first + i, i + 1);
    glCallList(first);
    glCallList(first + 199);
    assert(translation() == 201);
    glDeleteLists(first, 200);
    glLoadIdentity();

    const GLuint list = glGenLists(3);
    assert(list != 0);
    record_steps(list, 1025);
    assert(translation() == 0);
    glCallList(list);
    assert(translation() == 1025);

    // A failed replacement must neither publish a prefix nor lose the old recording.
    g_budget = 64 * 1024;
    record_steps(list, 100000);
    assert(glGetError() == GL_OUT_OF_MEMORY);
    g_budget = static_cast<size_t>(-1) / 2;
    glLoadIdentity();
    glCallList(list);
    assert(translation() == 1025);

    // Reuse blocks after failed and successful recompilation and deletion.
    for (int i = 0; i < 10; ++i) {
        glLoadIdentity();
        record_steps(list, 3000, GL_COMPILE_AND_EXECUTE);
        assert(translation() == 3000);
        glCallList(list);
        assert(translation() == 6000);
        assert(glGetError() == GL_NO_ERROR);
    }
    glDeleteLists(list, 3);
    assert(!glIsList(list));
    const GLuint next = glGenLists(1);
    assert(next != 0);
    record_steps(next, 8000);
    glLoadIdentity();
    glCallList(next);
    assert(translation() == 8000);
    assert(glGetError() == GL_NO_ERROR);

    // Feedback reports clip W. Replaying a recorded vertex must preserve
    // the original homogeneous coordinates, including a non-unit W.
    glLoadIdentity();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glNewList(next, GL_COMPILE);
    glBegin(GL_POINTS);
    glVertex4f(1, 0, 0, 4);
    glEnd();
    glEndList();
    GLfloat feedback[13]{};
    glFeedbackBuffer(13, GL_4D_COLOR_TEXTURE, feedback);
    glRenderMode(GL_FEEDBACK);
    glCallList(next);
    assert(glRenderMode(GL_RENDER) == 13);
    assert(feedback[0] == GL_POINT_TOKEN && feedback[4] == 4.0f);
    assert(glGetError() == GL_NO_ERROR);
}
