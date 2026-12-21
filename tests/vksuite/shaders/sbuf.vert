#version 450
// Storage buffers in graphics stages: the last element of the bound range and one past it (0, robustBufferAccess)
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec4 a_col;
layout(location = 0) out vec4 v_col;
layout(std430, set = 0, binding = 0) readonly buffer V { vec4 v[]; } vb;
void main() {
    gl_Position = vec4(a_pos, 0.0, 1.0);
    const int n = vb.v.length();
    v_col = vb.v[n - 1] + vb.v[n];
}
