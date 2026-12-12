// OpenGL 1.3 client library public header
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

// OpenGL 1.1 (+ VBOs & GLSL ES 2.0) C/C++ frontend built on gpu/core/ + /dev/dri/card0.
// Runs identically on VirtIO-GPU VirGL (Tier 3), Matrox G400 (Tier 1), and sw_rast (Tier 0).

using GLenum     = uint32_t;
using GLboolean  = uint8_t;
using GLbitfield = uint32_t;
using GLbyte     = int8_t;
using GLshort    = int16_t;
using GLint      = int32_t;
using GLubyte    = uint8_t;
using GLushort   = uint16_t;
using GLuint     = uint32_t;
using GLsizei    = int32_t;
using GLfloat    = float;
using GLclampf   = float;
using GLdouble   = double;
using GLclampd   = double;
using GLvoid     = void;

constexpr GLboolean GL_FALSE = 0u;
constexpr GLboolean GL_TRUE  = 1u;

// Error codes
constexpr GLenum GL_NO_ERROR          = 0x0000u;
constexpr GLenum GL_INVALID_ENUM      = 0x0500u;
constexpr GLenum GL_INVALID_VALUE     = 0x0501u;
constexpr GLenum GL_INVALID_OPERATION = 0x0502u;
constexpr GLenum GL_STACK_OVERFLOW    = 0x0503u;
constexpr GLenum GL_STACK_UNDERFLOW   = 0x0504u;
constexpr GLenum GL_OUT_OF_MEMORY     = 0x0505u;

// Primitive types (full GL 1.1 set)
constexpr GLenum GL_POINTS         = 0x0000u;
constexpr GLenum GL_LINES          = 0x0001u;
constexpr GLenum GL_LINE_LOOP      = 0x0002u;
constexpr GLenum GL_LINE_STRIP     = 0x0003u;
constexpr GLenum GL_TRIANGLES      = 0x0004u;
constexpr GLenum GL_TRIANGLE_STRIP = 0x0005u;
constexpr GLenum GL_TRIANGLE_FAN   = 0x0006u;
constexpr GLenum GL_QUADS          = 0x0007u;
constexpr GLenum GL_QUAD_STRIP     = 0x0008u;
constexpr GLenum GL_POLYGON        = 0x0009u;

// Clear buffer bits
constexpr GLbitfield GL_DEPTH_BUFFER_BIT = 0x00000100u;
constexpr GLbitfield GL_COLOR_BUFFER_BIT = 0x00004000u;

// Comparison functions (Depth & Alpha test)
constexpr GLenum GL_NEVER    = 0x0200u;
constexpr GLenum GL_LESS     = 0x0201u;
constexpr GLenum GL_EQUAL    = 0x0202u;
constexpr GLenum GL_LEQUAL   = 0x0203u;
constexpr GLenum GL_GREATER  = 0x0204u;
constexpr GLenum GL_NOTEQUAL = 0x0205u;
constexpr GLenum GL_GEQUAL   = 0x0206u;
constexpr GLenum GL_ALWAYS   = 0x0207u;

// Enable / Disable capabilities
constexpr GLenum GL_CULL_FACE               = 0x0B44u;
constexpr GLenum GL_LIGHTING                = 0x0B50u;
constexpr GLenum GL_COLOR_MATERIAL          = 0x0B57u;
constexpr GLenum GL_FOG                     = 0x0B60u;
constexpr GLenum GL_DEPTH_TEST              = 0x0B71u;
constexpr GLenum GL_NORMALIZE               = 0x0BA1u;
constexpr GLenum GL_ALPHA_TEST              = 0x0BC0u;
constexpr GLenum GL_BLEND                   = 0x0BE2u;
constexpr GLenum GL_SCISSOR_TEST            = 0x0C11u;
constexpr GLenum GL_TEXTURE_2D              = 0x0DE1u;
constexpr GLenum GL_RESCALE_NORMAL          = 0x803Au;
constexpr GLenum GL_MULTISAMPLE             = 0x809Du;
constexpr GLenum GL_SAMPLE_ALPHA_TO_COVERAGE = 0x809Eu;
constexpr GLenum GL_LIGHT0                  = 0x4000u;
constexpr GLenum GL_LIGHT1                  = 0x4001u;
constexpr GLenum GL_LIGHT2                  = 0x4002u;
constexpr GLenum GL_LIGHT3                  = 0x4003u;

