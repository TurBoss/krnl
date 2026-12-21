#version 450
layout(constant_id = 0) const float kRed = 0.0;
layout(constant_id = 1) const int kGreen = 0;
layout(location = 0) out vec4 o_col;
void main() {
    o_col = vec4(kRed, float(kGreen) / 255.0, 0.0, 1.0);
}
