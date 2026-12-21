#version 450
// Adds the last element of its storage buffer range and one past it to the colour
layout(location = 0) in vec4 v_col;
layout(location = 0) out vec4 o_col;
layout(std430, set = 0, binding = 2) readonly buffer F { vec4 v[]; } fb;
void main() {
    const int n = fb.v.length();
    o_col = v_col + fb.v[n - 1] + fb.v[n];
}
