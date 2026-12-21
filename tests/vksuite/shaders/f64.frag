#version 450
layout(location = 0) flat in dvec4 v;
layout(location = 2) flat in dmat2 m;
layout(location = 0) out vec4 o;
layout(push_constant) uniform P { dvec2 scale; } p;
void main()
{
    dvec4 a = v / p.scale.x;               // 1 + 2^-40, 1/3, -2, 1e300
    bvec4 ok;
    ok.x = abs(a.x - 1.0lf - ldexp(1.0lf, -40)) < 1e-15lf;
    ok.y = abs(a.y * 3.0lf - 1.0lf) < 1e-15lf && abs(sqrt(a.z * a.z) - 2.0lf) < 1e-14lf;
    ok.z = abs(m[0].y - (a.y * p.scale.x + a.w * p.scale.y)) <= abs(m[0].y) * 1e-14lf;
    ok.w = a.w * 1e-300lf > 0.999999999999lf;
    o = vec4(ok);
}
