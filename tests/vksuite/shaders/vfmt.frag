#version 450
// Writes the flat input of the vertex format test to an R32G32B32A32_SFLOAT target
layout(location = 0) flat in vec4 v;
layout(location = 0) out vec4 o;
void main() { o = v; }
