#version 450
// Each invocation draws the primitive to its viewport
layout(triangles, invocations = 16) in;
layout(triangle_strip, max_vertices = 3) out;
layout(location = 0) in float v_x[];
layout(location = 0) out float g_x;
void main() {
    for (int i = 0; i < 3; ++i) {
        gl_Position = gl_in[i].gl_Position;
        g_x = v_x[i];
        gl_ViewportIndex = gl_InvocationID;
        EmitVertex();
    }
}
