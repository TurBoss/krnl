#version 450
// Position offset and depth from push constants shared with the fragment stage
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec4 a_col;
layout(location = 0) out vec4 v_col;
layout(push_constant) uniform PC {
    vec2 offset;
    float z;
    float pad;
    vec4 tint;
} pc;
void main() {
    gl_Position = vec4(a_pos + pc.offset, pc.z, 1.0);
    v_col = a_col;
}
