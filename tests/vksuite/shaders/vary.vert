#version 450
// 16 vec4 outputs, the Vulkan 1.0 minimum of 64 vertex output components
layout(location = 0) in vec2 a_pos;
layout(location = 0) out vec4 v[16];
void main() {
    gl_Position = vec4(a_pos, 0.0, 1.0);
    for (int i = 0; i < 16; ++i) v[i] = vec4(i + 1, 2 * (i + 1), 3 * (i + 1), 4 * (i + 1)) / 64.0;
}
