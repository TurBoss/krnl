#version 450
layout(location = 0) out float z;
layout(location = 1) out float mark;
void main() { z = gl_FragDepth = gl_FragCoord.z, mark = 1.0; }
