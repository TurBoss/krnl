#version 450
// green when all 64 input components arrive, else red with the first wrong vec4 in blue
layout(location = 0) in vec4 v[16];
layout(location = 0) out vec4 o_col;
void main() {
    int bad = -1;
    for (int i = 15; i >= 0; --i) {
        vec4 want = vec4(i + 1, 2 * (i + 1), 3 * (i + 1), 4 * (i + 1)) / 64.0;
        if (any(greaterThan(abs(v[i] - want), vec4(1.0 / 256.0)))) bad = i;
    }
    o_col = bad < 0 ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, float(bad) / 15.0, 1.0);
}