// Face winding & culling & polygon mode
constexpr GLenum GL_FRONT          = 0x0404u;
constexpr GLenum GL_BACK           = 0x0405u;
constexpr GLenum GL_FRONT_AND_BACK = 0x0408u;
constexpr GLenum GL_CW             = 0x0900u;
constexpr GLenum GL_CCW            = 0x0901u;
constexpr GLenum GL_POINT          = 0x1B00u;
constexpr GLenum GL_LINE           = 0x1B01u;
constexpr GLenum GL_FILL           = 0x1B02u;

// Shading model
constexpr GLenum GL_FLAT   = 0x1D00u;
constexpr GLenum GL_SMOOTH = 0x1D01u;

// Blend factors & equations (GL 1.1 / 1.2)
constexpr GLenum GL_ZERO                     = 0x0000u;
constexpr GLenum GL_ONE                      = 0x0001u;
constexpr GLenum GL_SRC_COLOR                = 0x0300u;
constexpr GLenum GL_SRC_ALPHA                = 0x0302u;
constexpr GLenum GL_ONE_MINUS_SRC_ALPHA      = 0x0303u;
constexpr GLenum GL_DST_COLOR                = 0x0306u;
constexpr GLenum GL_FUNC_ADD                 = 0x8006u;
constexpr GLenum GL_MIN                      = 0x8007u;
constexpr GLenum GL_MAX                      = 0x8008u;
constexpr GLenum GL_FUNC_SUBTRACT            = 0x800Au;
constexpr GLenum GL_FUNC_REVERSE_SUBTRACT    = 0x800Bu;

// Matrix modes
constexpr GLenum GL_MODELVIEW  = 0x1700u;
constexpr GLenum GL_PROJECTION = 0x1701u;
constexpr GLenum GL_TEXTURE    = 0x1702u;

// Lighting & material parameters
constexpr GLenum GL_AMBIENT             = 0x1200u;
constexpr GLenum GL_DIFFUSE             = 0x1201u;
constexpr GLenum GL_SPECULAR            = 0x1202u;
constexpr GLenum GL_POSITION            = 0x1203u;
constexpr GLenum GL_EMISSION            = 0x1600u;
constexpr GLenum GL_SHININESS           = 0x1601u;
constexpr GLenum GL_AMBIENT_AND_DIFFUSE      = 0x1602u;
constexpr GLenum GL_LIGHT_MODEL_AMBIENT      = 0x0B53u;
constexpr GLenum GL_LIGHT_MODEL_COLOR_CONTROL = 0x81F8u;
constexpr GLenum GL_SINGLE_COLOR             = 0x81F9u;
constexpr GLenum GL_SEPARATE_SPECULAR_COLOR  = 0x81FAu;

// Fog parameters & modes
constexpr GLenum GL_EXP         = 0x0800u;
constexpr GLenum GL_EXP2        = 0x0801u;
constexpr GLenum GL_LINEAR      = 0x2601u;
constexpr GLenum GL_FOG_DENSITY = 0x0B62u;
constexpr GLenum GL_FOG_START   = 0x0B63u;
constexpr GLenum GL_FOG_END     = 0x0B64u;
constexpr GLenum GL_FOG_MODE    = 0x0B65u;
constexpr GLenum GL_FOG_COLOR   = 0x0B66u;

