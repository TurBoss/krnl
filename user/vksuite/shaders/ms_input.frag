#version 450
// Sample i of the input attachment in column strip i of the 32 pixel wide target
layout(constant_id = 0) const int kSamples = 4;
layout(location = 0) out vec4 o_col;
layout(input_attachment_index = 0, set = 0, binding = 1) uniform subpassInputMS u_in;
void main() {
    o_col = subpassLoad(u_in, int(gl_FragCoord.x) * kSamples / 32);
}
