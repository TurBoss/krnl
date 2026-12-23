// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in vec4 a;
layout(location = 1) in vec4 b;
layout(location = 2) flat in ivec4 ia;
layout(location = 3) flat in uvec4 ua;
layout(location = 0) out vec4 o;
layout(location = 1) out ivec4 oi;
layout(location = 2) out uvec4 ou;
void main() {
    vec4 r = round(a) + roundEven(b) + trunc(a) + abs(b) + sign(a) + floor(b) + ceil(a) + fract(b);
    r += radians(a) + degrees(b) + sin(a) + cos(b) + tan(a) + asin(b) + acos(a) + atan(b) + atan(a, b);
    r += sinh(a) + cosh(b) + tanh(a) + asinh(b) + acosh(a) + atanh(b);
    r += pow(a, b) + exp(a) + log(b) + exp2(a) + log2(b) + sqrt(a) + inversesqrt(b);
    vec4 ip; r += modf(a, ip) + ip;
    r += min(a, b) + max(a, 0.5) + clamp(a, b, vec4(2)) + mix(a, b, 0.3) + step(a, b) + smoothstep(0.0, 1.0, a) + fma(a, b, a);
    ivec4 e; r += frexp(a, e) + vec4(e) + ldexp(b, ia);
    r.x += uintBitsToFloat(packSnorm4x8(a) + packUnorm4x8(b) + packSnorm2x16(a.xy) + packUnorm2x16(b.zw) + packHalf2x16(a.zw));
    r += unpackSnorm4x8(ua.x) + unpackUnorm4x8(ua.y) + vec4(unpackSnorm2x16(ua.z), unpackUnorm2x16(ua.w)) + vec4(unpackHalf2x16(ua.x), 0, 0);
    r.x += length(a) + distance(a, b) + dot(a.xyz, cross(a.xyz, b.xyz)) + length(a.x);
    r += normalize(a) + faceforward(a, b, a) + reflect(a, b) + refract(a, b, 0.7);
    mat2 m2 = mat2(a.xy, b.xy); mat3 m3 = mat3(a.xyz, b.xyz, a.yzw); mat4 m4 = mat4(a, b, a.wzyx, b.yxwz);
    r.x += determinant(m2) + determinant(m3) + determinant(m4);
    r.xy += (inverse(m2) * a.xy); r.xyz += inverse(m3) * b.xyz; r += inverse(m4) * a + transpose(m4) * b + outerProduct(a, b) * a;
    r += fwidth(a) + dFdxFine(b) + dFdyCoarse(a);
    o = r;
    oi = abs(ia) + sign(ia) + min(ia, ia.wzyx) + max(ia, 3) + clamp(ia, -2, 5) + findLSB(ia) + findMSB(ia) + bitCount(ia) + bitfieldReverse(ia);
    oi += bitfieldExtract(ia, 3, 5) + bitfieldInsert(ia, ia.yxwz, 4, 8) + (ia / ia.yzwx) + (ia % 7) + (ia << 3) + (ia >> 2) + (~ia ^ ia.zwxy);
    ou = min(ua, ua.yxwz) + max(ua, 7u) + clamp(ua, 1u, 9u) + uvec4(findLSB(ua)) + uvec4(findMSB(ua)) + bitfieldExtract(ua, 1, 9) + (ua / 3u) + (ua % ua.wzyx) + (ua >> 5);
    ou += uvec4(lessThan(ua, ua.yxzw)) + uvec4(greaterThanEqual(ia, ia.wxyz)) + uvec4(isnan(a)) + uvec4(isinf(b)) + uvec4(any(lessThan(a, b)), all(equal(a, b)), 0, 1);
    uint c; ou.x += uaddCarry(ua.x, ua.y, c) + c; uint br; ou.y += usubBorrow(ua.z, ua.w, br) + br;
    ou.zw += uvec2(floatBitsToUint(a.x), floatBitsToInt(b.y)) + uvec2(a.zw) + uvec2(ivec2(b.xy));
}
