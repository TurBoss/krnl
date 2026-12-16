#version 450
#extension GL_ARB_shader_viewport_layer_array : require
// Every instance goes to a viewport of a layer
layout(location = 0) in vec2 a_pos;
layout(location = 0) out float v_x;
void main() {
    gl_Position = vec4(a_pos, 0.5, 1.0);
    v_x = a_pos.x * 0.5 + 0.5;
    gl_ViewportIndex = gl_InstanceIndex % 16;
    gl_Layer = gl_InstanceIndex / 16;
}
