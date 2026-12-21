#version 450
layout(location = 0) in vec4 v_col;
layout(location = 0) out vec4 o_col0;
layout(location = 1) out vec4 o_col1;
void main() {
    o_col0 = v_col;
    o_col1 = vec4(1.0) - v_col;
}
