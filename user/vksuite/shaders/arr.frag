#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 1) uniform sampler2DArray u_tex;
void main() {
    o_col = texture(u_tex, vec3(v_uv, 0.0));
}
