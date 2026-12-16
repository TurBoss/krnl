#version 450
layout(location = 0) in vec4 v_col;
layout(location = 0, index = 0) out vec4 o_col;
layout(location = 0, index = 1) out vec4 o_src1;
void main() {
    o_col = v_col;
    o_src1 = vec4(0.5, 0.25, 1.0, 0.5);
}
