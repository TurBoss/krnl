#version 450
// Sample 3 of the stencil aspect of a multisampled depth/stencil texture
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 1) uniform usampler2DMS u_tex;
void main() {
    o_col = vec4(texelFetch(u_tex, ivec2(gl_FragCoord.xy), 3)) / 255.0;
}
