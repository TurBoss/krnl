#version 450
layout(location = 0) in vec2 a_pos;
out gl_PerVertex {
    vec4 gl_Position;
    float gl_ClipDistance[2];
};
void main() {
    gl_Position = vec4(a_pos, 0.0, 1.0);
    gl_ClipDistance[0] = a_pos.x;
    gl_ClipDistance[1] = a_pos.y;
}
