#version 450
layout(location = 0) out vec4 target;
layout(std430, set = 0, binding = 1) readonly buffer B {
    layout(offset = OFFSET) vec4 values[COUNT];
} buf;

void main() {
    target = buf.values[int(gl_FragCoord.x)] * 0.5 + gl_FragCoord;
}
