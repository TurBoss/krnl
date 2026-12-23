#version 100
#ifndef GL_ES
#error GL_ES missing
#endif
#if GL_ES != 1 || __VERSION__ != 100
#error values
#endif
#ifndef GL_FRAGMENT_PRECISION_HIGH
#error precision high macro
#endif
#ifndef GL_OES_standard_derivatives
#error derivatives macro
#endif
#ifdef GL_ARB_texture_rectangle
#error desktop extension on ES
#endif
#extension GL_OES_standard_derivatives : require
#if defined(GL_FRAGMENT_PRECISION_HIGH)
precision highp float;
#endif
void main() { gl_FragColor = vec4(dFdx(gl_FragCoord.x)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
