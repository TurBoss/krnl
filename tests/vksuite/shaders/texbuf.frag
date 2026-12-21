#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 0) uniform samplerBuffer u_buf;
void main() {
    // texel 2 on the left half, texel 65000 (beyond a 1D texture's 8192) on the right
    o_col = texelFetch(u_buf, v_uv.x < 0.5 ? 2 : 65000);
}
