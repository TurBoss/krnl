#version 450
struct L { vec4 a; float f[2]; };
layout(constant_id = 5) const int kPick = 0;
layout(location = 2) in vec4 v;
layout(location = 4) flat in int id;
layout(location = 2) uniform L l;
layout(binding = 5) uniform sampler2D t[2];
layout(location = 0) out vec4 o;
void main() {
    vec2 d = vec2(dFdx(v.x), dFdy(v.y));
    o = vec4(0, 0, v.z, 1);
    switch (int(gl_FragCoord.y) / 8) {
    case 0: o.xy = v.xy; o.z = d.x * d.y * 256.0; break;
    case 1: o = texelFetch(t[1], ivec2(0), 0) * v.w; break;
    case 2: o.x = l.f[kPick];
    default: o.y = l.a.y;
    }
    if (id != 2) o = vec4(9);
}
