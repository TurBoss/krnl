#version 450
// Shaded per sample: one built-in, sample input or interpolation function per band of four rows
layout(constant_id = 0) const int kSamples = 4;
layout(location = 0) sample in vec3 v_s;
layout(location = 1) in vec3 v_c[2];
layout(location = 3) noperspective in vec2 v_np;
layout(location = 0) out vec4 o_col;
vec4 at(vec3 v) { // position in the pixel; blue: w as expected there
    vec2 p = v.xy / v.z;
    return vec4(p - floor(gl_FragCoord.xy), abs(v.z - 2.0 / (2.0 - p.x / 32.0)) < 0.001 ? 1.0 : 0.0, 1.0);
}
void main() {
    gl_SampleMask[0] = ~0;
    switch (int(gl_FragCoord.y) / 4) {
    case 0: o_col = vec4(gl_SamplePosition, float(gl_SampleID) / 16.0, 1.0); break;
    case 1: o_col = vec4(fract(gl_FragCoord.xy), gl_SampleMaskIn[0] == 1 << gl_SampleID ? 1.0 : 0.0, 1.0); break;
    case 2: o_col = at(v_s); break;
    case 3: o_col = at(interpolateAtSample(v_c[0], kSamples - 1 - gl_SampleID)); break;
    case 4: o_col = vec4(interpolateAtOffset(v_np, gl_SamplePosition - 0.5) - floor(gl_FragCoord.xy), 1.0, 1.0); break;
    case 5: o_col = vec4(1.0); gl_SampleMask[0] = 0x5; break;
    case 6: o_col = vec4(dFdx(v_np.x), dFdy(v_np.y), 0.0, 1.0); break;
    default: o_col = at(interpolateAtCentroid(v_c[0])); break;
    }
}
