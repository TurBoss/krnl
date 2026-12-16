#version 450
layout(location = 0) flat in int v_quad;
in float gl_CullDistance[5];
layout(location = 0) out vec4 o_col;
void main() { o_col = vec4(v_quad == 2 ? 1.0 : 0.0, v_quad == 1 ? 1.0 : 0.0, gl_CullDistance[v_quad == 0 ? 4 : 0] * 0.5, 1.0); }
