#version 450
layout(location = 0) in vec2 a_pos;
layout(location = 0) out Vary {
    vec4 col[2];
} v;
void main() {
    gl_Position = vec4(a_pos, 0.0, 1.0);
    v.col[0] = vec4(1.0, 0.0, 0.0, 1.0);
    v.col[1] = vec4(0.0, 1.0, 0.0, 1.0);
}
