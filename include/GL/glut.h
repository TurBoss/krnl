// Standard GLUT client API header for krnl OpenGL
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <GL/gl.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GLUT_RGB         0x0000u
#define GLUT_RGBA        0x0000u
#define GLUT_INDEX       0x0001u
#define GLUT_SINGLE      0x0000u
#define GLUT_DOUBLE      0x0002u
#define GLUT_ACCUM       0x0004u
#define GLUT_ALPHA       0x0008u
#define GLUT_DEPTH       0x0010u
#define GLUT_STENCIL     0x0020u
#define GLUT_MULTISAMPLE 0x0080u
#define GLUT_STEREO      0x0100u
#define GLUT_LUMINANCE   0x0200u

#define GLUT_WINDOW_WIDTH  102
#define GLUT_WINDOW_HEIGHT 103
#define GLUT_ELAPSED_TIME  700

// Context requests as FreeGLUT's
#define GLUT_CORE_PROFILE          0x0001
#define GLUT_COMPATIBILITY_PROFILE 0x0002
#define GLUT_DEBUG                 0x0001
#define GLUT_FORWARD_COMPATIBLE    0x0002

void glutInit(int* argcp, char** argv);
void glutInitWindowPosition(int x, int y);
void glutInitWindowSize(int width, int height);
void glutInitDisplayMode(unsigned int mode);
void glutInitContextVersion(int major, int minor);
void glutInitContextProfile(int profile);
void glutInitContextFlags(int flags);
void glutInitErrorFunc(void (*func)(const char* fmt, va_list ap));
int  glutCreateWindow(const char* title); // 0 when no such context exists
void glutDestroyWindow(int win);
void glutDisplayFunc(void (*func)(void));
void glutReshapeFunc(void (*func)(int width, int height));
void glutKeyboardFunc(void (*func)(unsigned char key, int x, int y));
void glutSpecialFunc(void (*func)(int key, int x, int y));
void glutIdleFunc(void (*func)(void));
void glutMainLoop(void);
void glutSwapBuffers(void);
void glutPostRedisplay(void);
int  glutGet(GLenum state);

#ifdef __cplusplus
}
#endif
