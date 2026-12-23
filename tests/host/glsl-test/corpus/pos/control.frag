// Loops, nested break/continue, early returns, discard, do-while
uniform int n;
uniform float thr;
float search(int k) {
    for (int i = 0; i < 16; i++) {
        if (i == k) return float(i);
        for (int j = 0; j < 4; j++) {
            if (j == 2) continue;
            if (i * j > 20) return -1.0;
        }
    }
    return 0.0;
}
void main() {
    float s = 0.0;
    int i = 0;
    while (true) {
        if (i >= n) break;
        if (i - (i / 2) * 2 == 1) { i++; continue; }
        s += float(i);
        i++;
    }
    do {
        s *= 0.5;
        if (s < 1.0) break;
    } while (s > 0.0);
    for (int k = n; k > 0; k--) s += search(k);
    for (;;) { s += 1.0; if (s > 10.0) break; }
    while (bool b = s > 20.0) s -= 1.0;
    if (s < thr) discard;
    {
        float s = 2.0; // shadowing in nested scope
        gl_FragColor = vec4(s);
    }
    if (thr > 100.0) return;
    gl_FragColor += vec4(s);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
