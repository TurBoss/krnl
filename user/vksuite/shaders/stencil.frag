#version 450
// The stencil aspect of a depth/stencil texture as an unsigned integer
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 1) uniform usampler2D u_tex;
void main() {
    o_col = vec4(texelFetch(u_tex, ivec2(gl_FragCoord.xy), 0)) / 255.0;
}
