#pragma once

#include <stddef.h>
#include <stdint.h>

// Lightweight OpenGL 1.x / ES 2.0 C/C++ frontend built on gpu/core/ + /dev/dri/card0.
// Runs identically on VirtIO-GPU VirGL (Tier 3), Matrox G400 (Tier 1), and sw_rast (Tier 0).

using GLenum    = uint32_t;
using GLboolean = uint8_t;
using GLbitfield = uint32_t;
using GLint     = int32_t;
using GLuint    = uint32_t;
using GLsizei   = int32_t;
using GLfloat   = float;
using GLdouble  = double;

constexpr GLboolean GL_FALSE = 0u;
constexpr GLboolean GL_TRUE  = 1u;

// Primitive types
constexpr GLenum GL_TRIANGLES      = 0x0004u;
constexpr GLenum GL_TRIANGLE_STRIP = 0x0005u;
constexpr GLenum GL_TRIANGLE_FAN   = 0x0006u;
constexpr GLenum GL_QUADS          = 0x0007u;

// Clear buffer bits
constexpr GLbitfield GL_DEPTH_BUFFER_BIT = 0x00000100u;
constexpr GLbitfield GL_COLOR_BUFFER_BIT = 0x00004000u;

// Enable / Disable capabilities
constexpr GLenum GL_CULL_FACE  = 0x0B44u;
constexpr GLenum GL_DEPTH_TEST = 0x0B71u;
constexpr GLenum GL_TEXTURE_2D = 0x0DE1u;

// Cull face modes
constexpr GLenum GL_FRONT = 0x0404u;
constexpr GLenum GL_BACK  = 0x0405u;

// Matrix modes
constexpr GLenum GL_MODELVIEW  = 0x1700u;
constexpr GLenum GL_PROJECTION = 0x1701u;

// Texture formats
constexpr GLenum GL_RGBA = 0x1908u;
constexpr GLenum GL_BGRA = 0x80E1u;
constexpr GLenum GL_UNSIGNED_BYTE = 0x1401u;

// Client state arrays
constexpr GLenum GL_VERTEX_ARRAY        = 0x8074u;
constexpr GLenum GL_COLOR_ARRAY         = 0x8076u;
constexpr GLenum GL_TEXTURE_COORD_ARRAY = 0x8078u;

// Context lifecycle (krnl /dev/dri/card0 bridge)
bool        glCreateContext();
void        glDestroyContext();
void        glSwapBuffers(bool vsync = true);
const char* glGetDriverName();
uint32_t    glGetWidth();
uint32_t    glGetHeight();
bool        glHasHw3d();
bool        glHasDoubleBuffer();
bool        glHasDepthBuffer();

// State management
void glViewport(GLint x, GLint y, GLsizei width, GLsizei height);
void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void glClearDepth(GLdouble depth);
void glClear(GLbitfield mask);
void glEnable(GLenum cap);
void glDisable(GLenum cap);
void glCullFace(GLenum mode);
void glDepthMask(GLboolean flag);

// Matrix stack
void glMatrixMode(GLenum mode);
void glLoadIdentity();
void glPushMatrix();
void glPopMatrix();
void glMultMatrixf(const GLfloat* m16);
void glTranslatef(GLfloat x, GLfloat y, GLfloat z);
void glScalef(GLfloat x, GLfloat y, GLfloat z);
void glRotatef(GLfloat angle_deg, GLfloat x, GLfloat y, GLfloat z);
void glFrustum(GLfloat left, GLfloat right, GLfloat bottom, GLfloat top, GLfloat znear, GLfloat zfar);
void glPerspective(GLfloat fovy_deg, GLfloat aspect, GLfloat znear, GLfloat zfar);

// Textures
void glGenTextures(GLsizei n, GLuint* textures);
void glBindTexture(GLenum target, GLuint texture);
void glTexImage2D(GLenum target, GLint level, GLint internalformat,
                  GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const void* pixels);

// Immediate-mode geometry
void glBegin(GLenum mode);
void glEnd();
void glColor3f(GLfloat r, GLfloat g, GLfloat b);
void glTexCoord2f(GLfloat u, GLfloat v);
void glVertex3f(GLfloat x, GLfloat y, GLfloat z);

// Vertex arrays
void glEnableClientState(GLenum array);
void glDisableClientState(GLenum array);
void glVertexPointer(GLint size, GLsizei stride, const void* ptr);
void glColorPointer(GLint size, GLsizei stride, const void* ptr);
void glTexCoordPointer(GLint size, GLsizei stride, const void* ptr);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
