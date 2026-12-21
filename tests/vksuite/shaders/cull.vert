#version 450
// Three clip and five cull distances; quad q = vertex / 6: 0 kept, 1 culled at all its vertices, 2 crossing zero
layout(location = 0) in vec2 a_pos;
layout(location = 0) flat out int v_quad;
out float gl_ClipDistance[3];
out float gl_CullDistance[5];
void main() {
    const int q = gl_VertexIndex / 6;
    gl_Position = vec4(a_pos, 0.0, 1.0);
    for (int i = 0; i < 3; ++i) gl_ClipDistance[i] = 1.0;
    for (int i = 0; i < 4; ++i) gl_CullDistance[i] = 2.0;
    gl_CullDistance[4] = q == 0 ? 0.5 : q == 1 ? -1.0 : a_pos.x;
    v_quad = q;
}
