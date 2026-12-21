#version 450
// Adds the last element of its storage buffer range and one past it to the colour
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
layout(location = 0) in vec4 v_col[];
layout(location = 0) out vec4 g_col;
layout(std430, set = 0, binding = 1) readonly buffer G { vec4 v[]; } gb;
void main() {
    const int n = gb.v.length();
    for (int i = 0; i < 3; ++i) {
        gl_Position = gl_in[i].gl_Position;
        g_col = v_col[i] + gb.v[n - 1] + gb.v[n];
        EmitVertex();
    }
}
