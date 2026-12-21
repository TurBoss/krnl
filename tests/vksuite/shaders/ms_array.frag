#version 450
#extension GL_ARB_shader_texture_image_samples : require
// Upper half: layer 0, lower half: layer 1; sample i in column strip i
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 1) uniform sampler2DMSArray u_tex;
void main() {
    int n = textureSamples(u_tex);
    ivec3 sz = textureSize(u_tex);
    o_col = texelFetch(u_tex, ivec3(gl_FragCoord.xy, int(gl_FragCoord.y) * sz.z / sz.y), int(gl_FragCoord.x) * n / sz.x);
}
