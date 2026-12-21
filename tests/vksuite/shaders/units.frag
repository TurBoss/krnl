#version 450
// 16 sampled images and 4 storage images read in one fragment shader: 20 texture units of a stage
layout(set = 0, binding = 0) uniform sampler2D s[16];
layout(set = 0, binding = 1, rgba8) uniform readonly image2D im[4];
layout(location = 0) out vec4 o;
#define S(i) texture(s[i], vec2(0.5))
#define I(i) imageLoad(im[i], ivec2(0))
void main() {
    o = S(0) + S(1) + S(2) + S(3) + S(4) + S(5) + S(6) + S(7) + S(8) + S(9) + S(10) + S(11) + S(12) + S(13) + S(14) + S(15) +
        I(0) + I(1) + I(2) + I(3);
}
