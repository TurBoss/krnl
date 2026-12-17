// Standard POSIX primitive system types
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifndef _KRNL_SSIZE_T_DEFINED
#define _KRNL_SSIZE_T_DEFINED
typedef intptr_t ssize_t;
#endif
#ifndef _KRNL_PID_T_DEFINED
#define _KRNL_PID_T_DEFINED
typedef int32_t pid_t;
#endif
#ifndef _KRNL_OFF_T_DEFINED
#define _KRNL_OFF_T_DEFINED
typedef int64_t off_t;
#endif
#ifndef _KRNL_MODE_T_DEFINED
#define _KRNL_MODE_T_DEFINED
typedef uint32_t mode_t;
#endif
#ifndef _KRNL_UID_T_DEFINED
#define _KRNL_UID_T_DEFINED
typedef uint32_t uid_t;
typedef uint32_t gid_t;
#endif
#ifndef _KRNL_TIME_T_DEFINED
#define _KRNL_TIME_T_DEFINED
typedef int64_t time_t;
#endif

typedef off_t    off64_t;
typedef int64_t  suseconds_t;
typedef uint32_t useconds_t;
typedef uint32_t dev_t;
typedef uint32_t ino_t;
typedef uint32_t nlink_t;
typedef int32_t  key_t;

typedef unsigned char  u_char;
typedef unsigned short u_short;
typedef unsigned int   u_int;
typedef unsigned long  u_long;
