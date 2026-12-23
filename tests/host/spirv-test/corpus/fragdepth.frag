// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in vec4 v;
layout(location = 0) out vec4 o;
layout(depth_greater) out float gl_FragDepth;
void main() { o = v; gl_FragDepth = v.z * 0.5; if (v.x > 0.5) discard; }