// Texture formats, parameters, multitexture & combiners (GL 1.1 / 1.2 / 1.3)
constexpr GLenum GL_RGB                        = 0x1907u;
constexpr GLenum GL_RGBA                       = 0x1908u;
constexpr GLenum GL_BGR                        = 0x80E0u;
constexpr GLenum GL_BGRA                       = 0x80E1u;
constexpr GLenum GL_UNSIGNED_BYTE              = 0x1401u;
constexpr GLenum GL_UNSIGNED_SHORT             = 0x1403u;
constexpr GLenum GL_UNSIGNED_INT               = 0x1405u;
constexpr GLenum GL_FLOAT                      = 0x1406u;
constexpr GLenum GL_UNSIGNED_SHORT_4_4_4_4     = 0x8033u;
constexpr GLenum GL_UNSIGNED_SHORT_5_5_5_1     = 0x8034u;
constexpr GLenum GL_UNSIGNED_SHORT_5_6_5       = 0x8363u;
constexpr GLenum GL_NEAREST                    = 0x2600u;
constexpr GLenum GL_TEXTURE_MAG_FILTER         = 0x2800u;
constexpr GLenum GL_TEXTURE_MIN_FILTER         = 0x2801u;
constexpr GLenum GL_TEXTURE_WRAP_S             = 0x2802u;
constexpr GLenum GL_TEXTURE_WRAP_T             = 0x2803u;
constexpr GLenum GL_TEXTURE_MIN_LOD            = 0x813Au;
constexpr GLenum GL_TEXTURE_MAX_LOD            = 0x813Bu;
constexpr GLenum GL_TEXTURE_BASE_LEVEL         = 0x813Cu;
constexpr GLenum GL_TEXTURE_MAX_LEVEL          = 0x813Du;
constexpr GLenum GL_CLAMP                      = 0x2900u;
constexpr GLenum GL_REPEAT                     = 0x2901u;
constexpr GLenum GL_CLAMP_TO_EDGE              = 0x812Fu;
constexpr GLenum GL_TEXTURE_ENV                = 0x2300u;
constexpr GLenum GL_TEXTURE_ENV_MODE           = 0x2200u;
constexpr GLenum GL_TEXTURE_ENV_COLOR          = 0x2201u;
constexpr GLenum GL_MODULATE                   = 0x2100u;
constexpr GLenum GL_DECAL                      = 0x2101u;
constexpr GLenum GL_ADD                        = 0x0104u;
constexpr GLenum GL_REPLACE                    = 0x1E01u;
constexpr GLenum GL_TEXTURE0                   = 0x84C0u;
constexpr GLenum GL_TEXTURE1                   = 0x84C1u;
constexpr GLenum GL_ACTIVE_TEXTURE             = 0x84E0u;
constexpr GLenum GL_CLIENT_ACTIVE_TEXTURE      = 0x84E1u;
constexpr GLenum GL_MAX_TEXTURE_UNITS          = 0x84E2u;
constexpr GLenum GL_COMBINE                    = 0x8570u;
constexpr GLenum GL_COMBINE_RGB                = 0x8571u;
constexpr GLenum GL_COMBINE_ALPHA              = 0x8572u;
constexpr GLenum GL_RGB_SCALE                  = 0x8573u;
constexpr GLenum GL_ALPHA_SCALE                = 0x0D1Cu;
constexpr GLenum GL_ADD_SIGNED                 = 0x8574u;
constexpr GLenum GL_INTERPOLATE                = 0x8575u;
constexpr GLenum GL_SUBTRACT                   = 0x84E7u;
constexpr GLenum GL_CONSTANT                   = 0x8576u;
constexpr GLenum GL_PRIMARY_COLOR              = 0x8577u;
constexpr GLenum GL_PREVIOUS                   = 0x8578u;
constexpr GLenum GL_SOURCE0_RGB                = 0x8580u;
constexpr GLenum GL_SOURCE1_RGB                = 0x8581u;
constexpr GLenum GL_SOURCE2_RGB                = 0x8582u;
constexpr GLenum GL_OPERAND0_RGB               = 0x8590u;
constexpr GLenum GL_OPERAND1_RGB               = 0x8591u;
constexpr GLenum GL_OPERAND2_RGB               = 0x8592u;
constexpr GLenum GL_DOT3_RGB                   = 0x86AEu;
constexpr GLenum GL_DOT3_RGBA                  = 0x86AFu;

// Client state arrays
constexpr GLenum GL_VERTEX_ARRAY        = 0x8074u;
constexpr GLenum GL_NORMAL_ARRAY        = 0x8075u;
constexpr GLenum GL_COLOR_ARRAY         = 0x8076u;
constexpr GLenum GL_TEXTURE_COORD_ARRAY = 0x8078u;

// Display list modes
constexpr GLenum GL_COMPILE             = 0x1300u;
constexpr GLenum GL_COMPILE_AND_EXECUTE = 0x1301u;

