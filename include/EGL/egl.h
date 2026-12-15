// Minimal standard EGL 1.5 header for krnl (proc address dispatch + core types)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef int32_t      EGLint;
typedef void*        EGLDisplay;
typedef void*        EGLConfig;
typedef void*        EGLSurface;
typedef void*        EGLContext;
typedef void*        EGLClientBuffer;
typedef void (*__eglMustCastToProperFunctionPointerType)(void);

#define EGL_FALSE 0
#define EGL_TRUE  1
#define EGL_NO_DISPLAY ((EGLDisplay)0)
#define EGL_NO_CONTEXT ((EGLContext)0)
#define EGL_NO_SURFACE ((EGLSurface)0)

__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char* procname);

#ifdef __cplusplus
}
#endif
