#version 450
layout(location = 0) out vec4 target;
#ifdef MAJOR
layout(std140, MAJOR, set = 0, binding = 1) uniform B {
    mat2x4 transform;
} buf;

void main() {
    target = buf.transform[1];
}
#else
layout(std430, set = 0, binding = 1) readonly buffer B {
#ifdef THREE
    layout(offset = OFFSET) vec3 values[COUNT];
#else
    layout(offset = OFFSET) vec4 values[COUNT];
#endif
} buf;

void main() {
#ifdef THREE
    target = vec4(buf.values[int(gl_FragCoord.x)], 1) * 0.5 + gl_FragCoord;
#else
    target = buf.values[int(gl_FragCoord.x)] * 0.5 + gl_FragCoord;
#endif
}
#endif
