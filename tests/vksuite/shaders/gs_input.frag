#version 450
// The input attachment at the layer of the fragment, red and green swapped
layout(location = 0) out vec4 o_col;
layout(input_attachment_index = 0, set = 0, binding = 1) uniform subpassInput u_in;
void main() {
    o_col = subpassLoad(u_in).grba;
}
