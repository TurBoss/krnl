void myfunc()
{
	float a[];
	a[5] = 0.0;
	gl_FragColor = vec4(a[5], 0, 0, 1.0);
}
void main() { myfunc(); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
