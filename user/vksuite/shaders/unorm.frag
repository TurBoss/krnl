#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 1) uniform sampler2D u_tex;
void main() {
    // unnormalized sampler: texel coordinates of the 2x2 texture
    o_col = textureLod(u_tex, v_uv * 2.0, 0.0);
}
