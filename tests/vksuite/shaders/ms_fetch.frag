#version 450
#extension GL_ARB_shader_texture_image_samples : require
// Sample i of the texel in column strip i
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 1) uniform sampler2DMS u_tex;
void main() {
    int n = textureSamples(u_tex);
    ivec2 sz = textureSize(u_tex);
    o_col = texelFetch(u_tex, ivec2(gl_FragCoord.xy), int(gl_FragCoord.x) * n / sz.x);
}
