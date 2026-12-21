#version 450
// Per-vertex position, per-instance colour and offset
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec4 a_col;
layout(location = 2) in vec2 a_off;
layout(location = 0) out vec4 v_col;
void main() {
    gl_Position = vec4(a_pos + a_off, 0.0, 1.0);
    v_col = a_col;
}
