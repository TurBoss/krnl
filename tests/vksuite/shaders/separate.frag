#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 0) uniform texture2D u_img;
layout(set = 0, binding = 1) uniform sampler u_smp;
void main() {
    o_col = texture(sampler2D(u_img, u_smp), v_uv);
}