// Queries & hints & pixel store
constexpr GLenum GL_VENDOR                  = 0x1F00u;
constexpr GLenum GL_RENDERER                = 0x1F01u;
constexpr GLenum GL_VERSION                 = 0x1F02u;
constexpr GLenum GL_EXTENSIONS              = 0x1F03u;
constexpr GLenum GL_VIEWPORT                = 0x0BA2u;
constexpr GLenum GL_MODELVIEW_MATRIX        = 0x0BA6u;
constexpr GLenum GL_PROJECTION_MATRIX       = 0x0BA7u;
constexpr GLenum GL_TEXTURE_MATRIX          = 0x0BA8u;
constexpr GLenum GL_MAX_TEXTURE_SIZE        = 0x0D33u;
constexpr GLenum GL_PERSPECTIVE_CORRECTION_HINT = 0x0C50u;
constexpr GLenum GL_DONT_CARE               = 0x1100u;
constexpr GLenum GL_FASTEST                 = 0x1101u;
constexpr GLenum GL_NICEST                  = 0x1102u;
constexpr GLenum GL_UNPACK_ALIGNMENT        = 0x0CF5u;
constexpr GLenum GL_PACK_ALIGNMENT          = 0x0D05u;

// Buffer objects (GL 1.5 VBO / IBO)
constexpr GLenum GL_ARRAY_BUFFER         = 0x8892u;
constexpr GLenum GL_ELEMENT_ARRAY_BUFFER = 0x8893u;
constexpr GLenum GL_STATIC_DRAW          = 0x88E4u;

// Shaders (GLSL ES 2.0)
constexpr GLenum GL_FRAGMENT_SHADER = 0x8B30u;
constexpr GLenum GL_VERTEX_SHADER   = 0x8B31u;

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

// State management & queries
void           glViewport(GLint x, GLint y, GLsizei width, GLsizei height);
void           glDepthRange(GLclampd znear, GLclampd zfar);
void           glScissor(GLint x, GLint y, GLsizei width, GLsizei height);
void           glBlendFunc(GLenum sfactor, GLenum dfactor);
void           glBlendColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
void           glBlendEquation(GLenum mode);
void           glSampleCoverage(GLclampf value, GLboolean invert);
void           glAlphaFunc(GLenum func, GLclampf ref);
void           glDepthFunc(GLenum func);
void           glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
void           glClearDepth(GLclampd depth);
void           glClear(GLbitfield mask);
void           glEnable(GLenum cap);
void           glDisable(GLenum cap);
GLboolean      glIsEnabled(GLenum cap);
void           glFrontFace(GLenum mode);
void           glCullFace(GLenum mode);
void           glDepthMask(GLboolean flag);
void           glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
void           glShadeModel(GLenum mode);
void           glPolygonMode(GLenum face, GLenum mode);
void           glPointSize(GLfloat size);
void           glLineWidth(GLfloat width);
void           glHint(GLenum target, GLenum mode);
void           glPixelStorei(GLenum pname, GLint param);
void           glFlush();
void           glFinish();
GLenum         glGetError();
const GLubyte* glGetString(GLenum name);
void           glGetIntegerv(GLenum pname, GLint* params);
void           glGetFloatv(GLenum pname, GLfloat* params);
void           glGetBooleanv(GLenum pname, GLboolean* params);

// Matrix stack
void glMatrixMode(GLenum mode);
void glLoadIdentity();
void glLoadMatrixf(const GLfloat* m16);
void glLoadTransposeMatrixf(const GLfloat* m16);
void glPushMatrix();
void glPopMatrix();
void glMultMatrixf(const GLfloat* m16);
void glMultTransposeMatrixf(const GLfloat* m16);
void glTranslatef(GLfloat x, GLfloat y, GLfloat z);
void glScalef(GLfloat x, GLfloat y, GLfloat z);
void glRotatef(GLfloat angle_deg, GLfloat x, GLfloat y, GLfloat z);
void glOrtho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble znear, GLdouble zfar);
void glFrustum(GLfloat left, GLfloat right, GLfloat bottom, GLfloat top, GLfloat znear, GLfloat zfar);
void glPerspective(GLfloat fovy_deg, GLfloat aspect, GLfloat znear, GLfloat zfar);

// Lighting, Materials & Fog
void glNormal3f(GLfloat nx, GLfloat ny, GLfloat nz);
void glNormal3fv(const GLfloat* v);
void glLightfv(GLenum light, GLenum pname, const GLfloat* params);
void glLightModelfv(GLenum pname, const GLfloat* params);
void glLightModeli(GLenum pname, GLint param);
void glMaterialfv(GLenum face, GLenum pname, const GLfloat* params);
void glMaterialf(GLenum face, GLenum pname, GLfloat param);
void glColorMaterial(GLenum face, GLenum mode);
void glFogi(GLenum pname, GLint param);
void glFogf(GLenum pname, GLfloat param);
void glFogfv(GLenum pname, const GLfloat* params);

