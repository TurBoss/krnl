/* leading comment before #version is allowed */
// line comment
#version 110
// Object/function macros, nesting, self-reference, multi-line args, continuation, #undef, __LINE__
#define ONE 1
#define TWO (ONE + ONE)
#define ADD(a, b) ((a) + (b))
#define MUL(a, b) ((a) * (b))
#define SQ(x) MUL(x, x)
#define EMPTY
#define NOARGS() 7.0
#define COMMA_ARG(a) a
#define LONG_MACRO(v) \
    vec4((v), \
         (v) * 2.0, \
         0.0, 1.0)
#if TWO != 2
#error TWO is wrong
#endif
#if ADD(2, 3) * 2 != 10 || SQ(3) != 9
#error function macros in #if
#endif
#if !defined(ONE) || defined ZERO || !defined ADD
#error defined operator
#endif
#if (1 ? 2 : 3) != 2 || (0x10 | 3) != 19 || (7 >> 1) != 3 || (-1 < 0) != 1 || (~0) != -1 || 10 % 4 != 2
#error arithmetic
#endif
#if 0 && (1 / 0)
#error short circuit
#endif
#if __LINE__ != 32
#error __LINE__ wrong
#endif
#if __VERSION__ != 110
#error __VERSION__ wrong
#endif
#ifdef GL_ES
#error GL_ES defined on desktop
#endif
#ifndef GL_ARB_texture_rectangle
#error texture rectangle extension macro missing
#endif
#if 0
#error skipped
  #if 1
  #error nested skipped
  #else
  #error nested skipped else
  #endif
#elif 0
#error skipped elif
#elif 1
#define CHOSEN 3
#else
#error skipped else
#endif
#undef ONE
#ifdef ONE
#error undef failed
#endif
#define ONE 1
#define ONE 1
#pragma optimize(off)
#pragma debug(on)
#extension all : warn
#
uniform float SELF;
uniform float RA;
float FA(float x) { return x * 3.0; }
#define SELF SELF + 1.0
#define RA RB * 2.0
#define RB RA + 1.0
#define FA(x) FB(x) + 1.0
#define FB(x) FA(x) * 2.0
void main() {
    float a = ADD(SQ(2.0), NOARGS()) EMPTY;
    float b = COMMA_ARG((1.0, 2.0));
    float c = ADD(
        3.0,
        4.0);
    float d = FA(a) + SELF + RA;     // FA(a) * 2.0 + 1.0 + SELF + 1.0 + RA + 1.0 * 2.0
    vec4 e = LONG_MACRO(b);
    int line = __LINE__;
    gl_FragColor = e + vec4(a, c, d, float(CHOSEN + line + TWO));
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
