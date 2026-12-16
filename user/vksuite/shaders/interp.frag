#version 450
// Shaded per pixel: one interpolation function or sample mask per band of four rows
layout(constant_id = 0) const int kSamples = 4;
layout(location = 1) in vec3 v_c[2];
layout(location = 3) noperspective in vec2 v_np;
layout(location = 0) out vec4 o_col;
vec4 at(vec3 v) {
    vec2 p = v.xy / v.z;
    return vec4(p - floor(gl_FragCoord.xy), abs(v.z - 2.0 / (2.0 - p.x / 32.0)) < 0.001 ? 1.0 : 0.0, 1.0);
}
void main() {
    ivec2 c = ivec2(gl_FragCoord.xy);
    gl_SampleMask[0] = ~0;
    switch (c.y / 4) {
    case 0: o_col = at(interpolateAtSample(v_c[0], c.x & (kSamples - 1))); break;
    case 1: {
        vec3 v = interpolateAtSample(v_c[c.y & 1], 1);
        o_col = at((c.y & 1) != 0 ? v.yxz : v);
        break;
    }
    case 2: o_col = at(interpolateAtOffset(v_c[0], vec2(0.25, -0.375))); break;
    case 3: o_col = vec4(interpolateAtOffset(v_np, vec2(c.x & 15, 15 - (c.x & 15)) / 16.0 - 0.5) - vec2(c), 1.0, 1.0); break;
    case 4: o_col = vec4(fract(gl_FragCoord.xy), 1.0, 1.0); break;
    case 5: o_col = vec4(1.0); gl_SampleMask[0] = 1 << (c.x & (kSamples - 1)); break;
    case 6: o_col = vec4(float(gl_SampleMaskIn[0] & 0xff) / 255.0, float(gl_SampleMaskIn[0] >> 8 & 0xff) / 255.0, 0.0, 1.0); break;
    default: o_col = at(interpolateAtCentroid(v_c[0])); break;
    }
}
