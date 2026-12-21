#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 0) out uvec4 o_col;
layout(set = 0, binding = 1) uniform usampler2D u_tex;
void main() {
    // filtered and fetched texel, both exact: 2 * 0xfffffff0 - 0xffffffef = 0xfffffff1 (mod 2^32)
    o_col = texture(u_tex, v_uv) + texelFetch(u_tex, ivec2(0), 0) - uvec4(0xffffffefu);
}
