#version 450
// Pixel coordinates (xy / z and the noperspective copy) of a quad whose w grows from 1 at the left to 2 at the right
layout(location = 0) in vec2 a_pos;
layout(location = 0) out vec3 v_s;
layout(location = 1) out vec3 v_c[2];
layout(location = 3) noperspective out vec2 v_np;
void main() {
    float w = 1.5 + 0.5 * a_pos.x;
    vec2 p = (a_pos * 0.5 + 0.5) * 32.0;
    gl_Position = vec4(a_pos * w, 0.5 * w, w);
    v_s = v_c[0] = vec3(p * w, w);
    v_c[1] = vec3(p.yx * w, w);
    v_np = p;
}
