#version 450
layout(location = 0) in vec2 pos;
layout(location = 1) in dvec4 a; // locations 1 and 2
layout(location = 0) flat out dvec4 v;
layout(location = 2) flat out dmat2 m;
layout(push_constant) uniform P { dvec2 scale; } p;
void main()
{
    gl_Position = vec4(pos, 0.0, 1.0);
    v = a * p.scale.x;
    m = dmat2(a.xy, a.zw) * dmat2(p.scale, p.scale.yx);
}
