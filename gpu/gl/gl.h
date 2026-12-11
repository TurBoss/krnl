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
constexpr GLenum GL_CULL_FACE    = 0x0B44u;
constexpr GLenum GL_DEPTH_TEST   = 0x0B71u;
constexpr GLenum GL_TEXTURE_2D   = 0x0DE1u;
constexpr GLenum GL_BLEND        = 0x0BE2u;
constexpr GLenum GL_SCISSOR_TEST = 0x0C11u;
constexpr GLenum GL_LIGHTING     = 0x0B50u;
constexpr GLenum GL_LIGHT0       = 0x4000u;

// Blend factors
constexpr GLenum GL_ZERO                = 0x0000u;
constexpr GLenum GL_ONE                 = 0x0001u;
constexpr GLenum GL_SRC_ALPHA           = 0x0302u;
constexpr GLenum GL_ONE_MINUS_SRC_ALPHA = 0x0303u;

// Light parameters
constexpr GLenum GL_AMBIENT  = 0x1200u;
constexpr GLenum GL_DIFFUSE  = 0x1201u;
constexpr GLenum GL_POSITION = 0x1203u;

// Buffer objects (VBO / IBO)
constexpr GLenum GL_ARRAY_BUFFER         = 0x8892u;
constexpr GLenum GL_ELEMENT_ARRAY_BUFFER = 0x8893u;
constexpr GLenum GL_STATIC_DRAW          = 0x88E4u;

// Index types
constexpr GLenum GL_UNSIGNED_SHORT = 0x1403u;
constexpr GLenum GL_UNSIGNED_INT   = 0x1405u;

// Shaders (GLSL ES 2.0)
constexpr GLenum GL_FRAGMENT_SHADER = 0x8B30u;
constexpr GLenum GL_VERTEX_SHADER   = 0x8B31u;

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
void glScissor(GLint x, GLint y, GLsizei width, GLsizei height);
void glBlendFunc(GLenum sfactor, GLenum dfactor);
void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void glClearDepth(GLdouble depth);
void glClear(GLbitfield mask);
void glEnable(GLenum cap);
void glDisable(GLenum cap);
void glCullFace(GLenum mode);
void glDepthMask(GLboolean flag);

// Lighting
void glNormal3f(GLfloat nx, GLfloat ny, GLfloat nz);
void glLightfv(GLenum light, GLenum pname, const GLfloat* params);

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
void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void glTexCoord2f(GLfloat u, GLfloat v);
void glVertex3f(GLfloat x, GLfloat y, GLfloat z);

// Buffer objects (VBO / IBO)
void glGenBuffers(GLsizei n, GLuint* buffers);
void glBindBuffer(GLenum target, GLuint buffer);
void glBufferData(GLenum target, ptrdiff_t size, const void* data, GLenum usage);

// Vertex arrays & indexed draws
void glEnableClientState(GLenum array);
void glDisableClientState(GLenum array);
void glVertexPointer(GLint size, GLsizei stride, const void* ptr);
void glColorPointer(GLint size, GLsizei stride, const void* ptr);
void glTexCoordPointer(GLint size, GLsizei stride, const void* ptr);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices);

// Shaders & Programs (GLSL ES -> GfxIr -> TGSI)
GLuint glCreateShader(GLenum type);
void   glShaderSource(GLuint shader, GLsizei count, const char* const* strings, const GLint* lengths);
void   glCompileShader(GLuint shader);
GLuint glCreateProgram();
void   glAttachShader(GLuint program, GLuint shader);
void   glLinkProgram(GLuint program);
void   glUseProgram(GLuint program);
