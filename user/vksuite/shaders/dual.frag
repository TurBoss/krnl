#version 450
// Two colours for target 0, the second one read by the blend factors
layout(location = 0) in vec4 v_col;
layout(location = 0, index = 0) out vec4 o_col0;
layout(location = 0, index = 1) out vec4 o_col1;
layout(push_constant) uniform PC {
    vec2 offset;
    float z;
    float pad;
    vec4 tint;
} pc;
void main() {
    o_col0 = v_col;
    o_col1 = pc.tint;
}
