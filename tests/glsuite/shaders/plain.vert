#version 450
struct S { vec4 a; float b[2]; };
layout(location = 0) in vec2 pos;
layout(std140, binding = 3) uniform U { layout(row_major) mat4x3 m; S s[2]; };
layout(xfb_buffer = 0, xfb_stride = 20) out;
layout(location = 2, xfb_offset = 0) out vec4 v;
layout(location = 4, xfb_offset = 16) flat out int id;
void main() {
    gl_Position = vec4(pos, 0.5, 1);
    v = vec4(m * vec4(pos, 0, 1), s[1].b[1]);
    id = gl_VertexID;
}
