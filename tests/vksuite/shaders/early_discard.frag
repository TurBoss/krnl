#version 450
// Discards half of the columns after the tests, which have written their depth
layout(early_fragment_tests) in;
layout(location = 0) in vec4 v_col;
layout(location = 0) out vec4 o_col;
void main() {
    if ((int(gl_FragCoord.x) & 1) == 0) discard;
    o_col = v_col;
}
