#version 450
layout(location = 0) in vec4 v_col;
layout(location = 0) out vec4 o_col;
layout(push_constant) uniform PC {
    vec2 offset;
    float z;
    float pad;
    vec4 tint;
} pc;
void main() {
    o_col = v_col * pc.tint;
}
