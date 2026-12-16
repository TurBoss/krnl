#version 450
// Viewport index, depth, layer and position in the viewport
layout(location = 0) in float v_x;
layout(location = 0) out vec4 o_col;
void main() { o_col = vec4(float(gl_ViewportIndex * 10) / 255.0, gl_FragCoord.z, float(gl_Layer * 50) / 255.0, v_x); }
