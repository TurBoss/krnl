#version 450
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 0) uniform Block {
    vec4 color;
} u;
void main() {
    o_col = u.color;
}