// Textures & Multitexture (GL 1.1 / 1.2 / 1.3)
void glActiveTexture(GLenum texture);
void glClientActiveTexture(GLenum texture);
void glMultiTexCoord2f(GLenum target, GLfloat s, GLfloat t);
void glMultiTexCoord2fv(GLenum target, const GLfloat* v);
void glGenTextures(GLsizei n, GLuint* textures);
void glDeleteTextures(GLsizei n, const GLuint* textures);
void glBindTexture(GLenum target, GLuint texture);
void glTexParameteri(GLenum target, GLenum pname, GLint param);
void glTexParameterf(GLenum target, GLenum pname, GLfloat param);
void glTexEnvi(GLenum target, GLenum pname, GLint param);
void glTexEnvf(GLenum target, GLenum pname, GLfloat param);
void glTexEnvfv(GLenum target, GLenum pname, const GLfloat* params);
void glTexImage2D(GLenum target, GLint level, GLint internalformat,
                  GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const void* pixels);
void glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
                     GLsizei width, GLsizei height, GLenum format, GLenum type,
                     const void* pixels);
void glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat,
                            GLsizei width, GLsizei height, GLint border,
                            GLsizei imageSize, const void* data);
void glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
                               GLsizei width, GLsizei height, GLenum format,
                               GLsizei imageSize, const void* data);

// Immediate-mode geometry
void glBegin(GLenum mode);
void glEnd();
void glColor3f(GLfloat r, GLfloat g, GLfloat b);
void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void glColor3ub(GLubyte r, GLubyte g, GLubyte b);
void glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a);
void glColor3fv(const GLfloat* v);
void glColor4fv(const GLfloat* v);
void glTexCoord2f(GLfloat u, GLfloat v);
void glTexCoord2fv(const GLfloat* v);
void glVertex2f(GLfloat x, GLfloat y);
void glVertex2i(GLint x, GLint y);
void glVertex3f(GLfloat x, GLfloat y, GLfloat z);
void glVertex3fv(const GLfloat* v);
void glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2);

// Display lists
GLuint    glGenLists(GLsizei range);
void      glDeleteLists(GLuint list, GLsizei range);
void      glNewList(GLuint list, GLenum mode);
void      glEndList();
void      glCallList(GLuint list);
GLboolean glIsList(GLuint list);

// Buffer objects (GL 1.5 VBO / IBO)
void      glGenBuffers(GLsizei n, GLuint* buffers);
void      glDeleteBuffers(GLsizei n, const GLuint* buffers);
void      glBindBuffer(GLenum target, GLuint buffer);
void      glBufferData(GLenum target, ptrdiff_t size, const void* data, GLenum usage);
void      glBufferSubData(GLenum target, ptrdiff_t offset, ptrdiff_t size, const void* data);
GLboolean glIsBuffer(GLuint buffer);
void      glGetBufferSubData(GLenum target, ptrdiff_t offset, ptrdiff_t size, void* data);
void      glGetBufferParameteriv(GLenum target, GLenum pname, GLint* params);

