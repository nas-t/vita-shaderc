#version 450
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec2 vMaskUv;
layout(location = 2) in vec4 vValues;
layout(location = 0) out vec4 colour;
void main() {
    vec4 a = vec4(vUv, vMaskUv), b = vValues * 0.01;
    for (int k = 0; k < 8; ++k) { a = a * b.wzyx + b; b = b * a.yxwz + 0.125; }
    colour = clamp(a * 0.5 + b * 0.25, 0.0, 1.0);
}
