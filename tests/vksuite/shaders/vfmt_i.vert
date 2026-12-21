#version 450
// Vertex buffer format fetch: the attribute at location 1 passed on as float
layout(location = 0) in vec2 a_pos;
layout(location = 1) in ivec4 a;
layout(location = 0) flat out vec4 v;
void main() {
    gl_Position = vec4(a_pos, 0.0, 1.0);
    v = vec4(a);
}