// GL 1.4 enums & entry points
constexpr GLenum GL_MIRRORED_REPEAT            = 0x8370;
constexpr GLenum GL_COLOR_SUM                  = 0x8458;
constexpr GLenum GL_SECONDARY_COLOR_ARRAY      = 0x845E;
constexpr GLenum GL_FOG_COORD_SRC              = 0x8450;
constexpr GLenum GL_FOG_COORD                  = 0x8451;
constexpr GLenum GL_FRAGMENT_DEPTH             = 0x8452;
constexpr GLenum GL_FOG_COORD_ARRAY            = 0x8457;
constexpr GLenum GL_POINT_SIZE_MIN             = 0x8126;
constexpr GLenum GL_POINT_SIZE_MAX             = 0x8127;
constexpr GLenum GL_POINT_FADE_THRESHOLD_SIZE  = 0x8128;
constexpr GLenum GL_POINT_DISTANCE_ATTENUATION = 0x8129;
constexpr GLenum GL_GENERATE_MIPMAP            = 0x8191;
constexpr GLenum GL_INCR_WRAP                  = 0x8507;
constexpr GLenum GL_DECR_WRAP                  = 0x8508;
constexpr GLenum GL_CONSTANT_COLOR             = 0x8001;
constexpr GLenum GL_ONE_MINUS_CONSTANT_COLOR   = 0x8002;
constexpr GLenum GL_CONSTANT_ALPHA             = 0x8003;
constexpr GLenum GL_ONE_MINUS_CONSTANT_ALPHA   = 0x8004;
constexpr GLenum GL_ONE_MINUS_SRC_COLOR        = 0x0301;
constexpr GLenum GL_DST_ALPHA                  = 0x0304;
constexpr GLenum GL_ONE_MINUS_DST_ALPHA        = 0x0305;
constexpr GLenum GL_ONE_MINUS_DST_COLOR        = 0x0307;
constexpr GLenum GL_LINEAR_MIPMAP_NEAREST      = 0x2701;
constexpr GLenum GL_LINEAR_MIPMAP_LINEAR       = 0x2703;

// GL 1.5 enums & occlusion queries
constexpr GLenum GL_SAMPLES_PASSED             = 0x8914;
constexpr GLenum GL_QUERY_RESULT               = 0x8866;
constexpr GLenum GL_QUERY_RESULT_AVAILABLE     = 0x8867;
constexpr GLenum GL_BUFFER_SIZE                = 0x8764;
constexpr GLenum GL_BUFFER_USAGE               = 0x8765;
constexpr GLenum GL_SRC0_RGB                   = 0x8580;
constexpr GLenum GL_SRC1_RGB                   = 0x8581;
constexpr GLenum GL_SRC2_RGB                   = 0x8582;
constexpr GLenum GL_SRC0_ALPHA                 = 0x8588;
constexpr GLenum GL_SRC1_ALPHA                 = 0x8589;
constexpr GLenum GL_SRC2_ALPHA                 = 0x858A;

void      glBlendFuncSeparate(GLenum sfactorRGB, GLenum dfactorRGB, GLenum sfactorAlpha, GLenum dfactorAlpha);
void      glSecondaryColor3f(GLfloat r, GLfloat g, GLfloat b);
void      glSecondaryColor3fv(const GLfloat* v);
void      glSecondaryColorPointer(GLint size, GLenum type, GLsizei stride, const void* ptr);
void      glFogCoordf(GLfloat coord);
void      glFogCoordfv(const GLfloat* coord);
void      glFogCoordPointer(GLenum type, GLsizei stride, const void* ptr);
void      glMultiDrawArrays(GLenum mode, const GLint* first, const GLsizei* count, GLsizei drawcount);
void      glMultiDrawElements(GLenum mode, const GLsizei* count, GLenum type, const void* const* indices, GLsizei drawcount);
void      glPointParameterf(GLenum pname, GLfloat param);
void      glPointParameterfv(GLenum pname, const GLfloat* params);
void      glGenQueries(GLsizei n, GLuint* ids);
void      glDeleteQueries(GLsizei n, const GLuint* ids);
GLboolean glIsQuery(GLuint id);
void      glBeginQuery(GLenum target, GLuint id);
void      glEndQuery(GLenum target);
void      glGetQueryObjectiv(GLuint id, GLenum pname, GLint* params);
void      glGetQueryObjectuiv(GLuint id, GLenum pname, GLuint* params);

// Vertex arrays & indexed draws
void glEnableClientState(GLenum array);
void glDisableClientState(GLenum array);
void glVertexPointer(GLint size, GLsizei stride, const void* ptr);
void glColorPointer(GLint size, GLsizei stride, const void* ptr);
void glNormalPointer(GLsizei stride, const void* ptr);
void glTexCoordPointer(GLint size, GLsizei stride, const void* ptr);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices);
void glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void* indices);

// Shaders & Programs (GLSL ES -> GfxIr -> TGSI)
GLuint glCreateShader(GLenum type);
void   glShaderSource(GLuint shader, GLsizei count, const char* const* strings, const GLint* lengths);
void   glCompileShader(GLuint shader);
GLuint glCreateProgram();
void   glAttachShader(GLuint program, GLuint shader);
void   glLinkProgram(GLuint program);
void   glUseProgram(GLuint program);
