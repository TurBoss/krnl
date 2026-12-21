#version 450
// Every invocation draws a row of pixels, 30 of the 32, as one strip
layout(points, invocations = 32) in;
layout(triangle_strip, max_vertices = 32) out;
layout(location = 0) out vec4 g_col;
void main() {
    for (int i = 0; i < 32; ++i) {
        int x = i / 2 * 2, y = gl_InvocationID + (i & 1);
        gl_Position = vec4(float(x) / 16.0 - 1.0, float(y) / 16.0 - 1.0, 0.0, 1.0);
        g_col = vec4(float(gl_InvocationID * 8) / 255.0, float(x) / 32.0, 1.0, 1.0);
        EmitVertex();
    }
}
