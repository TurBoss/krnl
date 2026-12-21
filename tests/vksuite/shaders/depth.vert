#version 450
// Depth from the red component
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec4 a_col;
void main() { gl_Position = vec4(a_pos, a_col.r, 1.0); }
