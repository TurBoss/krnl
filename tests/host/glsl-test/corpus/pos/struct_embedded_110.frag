struct s2 { float f; struct s3 { int i; } s3Inst; } s2Inst = s2(1.0, s3(1));
void main() { s3 t = s3(2); gl_FragColor = vec4(s2Inst.f, float(s2Inst.s3Inst.i + t.i), 0.0, 1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
