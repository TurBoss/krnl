#version 450
// Shaded per sample only when the pipeline asks for it
layout(location = 0) out vec4 o_col;
void main() {
    o_col = vec4(fract(gl_FragCoord.xy), 0.0, 1.0);
}
